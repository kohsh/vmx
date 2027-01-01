/* ==== Application Includes =============================================== */
#include "TestHelpers.h"
#include "WindowsFakeAudio.h"
#include "WindowsVolumeMixer.h"

/* ==== Standard Library Includes ========================================== */
#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

using ::testing::_;
using ::testing::InSequence;
using ::testing::NiceMock;
using vmx::AudioDevice;
using vmx::LogLevel;
using vmx::PeakRate;
using vmx::WindowsVolumeMixer;
using vmx::test::ComRef;
using vmx::test::FakeAudioSessionControl;
using vmx::test::FakeDevice;
using vmx::test::FakeDeviceEnumerator;
using vmx::test::MockDeviceObserver;
using vmx::test::MockMixerObserver;
using vmx::test::ScopedLogCapture;
using vmx::test::flushDispatcher;
using vmx::test::makeFake;
using vmx::test::waitUntil;

namespace
{

struct PeakRecord
{
    std::string deviceId;
    std::string sessionId;
    float peak = 0.0f;
};

class RecordingPeakObserver : public vmx::VolumeMixer::Observer
{
public:
    void onAudioDeviceAdded(const std::string &, std::weak_ptr<AudioDevice>) override {}
    void onAudioDeviceRemoved(const std::string &) override {}

    void onPeakSample(const std::string &audioDeviceId, const std::string &audioSessionId, float peak) override
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_peaks.push_back({ audioDeviceId, audioSessionId, peak });
    }

    bool hasPeakNear(const std::string &deviceId, const std::string &sessionId, float expected, float eps = 1e-4f) const
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        for (const auto &rec : m_peaks)
        {
            if (rec.deviceId == deviceId &&
                rec.sessionId == sessionId &&
                std::abs(rec.peak - expected) <= eps)
            {
                return true;
            }
        }
        return false;
    }

    void clear()
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_peaks.clear();
    }

private:
    mutable std::mutex m_mutex;
    std::vector<PeakRecord> m_peaks;
};

} // namespace

/* ==== Construction & Initial Enumeration ================================= */

TEST(WindowsVolumeMixerTest, NullEnumeratorThrowsInvalidArgument)
{
    EXPECT_THROW((void)WindowsVolumeMixer(nullptr), std::invalid_argument);
}

TEST(WindowsVolumeMixerTest, EnumeratesActiveRenderDevicesMarksDefaultAndRestoresRefCounts)
{
    auto enumerator = makeFake<FakeDeviceEnumerator>();
    auto speakers = makeFake<FakeDevice>(L"dev-speakers", L"Speakers", eRender, DEVICE_STATE_ACTIVE);
    auto headphones = makeFake<FakeDevice>(L"dev-headphones", L"Headphones", eRender, DEVICE_STATE_ACTIVE);
    auto unplugged = makeFake<FakeDevice>(L"dev-unplugged", L"HDMI", eRender, DEVICE_STATE_UNPLUGGED);
    auto mic = makeFake<FakeDevice>(L"dev-mic", L"Microphone", eCapture, DEVICE_STATE_ACTIVE);

    auto sess = makeFake<FakeAudioSessionControl>(L"sess-1", L"Browser");
    speakers->addSession(sess);

    enumerator->addDevice(speakers, /*makeDefault=*/true);
    enumerator->addDevice(headphones, /*makeDefault=*/false);
    enumerator->addDevice(unplugged, /*makeDefault=*/false);
    enumerator->addDevice(mic, /*makeDefault=*/false);

    const LONG enumStartRef = enumerator->refCount();
    const LONG spkStartRef = speakers->refCount();
    const LONG hpStartRef = headphones->refCount();
    const LONG sessStartRef = sess->refCount();

    {
        auto mixer = std::make_unique<WindowsVolumeMixer>(enumerator.get());

        EXPECT_GT(enumerator->refCount(), enumStartRef);
        EXPECT_EQ(enumerator->clientCount(), 1u);
        EXPECT_FLOAT_EQ(mixer->maxVolume(), 1.0f);
        EXPECT_EQ(mixer->volumeMemoryError(), "");

        const auto devices = mixer->getDevices();
        ASSERT_EQ(devices.size(), 2u);
        ASSERT_TRUE(devices.contains("dev-speakers"));
        ASSERT_TRUE(devices.contains("dev-headphones"));
        EXPECT_FALSE(devices.contains("dev-unplugged"));
        EXPECT_FALSE(devices.contains("dev-mic"));

        auto spk = devices.at("dev-speakers").lock();
        auto hp = devices.at("dev-headphones").lock();
        ASSERT_NE(spk, nullptr);
        ASSERT_NE(hp, nullptr);
        EXPECT_EQ(spk->getName(), "Speakers");
        EXPECT_TRUE(spk->isDefault());
        EXPECT_EQ(spk->getSessions().size(), 1u);
        EXPECT_EQ(hp->getName(), "Headphones");
        EXPECT_FALSE(hp->isDefault());
    }

    EXPECT_EQ(enumerator->refCount(), enumStartRef);
    EXPECT_EQ(speakers->refCount(), spkStartRef);
    EXPECT_EQ(headphones->refCount(), hpStartRef);
    EXPECT_EQ(sess->refCount(), sessStartRef);
    EXPECT_TRUE(enumerator->allRefCountsAtBaseline());
    EXPECT_TRUE(enumerator->allCallbacksUnregistered());
}

