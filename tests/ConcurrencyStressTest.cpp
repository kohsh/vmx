#include "TestHelpers.h"

#include <atomic>
#include <memory>
#include <string>
#include <thread>
#include <vector>

using vmx::AudioDevice;
using vmx::AudioSession;
using vmx::PeakRate;
using vmx::VolumeMixer;
using vmx::test::FakeAudioDevice;
using vmx::test::FakeAudioSession;
using vmx::test::FakeVolumeMixer;
using vmx::test::flushDispatcher;

namespace
{

class CountingSessionObserver : public AudioSession::Observer
{
public:
    void onNameChange(std::string) override { count.fetch_add(1, std::memory_order_relaxed); }
    void onIconPathChange(std::string) override { count.fetch_add(1, std::memory_order_relaxed); }
    void onStateChange(AudioSession::State) override { count.fetch_add(1, std::memory_order_relaxed); }
    void onVolumeChange(float) override { count.fetch_add(1, std::memory_order_relaxed); }
    void onMuteChange(bool) override { count.fetch_add(1, std::memory_order_relaxed); }
    void onControlCapabilityChange(AudioSession::ControlCapability) override { count.fetch_add(1, std::memory_order_relaxed); }

    std::atomic<int> count{0};
};

class CountingDeviceObserver : public AudioDevice::Observer
{
public:
    void onNameChange(std::string) override { count.fetch_add(1, std::memory_order_relaxed); }
    void onIconPathChange(std::string) override { count.fetch_add(1, std::memory_order_relaxed); }
    void onStateChange(AudioDevice::State) override { count.fetch_add(1, std::memory_order_relaxed); }
    void onDefaultChange(bool) override { count.fetch_add(1, std::memory_order_relaxed); }
    void onVolumeChange(float) override { count.fetch_add(1, std::memory_order_relaxed); }
    void onMuteChange(bool) override { count.fetch_add(1, std::memory_order_relaxed); }
    void onAudioSessionAdded(const std::string &, std::weak_ptr<AudioSession>) override { count.fetch_add(1, std::memory_order_relaxed); }
    void onAudioSessionRemoved(const std::string &) override { count.fetch_add(1, std::memory_order_relaxed); }

    std::atomic<int> count{0};
};

class CountingMixerObserver : public VolumeMixer::Observer
{
public:
    void onAudioDeviceAdded(const std::string &, std::weak_ptr<AudioDevice>) override { count.fetch_add(1, std::memory_order_relaxed); }
    void onAudioDeviceRemoved(const std::string &) override { count.fetch_add(1, std::memory_order_relaxed); }
    void onPeakSample(const std::string &, const std::string &, float) override { peaks.fetch_add(1, std::memory_order_relaxed); }

    std::atomic<int> count{0};
    std::atomic<int> peaks{0};
};

} // namespace

TEST(ConcurrencyStressTest, ParallelSessionUpdatesReadsAndObserverChurn)
{
    auto session = std::make_shared<FakeAudioSession>();
    auto persistentObs = std::make_shared<CountingSessionObserver>();
    session->addObserver(persistentObs, true);

    std::vector<std::thread> threads;

    // Writer threads mutating session state concurrently
    for (int w = 0; w < 3; ++w)
    {
        threads.emplace_back([&, w]()
        {
            for (int i = 0; i < 200; ++i)
            {
                session->changeVolume(static_cast<float>((i + w) % 101) / 100.0f);
                session->changeMute((i % 2) == 0);
                session->setPeak(static_cast<float>(i % 50) / 50.0f);
                session->setName("App-" + std::to_string((i + w) % 5));
            }
        });
    }

    // Reader thread hammering synchronous pull getters
    threads.emplace_back([&]()
    {
        for (int i = 0; i < 400; ++i)
        {
            const float vol = session->getVolume();
            EXPECT_GE(vol, 0.0f);
            EXPECT_LE(vol, 1.0f);
            (void)session->isMuted();
            (void)session->getName();
            (void)session->getPeak();
            (void)session->getControlCapability();
        }
    });

    // Observer churn thread adding, removing, and dropping short-lived observers
    threads.emplace_back([&]()
    {
        for (int i = 0; i < 100; ++i)
        {
            auto ephemeral = std::make_shared<CountingSessionObserver>();
            session->addObserver(ephemeral, (i % 2) == 0);
            if ((i % 3) == 0)
            {
                session->removeObserver(ephemeral);
            }
            // Otherwise let ephemeral expire naturally to exercise weak_ptr pruning
        }
    });

    for (auto &t : threads)
    {
        t.join();
    }

    flushDispatcher();
    EXPECT_GT(persistentObs->count.load(), 0);
}

TEST(ConcurrencyStressTest, ParallelMixerAndDeviceTopologyChurn)
{
    auto mixer = std::make_shared<FakeVolumeMixer>();
    auto mixerObs = std::make_shared<CountingMixerObserver>();
    mixer->addObserver(mixerObs, true, PeakRate::Hz40);

    auto device = std::make_shared<FakeAudioDevice>();
    auto deviceObs = std::make_shared<CountingDeviceObserver>();
    device->addObserver(deviceObs, true);
    mixer->attachDevice("main-dev", device);

    std::vector<std::thread> threads;

    threads.emplace_back([&]()
    {
        for (int i = 0; i < 100; ++i)
        {
            const std::string sid = "sess-" + std::to_string(i % 8);
            auto sess = std::make_shared<FakeAudioSession>();
            sess->changeVolume(0.5f);
            device->attachSession(sid, sess);
            sess->setPeak(static_cast<float>(i % 10) / 10.0f);
            if ((i % 2) == 1)
            {
                device->detachSession(sid);
            }
        }
    });

    threads.emplace_back([&]()
    {
        for (int i = 0; i < 100; ++i)
        {
            const std::string did = "extra-dev-" + std::to_string(i % 4);
            auto extra = std::make_shared<FakeAudioDevice>();
            mixer->attachDevice(did, extra);
            extra->setPeak(static_cast<float>(i % 10) / 10.0f);
            mixer->detachDevice(did);
        }
    });

    threads.emplace_back([&]()
    {
        for (int i = 0; i < 200; ++i)
        {
            (void)mixer->getDevices();
            (void)device->getSessions();
            device->changeVolume(static_cast<float>(i % 100) / 100.0f);
            device->setPeak(static_cast<float>(i % 7) / 7.0f);
        }
    });

    // Peak-rate churn: observers come, change rate and expire while peaks flow
    threads.emplace_back([&]()
    {
        for (int i = 0; i < 100; ++i)
        {
            auto ephemeral = std::make_shared<CountingMixerObserver>();
            mixer->addObserver(ephemeral, false, (i % 2) == 0 ? PeakRate::Hz10 : PeakRate::Hz20);
            mixer->setPeakRate(ephemeral, PeakRate::Hz5);
            if ((i % 3) == 0)
            {
                mixer->removeObserver(ephemeral);
            }
        }
    });

    for (auto &t : threads)
    {
        t.join();
    }

    flushDispatcher();
    EXPECT_GT(mixerObs->count.load(), 0);
    EXPECT_GT(mixerObs->peaks.load(), 0);
    EXPECT_GT(deviceObs->count.load(), 0);
}
