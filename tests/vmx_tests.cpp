/* ==== VMX Includes ======================================================= */
#include <vmx/VolumeMixer.h>
#include "AudioDsp.h"
#include "NotificationDispatcher.h"
#include "PeriodicWorkThread.h"

/* ==== Standard Library Includes ========================================== */
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <iostream>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace
{

int g_failures = 0;

#define EXPECT_TRUE(cond)                                                                      \
    do                                                                                         \
    {                                                                                          \
        if (!(cond))                                                                           \
        {                                                                                      \
            std::cerr << "FAIL [" << __FILE__ << ":" << __LINE__ << "] " #cond << "\n";        \
            ++g_failures;                                                                      \
        }                                                                                      \
    } while (false)

#define EXPECT_EQ(a, b) EXPECT_TRUE((a) == (b))
#define EXPECT_NEAR(a, b, eps) EXPECT_TRUE(std::fabs((a) - (b)) <= (eps))

void flushDispatcher()
{
    auto dispatcher = vmx::NotificationDispatcher::acquire();
    std::mutex m;
    std::condition_variable cv;
    bool done = false;
    dispatcher->enqueue([&]()
    {
        {
            std::lock_guard<std::mutex> lock(m);
            done = true;
        }
        cv.notify_one();
    });
    std::unique_lock<std::mutex> lock(m);
    cv.wait_for(lock, std::chrono::seconds(2), [&]() { return done; });
    EXPECT_TRUE(done);
}

/* ==== Mock Core Classes ================================================== */
class MockAudioSession : public vmx::AudioSession
{
public:
    void changeVolume(float volume) override { updateVolume(volume); }
    void changeMute(bool bMuted) override { updateMute(bMuted); }

    void setName(std::string v) { updateName(std::move(v)); }
    void setIconPath(std::string v) { updateIconPath(std::move(v)); }
    void setState(State v) { updateState(v); }
    void setPeak(float v) { updatePeakSample(v); }
    void setProcessId(uint32_t v) { updateProcessId(v); }
    void setSystemSounds(bool v) { updateSystemSounds(v); }
    void setControlCapability(ControlCapability v) { updateControlCapability(v); }
};

class MockAudioDevice : public vmx::AudioDevice
{
public:
    void changeVolume(float volume) override { updateVolume(volume); }
    void changeMute(bool bMuted) override { updateMute(bMuted); }

    void setName(std::string v) { updateName(std::move(v)); }
    void setIconPath(std::string v) { updateIconPath(std::move(v)); }
    void setState(State v) { updateState(v); }
    void setDefault(bool v) { updateDefault(v); }
    void setPeak(float v) { updatePeakSample(v); }
    void attachSession(const std::string &id, std::shared_ptr<vmx::AudioSession> s) { addSession(id, std::move(s)); }
    void detachSession(const std::string &id) { removeSession(id); }
};

class MockVolumeMixer : public vmx::VolumeMixer
{
public:
    void setPeakSamplingPeriod(std::chrono::milliseconds period) override { m_period = period; }
    void attachDevice(const std::string &id, std::shared_ptr<vmx::AudioDevice> d) { addDevice(id, std::move(d)); }
    void detachDevice(const std::string &id) { removeDevice(id); }

    std::chrono::milliseconds m_period{0};
};

class RecordingSessionObserver : public vmx::AudioSession::Observer
{
public:
    void onNameChange(std::string name) override
    {
        std::lock_guard<std::mutex> lock(mutex);
        names.push_back(std::move(name));
    }
    void onIconPathChange(std::string iconPath) override
    {
        std::lock_guard<std::mutex> lock(mutex);
        iconPaths.push_back(std::move(iconPath));
    }
    void onStateChange(vmx::AudioSession::State state) override
    {
        std::lock_guard<std::mutex> lock(mutex);
        states.push_back(state);
    }
    void onVolumeChange(float volume) override
    {
        std::lock_guard<std::mutex> lock(mutex);
        volumes.push_back(volume);
        if (bThrowOnVolume)
        {
            throw std::runtime_error("intentional test exception");
        }
    }
    void onMuteChange(bool bMuted) override
    {
        std::lock_guard<std::mutex> lock(mutex);
        mutes.push_back(bMuted);
    }
    void onPeakSample(float peak) override
    {
        std::lock_guard<std::mutex> lock(mutex);
        peaks.push_back(peak);
    }
    void onControlCapabilityChange(vmx::AudioSession::ControlCapability cap) override
    {
        std::lock_guard<std::mutex> lock(mutex);
        capabilities.push_back(cap);
    }

    std::mutex mutex;
    bool bThrowOnVolume = false;
    std::vector<std::string> names;
    std::vector<std::string> iconPaths;
    std::vector<vmx::AudioSession::State> states;
    std::vector<float> volumes;
    std::vector<bool> mutes;
    std::vector<float> peaks;
    std::vector<vmx::AudioSession::ControlCapability> capabilities;
};

class RecordingDeviceObserver : public vmx::AudioDevice::Observer
{
public:
    void onNameChange(std::string name) override { lastName = std::move(name); }
    void onIconPathChange(std::string iconPath) override { lastIconPath = std::move(iconPath); }
    void onStateChange(vmx::AudioDevice::State state) override { lastState = state; }
    void onDefaultChange(bool bDefault) override { lastDefault = bDefault; }
    void onVolumeChange(float volume) override { volumes.push_back(volume); }
    void onMuteChange(bool bMuted) override { lastMuted = bMuted; }
    void onPeakSample(float peak) override { peaks.push_back(peak); }
    void onAudioSessionAdded(const std::string &id, std::weak_ptr<vmx::AudioSession>) override { addedSessions.push_back(id); }
    void onAudioSessionRemoved(const std::string &id) override { removedSessions.push_back(id); }

    std::string lastName;
    std::string lastIconPath;
    vmx::AudioDevice::State lastState = vmx::AudioDevice::State::Unknown;
    bool lastDefault = false;
    bool lastMuted = false;
    std::vector<float> volumes;
    std::vector<float> peaks;
    std::vector<std::string> addedSessions;
    std::vector<std::string> removedSessions;
};

class RecordingMixerObserver : public vmx::VolumeMixer::Observer
{
public:
    void onAudioDeviceAdded(const std::string &id, std::weak_ptr<vmx::AudioDevice>) override { addedDevices.push_back(id); }
    void onAudioDeviceRemoved(const std::string &id) override { removedDevices.push_back(id); }

    std::vector<std::string> addedDevices;
    std::vector<std::string> removedDevices;
};

/* ==== Tests ============================================================== */
void testNotificationDispatcherOrderingAndExceptionSafety()
{
    auto dispatcher = vmx::NotificationDispatcher::acquire();
    std::vector<int> order;
    std::mutex orderMutex;

    for (int i = 0; i < 10; ++i)
    {
        dispatcher->enqueue([&, i]()
        {
            {
                std::lock_guard<std::mutex> lock(orderMutex);
                order.push_back(i);
            }
            if (i == 4)
            {
                throw std::runtime_error("dispatcher task exception");
            }
        });
    }

    flushDispatcher();

    std::lock_guard<std::mutex> lock(orderMutex);
    EXPECT_EQ(order.size(), 10u);
    for (int i = 0; i < 10; ++i)
    {
        EXPECT_EQ(order[static_cast<size_t>(i)], i);
    }
}

void testAudioSessionGettersObserversAndEpsilon()
{
    auto session = std::make_shared<MockAudioSession>();
    session->setName("Music");
    session->setIconPath("/Applications/Music.app");
    session->setState(vmx::AudioSession::State::Active);
    session->changeVolume(0.5f);
    session->changeMute(true);
    session->setPeak(0.25f);
    session->setProcessId(4242);
    session->setSystemSounds(false);
    session->setControlCapability(vmx::AudioSession::ControlCapability::PendingAuthorization);

    EXPECT_EQ(session->getName(), "Music");
    EXPECT_EQ(session->getIconPath(), "/Applications/Music.app");
    EXPECT_EQ(session->getState(), vmx::AudioSession::State::Active);
    EXPECT_NEAR(session->getVolume(), 0.5f, 1e-6f);
    EXPECT_TRUE(session->isMuted());
    EXPECT_NEAR(session->getPeak(), 0.25f, 1e-6f);
    EXPECT_EQ(session->getProcessId(), 4242u);
    EXPECT_TRUE(!session->isSystemSounds());
    EXPECT_EQ(session->getControlCapability(), vmx::AudioSession::ControlCapability::PendingAuthorization);
    EXPECT_TRUE(!session->canControlVolume());

    auto obs1 = std::make_shared<RecordingSessionObserver>();
    auto obs2 = std::make_shared<RecordingSessionObserver>();
    obs1->bThrowOnVolume = true;

    // Duplicate registration should not produce duplicate notifications
    session->addObserver(obs1, true);
    session->addObserver(obs1, false);
    session->addObserver(obs2, true);

    // Enqueue mutations immediately after addObserver to verify FIFO ordering
    session->changeVolume(0.50002f); // within 1e-4 epsilon -> suppressed
    session->changeVolume(0.75f);    // outside epsilon -> delivered
    session->changeVolume(1.0f);     // exact 1.0 boundary -> delivered
    session->setPeak(0.00005f);      // outside epsilon -> delivered
    session->setPeak(0.0f);          // exact 0.0 boundary -> delivered even though delta < 1e-4
    session->setControlCapability(vmx::AudioSession::ControlCapability::Full);

    flushDispatcher();

    EXPECT_TRUE(session->canControlVolume());
    EXPECT_EQ(obs1->names.size(), 1u);
    EXPECT_EQ(obs1->names[0], "Music");
    EXPECT_EQ(obs2->volumes.size(), 3u);
    EXPECT_NEAR(obs2->volumes[0], 0.5f, 1e-6f);
    EXPECT_NEAR(obs2->volumes[1], 0.75f, 1e-6f);
    EXPECT_NEAR(obs2->volumes[2], 1.0f, 1e-6f);
    EXPECT_EQ(obs2->peaks.size(), 3u);
    EXPECT_NEAR(obs2->peaks[0], 0.25f, 1e-6f);
    EXPECT_NEAR(obs2->peaks[1], 0.00005f, 1e-6f);
    EXPECT_NEAR(obs2->peaks[2], 0.0f, 1e-6f);
    EXPECT_EQ(obs2->capabilities.size(), 2u);
    EXPECT_EQ(obs2->capabilities[0], vmx::AudioSession::ControlCapability::PendingAuthorization);
    EXPECT_EQ(obs2->capabilities[1], vmx::AudioSession::ControlCapability::Full);

    // Removal stops subsequent notifications
    session->removeObserver(obs2);
    session->changeVolume(0.2f);
    flushDispatcher();
    EXPECT_EQ(obs2->volumes.size(), 3u);
}

void testAudioDeviceAndVolumeMixerLifecycle()
{
    auto mixer = std::make_shared<MockVolumeMixer>();
    auto device = std::make_shared<MockAudioDevice>();
    auto session = std::make_shared<MockAudioSession>();

    device->setName("Speakers");
    device->setState(vmx::AudioDevice::State::Active);
    device->setDefault(true);
    device->changeVolume(0.8f);
    device->attachSession("sess-1", session);
    mixer->attachDevice("dev-1", device);

    EXPECT_EQ(device->getName(), "Speakers");
    EXPECT_TRUE(device->isDefault());
    EXPECT_EQ(device->getSessions().size(), 1u);
    EXPECT_EQ(mixer->getDevices().size(), 1u);

    auto mixerObs = std::make_shared<RecordingMixerObserver>();
    auto devObs = std::make_shared<RecordingDeviceObserver>();
    mixer->addObserver(mixerObs, true);
    device->addObserver(devObs, true);

    device->detachSession("sess-1");
    mixer->detachDevice("dev-1");
    flushDispatcher();

    EXPECT_EQ(mixerObs->addedDevices.size(), 1u);
    EXPECT_EQ(mixerObs->addedDevices[0], "dev-1");
    EXPECT_EQ(mixerObs->removedDevices.size(), 1u);
    EXPECT_EQ(mixerObs->removedDevices[0], "dev-1");

    EXPECT_EQ(devObs->lastName, "Speakers");
    EXPECT_TRUE(devObs->lastDefault);
    EXPECT_EQ(devObs->addedSessions.size(), 1u);
    EXPECT_EQ(devObs->addedSessions[0], "sess-1");
    EXPECT_EQ(devObs->removedSessions.size(), 1u);
    EXPECT_EQ(devObs->removedSessions[0], "sess-1");
}

void testPeriodicWorkThread()
{
    std::atomic<int> ticks{0};
    vmx::PeriodicWorkThread worker([&ticks]() { ticks.fetch_add(1, std::memory_order_relaxed); }, std::chrono::milliseconds(0));

    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    EXPECT_EQ(ticks.load(), 0);

    worker.changePeriod(std::chrono::milliseconds(10));
    std::this_thread::sleep_for(std::chrono::milliseconds(65));
    const int afterRun = ticks.load();
    EXPECT_TRUE(afterRun >= 2);

    worker.changePeriod(std::chrono::milliseconds(0));
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    const int pausedCount = ticks.load();
    std::this_thread::sleep_for(std::chrono::milliseconds(40));
    EXPECT_EQ(ticks.load(), pausedCount);

    worker.stop();
}

void testAudioDspGainRampingAndLayouts()
{
    // Step gain ramp up, down, and snap
    EXPECT_NEAR(vmx::dsp::stepGain(0.0f, 1.0f, 0.25f), 0.25f, 1e-6f);
    EXPECT_NEAR(vmx::dsp::stepGain(1.0f, 0.0f, 0.25f), 0.75f, 1e-6f);
    EXPECT_NEAR(vmx::dsp::stepGain(0.9f, 1.0f, 0.25f), 1.0f, 1e-6f);

    // 1. Interleaved mono -> Interleaved stereo upmix with constant 0.5 gain
    {
        const float inData[4] = { 0.4f, -0.8f, 0.2f, 0.6f };
        float outData[8] = {};

        vmx::dsp::AudioBufferView inView{};
        inView.channelCount = 1;
        inView.frameCount = 4;
        inView.stride = 1;
        inView.readPtrs[0] = inData;

        vmx::dsp::AudioBufferView outView{};
        outView.channelCount = 2;
        outView.frameCount = 4;
        outView.stride = 2;
        outView.writePtrs[0] = outData;
        outView.writePtrs[1] = outData + 1;

        EXPECT_NEAR(vmx::dsp::measurePeak(inView), 0.8f, 1e-6f);

        float gain = 0.5f;
        const float peak = vmx::dsp::applyRampedGain(inView, outView, gain, 0.5f, 0.25f);
        EXPECT_NEAR(peak, 0.4f, 1e-6f);
        EXPECT_NEAR(gain, 0.5f, 1e-6f);
        for (size_t f = 0; f < 4; ++f)
        {
            EXPECT_NEAR(outData[f * 2], inData[f] * 0.5f, 1e-6f);
            EXPECT_NEAR(outData[f * 2 + 1], inData[f] * 0.5f, 1e-6f);
        }
    }

    // 2. Planar stereo -> Planar stereo with smooth ramp from 1.0 down to 0.0
    {
        const float inL[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
        const float inR[4] = { -1.0f, -1.0f, -1.0f, -1.0f };
        float outL[4] = {};
        float outR[4] = {};

        vmx::dsp::AudioBufferView inView{};
        inView.channelCount = 2;
        inView.frameCount = 4;
        inView.stride = 1;
        inView.readPtrs[0] = inL;
        inView.readPtrs[1] = inR;

        vmx::dsp::AudioBufferView outView{};
        outView.channelCount = 2;
        outView.frameCount = 4;
        outView.stride = 1;
        outView.writePtrs[0] = outL;
        outView.writePtrs[1] = outR;

        float gain = 1.0f;
        const float peak = vmx::dsp::applyRampedGain(inView, outView, gain, 0.0f, 0.25f);
        EXPECT_NEAR(gain, 0.0f, 1e-6f);
        EXPECT_NEAR(peak, 0.75f, 1e-6f);
        EXPECT_NEAR(outL[0], 0.75f, 1e-6f);
        EXPECT_NEAR(outL[1], 0.50f, 1e-6f);
        EXPECT_NEAR(outL[2], 0.25f, 1e-6f);
        EXPECT_NEAR(outL[3], 0.00f, 1e-6f);
        EXPECT_NEAR(outR[0], -0.75f, 1e-6f);
        EXPECT_NEAR(outR[3], 0.00f, 1e-6f);
    }

    // 3. Interleaved stereo -> Planar stereo
    {
        const float inData[6] = { 0.2f, 0.4f, 0.6f, 0.8f, -0.5f, 1.0f };
        float outL[3] = {};
        float outR[3] = {};

        vmx::dsp::AudioBufferView inView{};
        inView.channelCount = 2;
        inView.frameCount = 3;
        inView.stride = 2;
        inView.readPtrs[0] = inData;
        inView.readPtrs[1] = inData + 1;

        vmx::dsp::AudioBufferView outView{};
        outView.channelCount = 2;
        outView.frameCount = 3;
        outView.stride = 1;
        outView.writePtrs[0] = outL;
        outView.writePtrs[1] = outR;

        float gain = 1.0f;
        const float peak = vmx::dsp::applyRampedGain(inView, outView, gain, 1.0f);
        EXPECT_NEAR(peak, 1.0f, 1e-6f);
        EXPECT_NEAR(outL[0], 0.2f, 1e-6f);
        EXPECT_NEAR(outR[0], 0.4f, 1e-6f);
        EXPECT_NEAR(outL[1], 0.6f, 1e-6f);
        EXPECT_NEAR(outR[1], 0.8f, 1e-6f);
        EXPECT_NEAR(outL[2], -0.5f, 1e-6f);
        EXPECT_NEAR(outR[2], 1.0f, 1e-6f);
    }

    // 4. Planar stereo -> Interleaved stereo
    {
        const float inL[2] = { 0.25f, -0.75f };
        const float inR[2] = { 0.50f,  0.10f };
        float outData[4] = {};

        vmx::dsp::AudioBufferView inView{};
        inView.channelCount = 2;
        inView.frameCount = 2;
        inView.stride = 1;
        inView.readPtrs[0] = inL;
        inView.readPtrs[1] = inR;

        vmx::dsp::AudioBufferView outView{};
        outView.channelCount = 2;
        outView.frameCount = 2;
        outView.stride = 2;
        outView.writePtrs[0] = outData;
        outView.writePtrs[1] = outData + 1;

        float gain = 0.5f;
        const float peak = vmx::dsp::applyRampedGain(inView, outView, gain, 0.5f);
        EXPECT_NEAR(peak, 0.375f, 1e-6f);
        EXPECT_NEAR(outData[0], 0.125f, 1e-6f);
        EXPECT_NEAR(outData[1], 0.250f, 1e-6f);
        EXPECT_NEAR(outData[2], -0.375f, 1e-6f);
        EXPECT_NEAR(outData[3], 0.050f, 1e-6f);
    }
}

} // namespace

int main()
{
    testNotificationDispatcherOrderingAndExceptionSafety();
    testAudioSessionGettersObserversAndEpsilon();
    testAudioDeviceAndVolumeMixerLifecycle();
    testPeriodicWorkThread();
    testAudioDspGainRampingAndLayouts();

    if (g_failures == 0)
    {
        std::cout << "All vmx unit tests passed.\n";
        return 0;
    }

    std::cerr << g_failures << " unit test assertion(s) failed.\n";
    return 1;
}