TEST(WindowsVolumeMixerTest, ToleratesMissingDefaultEndpointOnHeadlessStartup)
{
    ScopedLogCapture logs;
    auto enumerator = makeFake<FakeDeviceEnumerator>();
    auto dev = makeFake<FakeDevice>(L"dev-only", L"Virtual Output", eRender, DEVICE_STATE_ACTIVE);
    enumerator->addDevice(dev, /*makeDefault=*/false);

    {
        WindowsVolumeMixer mixer(enumerator.get());
        const auto devices = mixer.getDevices();
        ASSERT_EQ(devices.size(), 1u);
        auto locked = devices.at("dev-only").lock();
        ASSERT_NE(locked, nullptr);
        EXPECT_FALSE(locked->isDefault());
    }

    EXPECT_TRUE(enumerator->allRefCountsAtBaseline());
    EXPECT_TRUE(logs.contains(LogLevel::Info, "WindowsVolumeMixer", "No default audio render endpoint"));
}

/* ==== Hot-Plug, Removal, State, Default & Name Events ==================== */

TEST(WindowsVolumeMixerTest, HotPlugAddsActiveRenderDeviceAndIgnoresDuplicatesCaptureAndInactive)
{
    ScopedLogCapture logs;
    auto enumerator = makeFake<FakeDeviceEnumerator>();
    auto initialDev = makeFake<FakeDevice>(L"dev-1", L"Speakers", eRender, DEVICE_STATE_ACTIVE);
    enumerator->addDevice(initialDev, /*makeDefault=*/true);

    auto hotRender = makeFake<FakeDevice>(L"dev-hot", L"USB DAC", eRender, DEVICE_STATE_ACTIVE);
    auto hotCapture = makeFake<FakeDevice>(L"dev-cap", L"USB Mic", eCapture, DEVICE_STATE_ACTIVE);
    auto hotInactive = makeFake<FakeDevice>(L"dev-off", L"Off HDMI", eRender, DEVICE_STATE_UNPLUGGED);
    auto hotNoEndpoint = makeFake<FakeDevice>(L"dev-noep", L"NoEndpoint", eRender, DEVICE_STATE_ACTIVE);
    hotNoEndpoint->faults().fail("QueryInterface_IMMEndpoint", E_NOINTERFACE);
    auto hotNoFlow = makeFake<FakeDevice>(L"dev-noflow", L"NoFlow", eRender, DEVICE_STATE_ACTIVE);
    hotNoFlow->faults().fail("GetDataFlow", E_FAIL);
    auto hotNoState = makeFake<FakeDevice>(L"dev-nostate", L"NoState", eRender, DEVICE_STATE_ACTIVE);
    hotNoState->faults().fail("GetState", E_FAIL);
    auto hotBrokenCtor = makeFake<FakeDevice>(L"dev-broken", L"Broken", eRender, DEVICE_STATE_ACTIVE);
    hotBrokenCtor->faults().fail("Activate_IAudioEndpointVolume", E_FAIL);

    const LONG hotRenderStartRef = hotRender->refCount();

    {
        auto mixer = std::make_shared<WindowsVolumeMixer>(enumerator.get());
        auto obs = std::make_shared<NiceMock<MockMixerObserver>>();
        EXPECT_CALL(*obs, onAudioDeviceAdded("dev-hot", _)).Times(1);
        mixer->addObserver(obs, false);

        // Register all candidate devices in the enumerator and set hotRender as the new default.
        enumerator->addDevice(hotCapture);
        enumerator->addDevice(hotInactive);
        enumerator->addDevice(hotNoEndpoint);
        enumerator->addDevice(hotNoFlow);
        enumerator->addDevice(hotNoState);
        enumerator->addDevice(hotBrokenCtor);
        enumerator->addDevice(hotRender, /*makeDefault=*/true);

        // Fire all ignored/failing candidates before the valid render device. Because m_deviceEvents
        // is strictly FIFO, once dev-hot appears every preceding event has finished.
        EXPECT_EQ(enumerator->fireDeviceAdded(nullptr)[0], S_OK);
        EXPECT_EQ(enumerator->fireDeviceAdded(L"")[0], S_OK);
        EXPECT_EQ(enumerator->fireDeviceAdded(L"dev-1")[0], S_OK); // duplicate of already-tracked
        EXPECT_EQ(enumerator->fireDeviceAdded(L"dev-missing")[0], S_OK); // GetDevice -> E_NOTFOUND
        EXPECT_EQ(enumerator->fireDeviceAdded(L"dev-cap")[0], S_OK);
        EXPECT_EQ(enumerator->fireDeviceAdded(L"dev-off")[0], S_OK);
        EXPECT_EQ(enumerator->fireDeviceAdded(L"dev-noep")[0], S_OK);
        EXPECT_EQ(enumerator->fireDeviceAdded(L"dev-noflow")[0], S_OK);
        EXPECT_EQ(enumerator->fireDeviceAdded(L"dev-nostate")[0], S_OK);
        EXPECT_EQ(enumerator->fireDeviceAdded(L"dev-broken")[0], S_OK);
        EXPECT_EQ(enumerator->fireDeviceAdded(L"dev-hot")[0], S_OK);

        ASSERT_TRUE(waitUntil([&] { return mixer->getDevices().contains("dev-hot"); }));
        flushDispatcher();

        const auto devices = mixer->getDevices();
        EXPECT_EQ(devices.size(), 2u);
        auto added = devices.at("dev-hot").lock();
        ASSERT_NE(added, nullptr);
        EXPECT_EQ(added->getName(), "USB DAC");
        EXPECT_TRUE(added->isDefault());

        // Firing OnDeviceAdded again for dev-hot is a no-op.
        EXPECT_EQ(enumerator->fireDeviceAdded(L"dev-hot")[0], S_OK);
    }

    EXPECT_EQ(hotRender->refCount(), hotRenderStartRef + 1); // local + enumerator
    EXPECT_TRUE(enumerator->allRefCountsAtBaseline());
    EXPECT_TRUE(logs.contains(LogLevel::Info, "WindowsVolumeMixer", "Failed to open hot-plugged device"));
    EXPECT_TRUE(logs.contains(LogLevel::Info, "WindowsVolumeMixer", "Failed to query IMMEndpoint"));
    EXPECT_TRUE(logs.contains(LogLevel::Info, "WindowsVolumeMixer", "Failed to query data flow"));
    EXPECT_TRUE(logs.contains(LogLevel::Info, "WindowsVolumeMixer", "Failed to query state"));
    EXPECT_TRUE(logs.contains(LogLevel::Info, "WindowsVolumeMixer", "Queued task failed"));
}

TEST(WindowsVolumeMixerTest, HotPlugHandlesDefaultEndpointQueryFailuresGracefully)
{
    ScopedLogCapture logs;
    auto enumerator = makeFake<FakeDeviceEnumerator>();
    auto devA = makeFake<FakeDevice>(L"dev-a", L"Device A", eRender, DEVICE_STATE_ACTIVE);
    auto devB = makeFake<FakeDevice>(L"dev-b", L"Device B", eRender, DEVICE_STATE_ACTIVE);
    auto devC = makeFake<FakeDevice>(L"dev-c", L"Device C", eRender, DEVICE_STATE_ACTIVE);
    auto brokenDefault = makeFake<FakeDevice>(L"dev-def", L"Default", eRender, DEVICE_STATE_ACTIVE);

    {
        auto mixer = std::make_shared<WindowsVolumeMixer>(enumerator.get());

        // 1) GetDefaultAudioEndpoint returns E_NOTFOUND (no default set) -> no error log, isDefault == false.
        enumerator->addDevice(devA, false);
        enumerator->fireDeviceAdded(L"dev-a");
        ASSERT_TRUE(waitUntil([&] { return mixer->getDevices().contains("dev-a"); }));
        EXPECT_FALSE(mixer->getDevices().at("dev-a").lock()->isDefault());

        // 2) GetDefaultAudioEndpoint returns E_FAIL -> logs Info, still adds device with isDefault == false.
        enumerator->faults().failOnce("GetDefaultAudioEndpoint", E_FAIL);
        enumerator->addDevice(devB, false);
        enumerator->fireDeviceAdded(L"dev-b");
        ASSERT_TRUE(waitUntil([&] { return mixer->getDevices().contains("dev-b"); }));
        EXPECT_FALSE(mixer->getDevices().at("dev-b").lock()->isDefault());
        EXPECT_TRUE(logs.contains(LogLevel::Info, "WindowsVolumeMixer", "GetDefaultAudioEndpoint failed"));

        // 3) Default endpoint exists, but its GetId fails -> logs Info, still adds devC with isDefault == false.
        enumerator->addDevice(brokenDefault, /*makeDefault=*/true);
        brokenDefault->faults().failOnce("GetId", E_FAIL);
        enumerator->addDevice(devC, false);
        enumerator->fireDeviceAdded(L"dev-c");
        ASSERT_TRUE(waitUntil([&] { return mixer->getDevices().contains("dev-c"); }));
        EXPECT_FALSE(mixer->getDevices().at("dev-c").lock()->isDefault());
        EXPECT_TRUE(logs.contains(LogLevel::Info, "WindowsVolumeMixer", "Default endpoint GetId failed"));
    }

    EXPECT_TRUE(enumerator->allRefCountsAtBaseline());
}

TEST(WindowsVolumeMixerTest, DeviceRemovalStateChangesAndReconnectionWorkInOrder)
{
    auto enumerator = makeFake<FakeDeviceEnumerator>();
    auto dev1 = makeFake<FakeDevice>(L"dev-1", L"Speakers", eRender, DEVICE_STATE_ACTIVE);
    auto dev2 = makeFake<FakeDevice>(L"dev-2", L"Headphones", eRender, DEVICE_STATE_ACTIVE);
    enumerator->addDevice(dev1, /*makeDefault=*/true);
    enumerator->addDevice(dev2, /*makeDefault=*/false);

    const LONG dev1Baseline = dev1->refCount();
    const LONG dev2Baseline = dev2->refCount();

    {
        auto mixer = std::make_shared<WindowsVolumeMixer>(enumerator.get());
        auto mixObs = std::make_shared<NiceMock<MockMixerObserver>>();
        mixer->addObserver(mixObs, false);

        auto dev2Obs = std::make_shared<NiceMock<MockDeviceObserver>>();
        {
            // State change must arrive BEFORE the device is removed from the mixer.
            InSequence seq;
            EXPECT_CALL(*mixObs, onAudioDeviceRemoved("dev-unknown"));
            EXPECT_CALL(*dev2Obs, onStateChange(AudioDevice::State::Unplugged));
            EXPECT_CALL(*mixObs, onAudioDeviceRemoved("dev-2"));
            EXPECT_CALL(*mixObs, onAudioDeviceAdded("dev-2", _));
            EXPECT_CALL(*mixObs, onAudioDeviceRemoved("dev-1"));
        }
        auto dev2Ptr = mixer->getDevices().at("dev-2").lock();
        ASSERT_NE(dev2Ptr, nullptr);
        dev2Ptr->addObserver(dev2Obs, false);

        // Null and unknown IDs are safe no-ops.
        EXPECT_EQ(enumerator->fireDeviceRemoved(nullptr)[0], S_OK);
        EXPECT_EQ(enumerator->fireDeviceRemoved(L"dev-unknown")[0], S_OK);
        EXPECT_EQ(enumerator->fireDeviceStateChanged(nullptr, DEVICE_STATE_UNPLUGGED)[0], S_OK);
        EXPECT_EQ(enumerator->fireDeviceStateChanged(L"dev-unknown", DEVICE_STATE_UNPLUGGED)[0], S_OK);

        // Active state change on an already-tracked device keeps it tracked without duplicating.
        EXPECT_EQ(enumerator->fireDeviceStateChanged(L"dev-1", DEVICE_STATE_ACTIVE)[0], S_OK);

        // Unplugging dev-2 publishes Unplugged state, removes it, and drops its COM refs.
        dev2Ptr.reset();
        dev2->setState(DEVICE_STATE_UNPLUGGED);
        EXPECT_EQ(enumerator->fireDeviceStateChanged(L"dev-2", DEVICE_STATE_UNPLUGGED)[0], S_OK);
        // The device leaves the map before the worker thread releases its COM references: wait
        // for both. +1 from the mixer's initial IMMDeviceCollection.
        ASSERT_TRUE(waitUntil([&] {
            return !mixer->getDevices().contains("dev-2") && dev2->refCount() == dev2Baseline + 1;
        }));

        // Re-plugging dev-2 (state becomes ACTIVE) re-adds it via tryAddRenderDevice.
        dev2->setState(DEVICE_STATE_ACTIVE);
        EXPECT_EQ(enumerator->fireDeviceStateChanged(L"dev-2", DEVICE_STATE_ACTIVE)[0], S_OK);
        ASSERT_TRUE(waitUntil([&] { return mixer->getDevices().contains("dev-2"); }));

        // Removing dev-1 directly via OnDeviceRemoved.
        EXPECT_EQ(enumerator->fireDeviceRemoved(L"dev-1")[0], S_OK);
        ASSERT_TRUE(waitUntil([&] { return !mixer->getDevices().contains("dev-1"); }));
        flushDispatcher();
    }

    EXPECT_EQ(dev1->refCount(), dev1Baseline);
    EXPECT_EQ(dev2->refCount(), dev2Baseline);
    EXPECT_TRUE(enumerator->allRefCountsAtBaseline());
    EXPECT_TRUE(enumerator->allCallbacksUnregistered());
}

TEST(WindowsVolumeMixerTest, DefaultDeviceChangedFiltersFlowAndRoleAndHandlesClear)
{
    auto enumerator = makeFake<FakeDeviceEnumerator>();
    auto dev1 = makeFake<FakeDevice>(L"dev-1", L"Speakers", eRender, DEVICE_STATE_ACTIVE);
    auto dev2 = makeFake<FakeDevice>(L"dev-2", L"Headphones", eRender, DEVICE_STATE_ACTIVE);
    enumerator->addDevice(dev1, /*makeDefault=*/true);
    enumerator->addDevice(dev2, /*makeDefault=*/false);

    {
        auto mixer = std::make_shared<WindowsVolumeMixer>(enumerator.get());
        auto d1 = mixer->getDevices().at("dev-1").lock();
        auto d2 = mixer->getDevices().at("dev-2").lock();
        ASSERT_NE(d1, nullptr);
        ASSERT_NE(d2, nullptr);

        auto obs1 = std::make_shared<NiceMock<MockDeviceObserver>>();
        auto obs2 = std::make_shared<NiceMock<MockDeviceObserver>>();
        {
            InSequence seq;
            EXPECT_CALL(*obs1, onDefaultChange(false)).Times(1);
        }
        {
            InSequence seq;
            EXPECT_CALL(*obs2, onDefaultChange(true));
            EXPECT_CALL(*obs2, onDefaultChange(false));
        }
        d1->addObserver(obs1, false);
        d2->addObserver(obs2, false);

        // Non-render flows and non-console roles must be ignored.
        EXPECT_EQ(enumerator->fireDefaultDeviceChanged(eCapture, eConsole, L"dev-2")[0], S_OK);
        EXPECT_EQ(enumerator->fireDefaultDeviceChanged(eRender, eMultimedia, L"dev-2")[0], S_OK);
        EXPECT_EQ(enumerator->fireDefaultDeviceChanged(eRender, eCommunications, L"dev-2")[0], S_OK);

        // Console render change switches default from dev-1 to dev-2.
        EXPECT_EQ(enumerator->fireDefaultDeviceChanged(eRender, eConsole, L"dev-2")[0], S_OK);
        ASSERT_TRUE(waitUntil([&] { return d2->isDefault() && !d1->isDefault(); }));

        // Null device ID clears default on all devices.
        EXPECT_EQ(enumerator->fireDefaultDeviceChanged(eRender, eConsole, nullptr)[0], S_OK);
        ASSERT_TRUE(waitUntil([&] { return !d2->isDefault() && !d1->isDefault(); }));

        flushDispatcher();
    }

    EXPECT_TRUE(enumerator->allRefCountsAtBaseline());
}

TEST(WindowsVolumeMixerTest, PropertyValueChangedUpdatesDeviceNameAndFiltersOtherKeys)
{
    ScopedLogCapture logs;
    auto enumerator = makeFake<FakeDeviceEnumerator>();
    auto dev = makeFake<FakeDevice>(L"dev-rename", L"Old Speakers", eRender, DEVICE_STATE_ACTIVE);
    enumerator->addDevice(dev, /*makeDefault=*/true);

    {
        auto mixer = std::make_shared<WindowsVolumeMixer>(enumerator.get());
        auto device = mixer->getDevices().at("dev-rename").lock();
        ASSERT_NE(device, nullptr);

        auto obs = std::make_shared<NiceMock<MockDeviceObserver>>();
        EXPECT_CALL(*obs, onNameChange("New Speakers")).Times(1);
        device->addObserver(obs, false);

        // Verify QueryInterface on CMMNotificationClient.
        auto clients = enumerator->clients();
        ASSERT_EQ(clients.size(), 1u);
        void *qiPtr = nullptr;
        EXPECT_EQ(clients[0]->QueryInterface(IID_IUnknown, &qiPtr), S_OK);
        ASSERT_NE(qiPtr, nullptr);
        static_cast<IUnknown *>(qiPtr)->Release();

        qiPtr = nullptr;
        EXPECT_EQ(clients[0]->QueryInterface(__uuidof(IMMNotificationClient), &qiPtr), S_OK);
        ASSERT_NE(qiPtr, nullptr);
        static_cast<IUnknown *>(qiPtr)->Release();

        qiPtr = reinterpret_cast<void *>(0x1);
        EXPECT_EQ(clients[0]->QueryInterface(__uuidof(IMMDevice), &qiPtr), E_NOINTERFACE);
        EXPECT_EQ(qiPtr, nullptr);
        clients.clear();

        // Ignored notifications: null ID, wrong PROPERTYKEY, unknown device.
        EXPECT_EQ(enumerator->firePropertyValueChanged(nullptr, PKEY_Device_DeviceDesc)[0], S_OK);
        EXPECT_EQ(enumerator->firePropertyValueChanged(L"dev-rename", PKEY_Device_FriendlyName)[0], S_OK);
        EXPECT_EQ(enumerator->firePropertyValueChanged(L"dev-unknown", PKEY_Device_DeviceDesc)[0], S_OK);

        // GetValue failure logs Info and keeps old name.
        dev->propertyStore()->faults().failOnce("GetValue", E_FAIL);
        EXPECT_EQ(enumerator->firePropertyValueChanged(L"dev-rename", PKEY_Device_DeviceDesc)[0], S_OK);
        ASSERT_TRUE(waitUntil([&] {
            return logs.contains(LogLevel::Info, "WindowsVolumeMixer", "Failed to read updated name");
        }));
        EXPECT_EQ(device->getName(), "Old Speakers");

        // Non-string PROPVARIANT keeps old name.
        dev->propertyStore()->setEmpty(PKEY_Device_DeviceDesc);
        EXPECT_EQ(enumerator->firePropertyValueChanged(L"dev-rename", PKEY_Device_DeviceDesc)[0], S_OK);

        // Valid updated string updates device name and notifies observers.
        dev->propertyStore()->setDeviceDesc(L"New Speakers");
        EXPECT_EQ(enumerator->firePropertyValueChanged(L"dev-rename", PKEY_Device_DeviceDesc)[0], S_OK);
        ASSERT_TRUE(waitUntil([&] { return device->getName() == "New Speakers"; }));
        flushDispatcher();
    }

    EXPECT_TRUE(enumerator->allRefCountsAtBaseline());
}

/* ==== Peak Metering & Error Throttling =================================== */

TEST(WindowsVolumeMixerTest, PeakPollingDeliversDeviceAndSessionPeaksAndThrottlesSessionErrors)
{
    ScopedLogCapture logs;
    auto enumerator = makeFake<FakeDeviceEnumerator>();
    auto dev = makeFake<FakeDevice>(L"dev-peak", L"Speakers", eRender, DEVICE_STATE_ACTIVE);
    auto sess = makeFake<FakeAudioSessionControl>(L"sess-peak", L"Player");
    dev->meter()->setPeak(0.1f);
    sess->meter()->setPeak(0.2f);
    dev->addSession(sess);
    enumerator->addDevice(dev, /*makeDefault=*/true);

    {
        auto mixer = std::make_shared<WindowsVolumeMixer>(enumerator.get());
        auto peakObs = std::make_shared<RecordingPeakObserver>();
        mixer->addObserver(peakObs, false, PeakRate::Hz40);

        // Update fake meters and verify both device and session peaks flow through PeriodicWorkThread.
        dev->meter()->setPeak(0.75f);
        sess->meter()->setPeak(0.55f);
        ASSERT_TRUE(waitUntil([&] {
            return peakObs->hasPeakNear("dev-peak", "", 0.75f) &&
                   peakObs->hasPeakNear("dev-peak", "sess-peak", 0.55f);
        }));

        // Device GetPeakValue failure logs at Debug and reports 0.0f.
        dev->meter()->faults().fail("GetPeakValue", E_FAIL);
        ASSERT_TRUE(waitUntil([&] {
            return peakObs->hasPeakNear("dev-peak", "", 0.0f) &&
                   logs.contains(LogLevel::Debug, "WindowsAudioDevice", "Device GetPeakValue failed");
        }));
        dev->meter()->faults().clear("GetPeakValue");

        // Session GetPeakValue failure logs once per outage (latched) and reports 0.0f.
        sess->meter()->faults().fail("GetPeakValue", AUDCLNT_E_DEVICE_INVALIDATED);
        const int callsAfterFail = sess->meter()->faults().callCount("GetPeakValue");
        ASSERT_TRUE(waitUntil([&] {
            return sess->meter()->faults().callCount("GetPeakValue") >= callsAfterFail + 3 &&
                   peakObs->hasPeakNear("dev-peak", "sess-peak", 0.0f);
        }));
        EXPECT_EQ(logs.count(LogLevel::Info, "WindowsAudioSession", "GetPeakValue failed"), 1u);

        // Recovery clears the latch so a second outage logs a second time.
        sess->meter()->setPeak(0.85f);
        sess->meter()->faults().clear("GetPeakValue");
        ASSERT_TRUE(waitUntil([&] { return peakObs->hasPeakNear("dev-peak", "sess-peak", 0.85f); }));

        sess->meter()->faults().fail("GetPeakValue", E_FAIL);
        const int callsAfterSecondFail = sess->meter()->faults().callCount("GetPeakValue");
        ASSERT_TRUE(waitUntil([&] {
            return sess->meter()->faults().callCount("GetPeakValue") >= callsAfterSecondFail + 2 &&
                   logs.count(LogLevel::Info, "WindowsAudioSession", "GetPeakValue failed") >= 2u;
        }));
        EXPECT_EQ(logs.count(LogLevel::Info, "WindowsAudioSession", "GetPeakValue failed"), 2u);

        mixer->removeObserver(peakObs);
    }

    EXPECT_TRUE(enumerator->allRefCountsAtBaseline());
    EXPECT_TRUE(enumerator->allCallbacksUnregistered());
}

/* ==== Constructor Failure Matrix ========================================= */

TEST(WindowsVolumeMixerTest, ConstructorThrowsAndReleasesComObjectsOnEveryHresultFailure)
{
    struct FailureCase
    {
        const char *label;
        std::function<void(FakeDeviceEnumerator &, FakeDevice &)> inject;
    };

    const std::vector<FailureCase> cases = {
        { "EnumAudioEndpoints", [](FakeDeviceEnumerator &e, FakeDevice &) { e.faults().fail("EnumAudioEndpoints", E_FAIL); } },
        { "Collection::GetCount", [](FakeDeviceEnumerator &e, FakeDevice &) { e.setCollectionErrors(E_FAIL, S_OK); } },
        { "GetDefaultAudioEndpoint", [](FakeDeviceEnumerator &e, FakeDevice &) { e.faults().fail("GetDefaultAudioEndpoint", E_FAIL); } },
        { "DefaultDevice::GetId", [](FakeDeviceEnumerator &, FakeDevice &d) { d.faults().failOnce("GetId", E_FAIL, 0); } },
        { "Collection::Item", [](FakeDeviceEnumerator &e, FakeDevice &) { e.setCollectionErrors(S_OK, E_FAIL); } },
        { "EnumeratedDevice::GetId", [](FakeDeviceEnumerator &, FakeDevice &d) { d.faults().failOnce("GetId", E_FAIL, 1); } },
        { "DeviceCtorFailure", [](FakeDeviceEnumerator &, FakeDevice &d) { d.faults().fail("Activate_IAudioEndpointVolume", E_FAIL); } },
        { "RegisterEndpointNotificationCallback", [](FakeDeviceEnumerator &e, FakeDevice &) { e.faults().fail("RegisterEndpointNotificationCallback", E_FAIL); } },
    };

    for (const auto &tc : cases)
    {
        SCOPED_TRACE(tc.label);
        auto enumerator = makeFake<FakeDeviceEnumerator>();
        auto dev = makeFake<FakeDevice>(L"dev-fail", L"Broken", eRender, DEVICE_STATE_ACTIVE);
        enumerator->addDevice(dev, /*makeDefault=*/true);

        tc.inject(*enumerator, *dev);
        const LONG enumStartRef = enumerator->refCount();
        const LONG devStartRef = dev->refCount();

        EXPECT_THROW((void)WindowsVolumeMixer(enumerator.get()), std::runtime_error);
        EXPECT_EQ(enumerator->refCount(), enumStartRef);
        EXPECT_EQ(dev->refCount(), devStartRef);
        EXPECT_TRUE(enumerator->allRefCountsAtBaseline());
    }
}
