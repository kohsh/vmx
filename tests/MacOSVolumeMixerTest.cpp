/* ==== Test Includes ====================================================== */
#include "MacOSFakeCoreAudio.h"
#include "MacOSProcessTap.h"
#include "MacOSVolumeMixer.h"
#include "SystemSounds.h"
#include "TestHelpers.h"

/* ==== GoogleTest Includes ================================================ */
#include <gmock/gmock.h>
#include <gtest/gtest.h>

/* ==== Standard Library Includes ========================================== */
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

/* ==== Operating System Includes ========================================== */
#include <unistd.h>

namespace
{

using ::testing::_;
using ::testing::InSequence;
using ::testing::NiceMock;
using vmx::AudioDevice;
using vmx::MacOSProcessTap;
using vmx::MacOSVolumeMixer;
using vmx::PeakRate;
using vmx::VolumeMixerOptions;
using vmx::test::FakeCoreAudio;
using vmx::test::LogCounter;
using vmx::test::MockDeviceObserver;
using vmx::test::MockMixerObserver;
using vmx::test::flushDispatcher;

constexpr AudioDeviceID kDev1 = 10;
constexpr AudioDeviceID kDev2 = 20;

TEST(MacOSVolumeMixerTest, ListsOutputDevicesOnlyAndSkipsVmxAggregates)
{
    FakeCoreAudio fake;
    fake.addOutputDevice(kDev1, "uid-speakers", "Speakers", 2);
    // Input-only device (0 output channels, 1 input channel)
    fake.addOutputDevice(11, "uid-mic", "Microphone", 0);
    fake.setStreamConfig(11, kAudioObjectPropertyScopeInput, { 1 });
    // VMX's own private tap aggregate device
    fake.addOutputDevice(12, std::string(MacOSProcessTap::kAggregateUidPrefix) + "abc", "vmx-tap-agg-1", 2);

    fake.setSystemDevices({ kDev1, 11, 12 });
    fake.setDefaultOutputDevice(kDev1);
    fake.setDefaultSystemOutputDevice(kDev1);
    fake.setProcessList({});

    {
        auto mixer = std::make_shared<MacOSVolumeMixer>(VolumeMixerOptions{}, fake.api());
        const auto devices = mixer->getDevices();
        ASSERT_EQ(devices.size(), 1u);
        ASSERT_TRUE(devices.contains("uid-speakers"));
        auto dev = devices.at("uid-speakers").lock();
        ASSERT_NE(dev, nullptr);
        EXPECT_EQ(dev->getName(), "Speakers");
        EXPECT_TRUE(dev->isDefault());
        EXPECT_EQ(mixer->volumeMemoryError(), "");

        auto obs = std::make_shared<NiceMock<MockMixerObserver>>();
        EXPECT_CALL(*obs, onAudioDeviceAdded("uid-speakers", _)).Times(1);
        mixer->addObserver(obs, true);
        flushDispatcher();
    }

    EXPECT_EQ(fake.listenerCount(), 0u);
    EXPECT_EQ(fake.liveTapCount(), 0u);
    EXPECT_EQ(fake.liveAggregateCount(), 0u);
    EXPECT_EQ(fake.liveIOProcCount(), 0u);
}

TEST(MacOSVolumeMixerTest, DefaultDeviceAndChangeOfDefault)
{
    FakeCoreAudio fake;
    fake.addOutputDevice(kDev1, "uid-1", "Speakers", 2);
    fake.addOutputDevice(kDev2, "uid-2", "Headphones", 2);
    fake.setSystemDevices({ kDev1, kDev2 });
    fake.setDefaultOutputDevice(kDev1);
    fake.setDefaultSystemOutputDevice(kDev1);
    fake.setProcessList({});

    {
        auto mixer = std::make_shared<MacOSVolumeMixer>(VolumeMixerOptions{}, fake.api());
        const auto devices = mixer->getDevices();
        ASSERT_EQ(devices.size(), 2u);
        auto dev1 = devices.at("uid-1").lock();
        auto dev2 = devices.at("uid-2").lock();
        ASSERT_NE(dev1, nullptr);
        ASSERT_NE(dev2, nullptr);
        EXPECT_TRUE(dev1->isDefault());
        EXPECT_FALSE(dev2->isDefault());

        auto obs1 = std::make_shared<NiceMock<MockDeviceObserver>>();
        auto obs2 = std::make_shared<NiceMock<MockDeviceObserver>>();
        EXPECT_CALL(*obs1, onDefaultChange(false)).Times(1);
        EXPECT_CALL(*obs2, onDefaultChange(true)).Times(1);
        dev1->addObserver(obs1, false);
        dev2->addObserver(obs2, false);

        fake.setDefaultOutputDevice(kDev2);
        fake.fire(kAudioObjectSystemObject, kAudioHardwarePropertyDefaultOutputDevice, kAudioObjectPropertyScopeGlobal);
        flushDispatcher();

        EXPECT_FALSE(dev1->isDefault());
        EXPECT_TRUE(dev2->isDefault());
    }

    EXPECT_EQ(fake.listenerCount(), 0u);
}

TEST(MacOSVolumeMixerTest, DeviceAddedAndRemovedWhileRunning)
{
    FakeCoreAudio fake;
    fake.addOutputDevice(kDev1, "uid-1", "Speakers", 2);
    fake.setSystemDevices({ kDev1 });
    fake.setDefaultOutputDevice(kDev1);
    fake.setDefaultSystemOutputDevice(kDev1);
    fake.setProcessList({});

    {
        auto mixer = std::make_shared<MacOSVolumeMixer>(VolumeMixerOptions{}, fake.api());
        auto obs = std::make_shared<NiceMock<MockMixerObserver>>();
        {
            InSequence seq;
            EXPECT_CALL(*obs, onAudioDeviceAdded("uid-2", _)).Times(1);
            EXPECT_CALL(*obs, onAudioDeviceRemoved("uid-1")).Times(1);
        }
        mixer->addObserver(obs, false);

        // Hot-plug device 2
        fake.addOutputDevice(kDev2, "uid-2", "USB DAC", 2);
        fake.setSystemDevices({ kDev1, kDev2 });
        fake.fire(kAudioObjectSystemObject, kAudioHardwarePropertyDevices, kAudioObjectPropertyScopeGlobal);

        // Unplug device 1 and switch default to device 2
        fake.setSystemDevices({ kDev2 });
        fake.setDefaultOutputDevice(kDev2);
        fake.fire(kAudioObjectSystemObject, kAudioHardwarePropertyDevices, kAudioObjectPropertyScopeGlobal);
        flushDispatcher();

        const auto devices = mixer->getDevices();
        ASSERT_EQ(devices.size(), 1u);
        ASSERT_TRUE(devices.contains("uid-2"));
        auto dev2 = devices.at("uid-2").lock();
        ASSERT_NE(dev2, nullptr);
        EXPECT_TRUE(dev2->isDefault());
    }

    EXPECT_EQ(fake.listenerCount(), 0u);
}

TEST(MacOSVolumeMixerTest, ProcessesAppearGoAndOwnPidIsSkipped)
{
    FakeCoreAudio fake;
    fake.addOutputDevice(kDev1, "uid-1", "Speakers", 2);
    fake.setSystemDevices({ kDev1 });
    fake.setDefaultOutputDevice(kDev1);
    fake.setDefaultSystemOutputDevice(kDev1);

    // Normal app, self PID (must be skipped to prevent feedback loops), and a WebKit helper
    fake.addProcess(100, 1002001, "com.example.Player", { kDev1 }, 1);
    fake.addProcess(101, getpid(), "com.example.Self", { kDev1 }, 1);
    fake.addProcess(102, 1002002, "com.apple.WebKit.GPU", { kDev1 }, 1);
    fake.setProcessList({ 100, 101, 102 });

    {
        auto mixer = std::make_shared<MacOSVolumeMixer>(VolumeMixerOptions{}, fake.api());
        auto dev1 = mixer->getDevices().at("uid-1").lock();
        ASSERT_NE(dev1, nullptr);

        auto sessions = dev1->getSessions();
        ASSERT_EQ(sessions.size(), 2u);
        EXPECT_TRUE(sessions.contains("100"));
        EXPECT_TRUE(sessions.contains("102"));
        EXPECT_FALSE(sessions.contains("101"));

        auto devObs = std::make_shared<NiceMock<MockDeviceObserver>>();
        EXPECT_CALL(*devObs, onAudioSessionAdded("103", _)).Times(1);
        EXPECT_CALL(*devObs, onAudioSessionRemoved("100")).Times(1);
        EXPECT_CALL(*devObs, onAudioSessionRemoved("103")).Times(1);
        dev1->addObserver(devObs, false);

        // New process starts idle (no output devices), then attaches to kDev1 via process listener
        fake.addProcess(103, 1002003, "com.example.Synth", {}, 0);
        fake.setProcessList({ 100, 101, 102, 103 });
        fake.fire(kAudioObjectSystemObject, kAudioHardwarePropertyProcessObjectList, kAudioObjectPropertyScopeGlobal);
        EXPECT_FALSE(dev1->getSessions().contains("103"));

        fake.setArrayProperty<AudioDeviceID>(103, kAudioProcessPropertyDevices, kAudioObjectPropertyScopeOutput, { kDev1 });
        fake.fire(103, kAudioProcessPropertyDevices, kAudioObjectPropertyScopeOutput);
        EXPECT_TRUE(dev1->getSessions().contains("103"));

        // Processes 100 and 103 exit
        fake.setProcessList({ 101, 102 });
        fake.fire(kAudioObjectSystemObject, kAudioHardwarePropertyProcessObjectList, kAudioObjectPropertyScopeGlobal);
        flushDispatcher();

        sessions = dev1->getSessions();
        ASSERT_EQ(sessions.size(), 1u);
        EXPECT_TRUE(sessions.contains("102"));
    }

    EXPECT_EQ(fake.listenerCount(), 0u);
    EXPECT_EQ(fake.liveTapCount(), 0u);
    EXPECT_EQ(fake.liveAggregateCount(), 0u);
    EXPECT_EQ(fake.liveIOProcCount(), 0u);
}

TEST(MacOSVolumeMixerTest, TransientSystemProcessesGiveNoSessionAndUsePeakOnlyTaps)
{
    FakeCoreAudio fake;
    fake.addOutputDevice(kDev1, "uid-1", "Speakers", 2);
    fake.setSystemDevices({ kDev1 });
    fake.setDefaultOutputDevice(kDev1);
    fake.setDefaultSystemOutputDevice(kDev1);

    // 200: active via IsRunningOutput
    fake.addProcess(200, 1003001, "com.apple.PowerChime", { kDev1 }, 1);
    // 201: active via IsRunning (no IsRunningOutput property)
    fake.setProperty<pid_t>(201, kAudioProcessPropertyPID, kAudioObjectPropertyScopeGlobal, 1003002,
        kAudioObjectPropertyElementMain, false);
    fake.setStringProperty(201, kAudioProcessPropertyBundleID, kAudioObjectPropertyScopeGlobal, "com.apple.Siri");
    fake.setArrayProperty<AudioDeviceID>(201, kAudioProcessPropertyDevices, kAudioObjectPropertyScopeOutput, { kDev1 });
    fake.setProperty<UInt32>(201, kAudioProcessPropertyIsRunning, kAudioObjectPropertyScopeGlobal, 1u,
        kAudioObjectPropertyElementMain, false);
    // 202: neither running property present (defaults to running while attached to output device)
    fake.setProperty<pid_t>(202, kAudioProcessPropertyPID, kAudioObjectPropertyScopeGlobal, 1003003,
        kAudioObjectPropertyElementMain, false);
    fake.setStringProperty(202, kAudioProcessPropertyBundleID, kAudioObjectPropertyScopeGlobal, "com.apple.controlcenter");
    fake.setArrayProperty<AudioDeviceID>(202, kAudioProcessPropertyDevices, kAudioObjectPropertyScopeOutput, { kDev1 });

    fake.setProcessList({ 200, 201, 202 });

    {
        auto mixer = std::make_shared<MacOSVolumeMixer>(VolumeMixerOptions{}, fake.api());
        auto dev1 = mixer->getDevices().at("uid-1").lock();
        ASSERT_NE(dev1, nullptr);

        // No visible sessions, but 3 hidden peak-only taps
        EXPECT_TRUE(dev1->getSessions().empty());
        EXPECT_EQ(fake.liveTapCount(), 3u);

        // Stopping 200 drops its peak-only tap immediately
        fake.setProperty<UInt32>(200, kAudioProcessPropertyIsRunningOutput, kAudioObjectPropertyScopeGlobal, 0u,
            kAudioObjectPropertyElementMain, false);
        fake.fire(200, kAudioProcessPropertyIsRunningOutput, kAudioObjectPropertyScopeGlobal);
        EXPECT_EQ(fake.liveTapCount(), 2u);

        // Removing all transient processes drops remaining taps
        fake.setProcessList({});
        fake.fire(kAudioObjectSystemObject, kAudioHardwarePropertyProcessObjectList, kAudioObjectPropertyScopeGlobal);
        EXPECT_EQ(fake.liveTapCount(), 0u);
    }

    EXPECT_EQ(fake.listenerCount(), 0u);
    EXPECT_EQ(fake.liveTapCount(), 0u);
    EXPECT_EQ(fake.liveAggregateCount(), 0u);
    EXPECT_EQ(fake.liveIOProcCount(), 0u);
}

TEST(MacOSVolumeMixerTest, SystemSoundsFollowsSystemOutputDevice)
{
    FakeCoreAudio fake;
    fake.addOutputDevice(kDev1, "uid-main", "Speakers", 2);
    fake.addOutputDevice(kDev2, "uid-sfx", "Monitor", 2);
    fake.setSystemDevices({ kDev1, kDev2 });
    fake.setDefaultOutputDevice(kDev1);
    fake.setDefaultSystemOutputDevice(kDev2);

    // Idle systemsoundserverd (empty device list) should be pinned to DefaultSystemOutputDevice
    fake.addProcess(300, 1004001, "com.apple.systemsoundserverd", {}, 0);
    fake.setProcessList({ 300 });

    {
        auto mixer = std::make_shared<MacOSVolumeMixer>(VolumeMixerOptions{}, fake.api());
        auto dev1 = mixer->getDevices().at("uid-main").lock();
        auto dev2 = mixer->getDevices().at("uid-sfx").lock();
        ASSERT_NE(dev1, nullptr);
        ASSERT_NE(dev2, nullptr);

        EXPECT_TRUE(dev1->getSessions().empty());
        ASSERT_TRUE(dev2->getSessions().contains("300"));
        auto sfxSession = dev2->getSessions().at("300").lock();
        ASSERT_NE(sfxSession, nullptr);
        EXPECT_TRUE(sfxSession->isSystemSounds());
        EXPECT_EQ(sfxSession->getName(), std::string(vmx::kSystemSoundsName));

        // Changing DefaultSystemOutputDevice moves System Sounds to dev1
        fake.setDefaultSystemOutputDevice(kDev1);
        fake.fire(kAudioObjectSystemObject, kAudioHardwarePropertyDefaultSystemOutputDevice,
            kAudioObjectPropertyScopeGlobal);

        EXPECT_TRUE(dev2->getSessions().empty());
        EXPECT_TRUE(dev1->getSessions().contains("300"));

        // Without DefaultSystemOutputDevice, System Sounds follows DefaultOutputDevice, now dev2
        fake.setDefaultOutputDevice(kDev2);
        fake.removeProperty(kAudioObjectSystemObject, kAudioHardwarePropertyDefaultSystemOutputDevice,
            kAudioObjectPropertyScopeGlobal);
        fake.fire(kAudioObjectSystemObject, kAudioHardwarePropertyProcessObjectList, kAudioObjectPropertyScopeGlobal);
        EXPECT_TRUE(dev1->getSessions().empty());
        EXPECT_TRUE(dev2->getSessions().contains("300"));
    }

    EXPECT_EQ(fake.listenerCount(), 0u);
    EXPECT_EQ(fake.liveTapCount(), 0u);
}

TEST(MacOSVolumeMixerTest, HandlesMissingSystemPropertiesAndFailingRunLoopAndListeners)
{
    // Missing system properties and failing RunLoop set
    {
        FakeCoreAudio fake;
        fake.setPropertyError(kAudioObjectSystemObject, kAudioHardwarePropertyRunLoop,
            kAudioObjectPropertyScopeGlobal, FakeCoreAudio::ErrorOp::Set, kAudioHardwareUnspecifiedError);

        {
            auto mixer = std::make_shared<MacOSVolumeMixer>(VolumeMixerOptions{}, fake.api());
            EXPECT_TRUE(mixer->getDevices().empty());
        }
        EXPECT_EQ(fake.listenerCount(), 0u);
    }

    // Output device with no default output, and failing system + process listener registrations
    {
        FakeCoreAudio fake;
        fake.addOutputDevice(kDev1, "uid-1", "Speakers", 2);
        fake.addProcess(100, 1002001, "com.example.App", { kDev1 }, 1);
        fake.setSystemDevices({ kDev1 });
        fake.setProcessList({ 100 });

        fake.setPropertyError(kAudioObjectSystemObject, kAudioHardwarePropertyDevices,
            kAudioObjectPropertyScopeGlobal, FakeCoreAudio::ErrorOp::AddListener, kAudioHardwareUnspecifiedError);
        fake.setPropertyError(100, kAudioProcessPropertyDevices,
            kAudioObjectPropertyScopeOutput, FakeCoreAudio::ErrorOp::AddListener, kAudioHardwareUnspecifiedError);

        {
            auto mixer = std::make_shared<MacOSVolumeMixer>(VolumeMixerOptions{}, fake.api());
            const auto devices = mixer->getDevices();
            ASSERT_EQ(devices.size(), 1u);
            auto dev1 = devices.at("uid-1").lock();
            ASSERT_NE(dev1, nullptr);
            EXPECT_FALSE(dev1->isDefault());
            EXPECT_TRUE(dev1->getSessions().contains("100"));
        }

        EXPECT_EQ(fake.listenerCount(), 0u);
        EXPECT_EQ(fake.liveTapCount(), 0u);
        EXPECT_EQ(fake.liveAggregateCount(), 0u);
        EXPECT_EQ(fake.liveIOProcCount(), 0u);
    }
}

TEST(MacOSVolumeMixerTest, PeakThreadDeliversPeaksToObserverAndVolumeMemoryReportsErrors)
{
    FakeCoreAudio fake;
    fake.addOutputDevice(kDev1, "uid-1", "Speakers", 2);
    fake.setProperty<Float32>(kDev1, kAudioHardwareServiceDeviceProperty_VirtualMainVolume,
        kAudioObjectPropertyScopeOutput, 1.0f);
    fake.setProperty<UInt32>(kDev1, kAudioDevicePropertyMute, kAudioObjectPropertyScopeOutput, 0u);
    fake.addProcess(100, 1002001, "com.example.App", { kDev1 }, 1);
    fake.setSystemDevices({ kDev1 });
    fake.setDefaultOutputDevice(kDev1);
    fake.setDefaultSystemOutputDevice(kDev1);
    fake.setProcessList({ 100 });

    // Pointing volumeMemoryFile at a directory triggers an error reported by volumeMemoryError().
    VolumeMixerOptions options;
    options.volumeMemoryFile = std::filesystem::temp_directory_path();

    {
        auto mixer = std::make_shared<MacOSVolumeMixer>(options, fake.api());
        EXPECT_FALSE(mixer->volumeMemoryError().empty());
        ASSERT_EQ(fake.liveAggregateCount(), 1u);

        std::mutex cvMutex;
        std::condition_variable cv;
        float observedDevicePeak = 0.0f;

        auto obs = std::make_shared<NiceMock<MockMixerObserver>>();
        ON_CALL(*obs, onPeakSample(_, _, _))
            .WillByDefault([&](const std::string &deviceId, const std::string &sessionId, float peak)
            {
                if (deviceId == "uid-1" && sessionId.empty() && peak > 0.0f)
                {
                    std::lock_guard<std::mutex> lock(cvMutex);
                    observedDevicePeak = peak;
                    cv.notify_one();
                }
            });

        // Push audio into the tap, then enable peak sampling; the periodic thread
        // samples the device and delivers the non-zero peak to the observer.
        ASSERT_TRUE(fake.runAllIOProcs(std::vector<float>(512, 0.75f)));
        mixer->addObserver(obs, false, PeakRate::Hz40);

        {
            std::unique_lock<std::mutex> lock(cvMutex);
            ASSERT_TRUE(cv.wait_for(lock, std::chrono::seconds(5), [&]() { return observedDevicePeak > 0.0f; }));
        }
        EXPECT_NEAR(observedDevicePeak, 0.75f, 1e-4f);

        mixer->removeObserver(obs);
        flushDispatcher();
    }

    EXPECT_EQ(fake.listenerCount(), 0u);
    EXPECT_EQ(fake.liveTapCount(), 0u);
    EXPECT_EQ(fake.liveAggregateCount(), 0u);
    EXPECT_EQ(fake.liveIOProcCount(), 0u);
}

TEST(MacOSVolumeMixerTest, WhatIsMissingIsLoggedOnce)
{
    const auto fireDevices = [](FakeCoreAudio &fake) {
        fake.fire(kAudioObjectSystemObject, kAudioHardwarePropertyDevices);
    };
    {
        FakeCoreAudio fake;
        fake.setSystemDevices({});
        const LogCounter log("No active CoreAudio output devices found");
        auto mixer = std::make_shared<MacOSVolumeMixer>(VolumeMixerOptions{}, fake.api());
        fireDevices(fake);
        EXPECT_EQ(log.count(), 1);
    }
    {
        FakeCoreAudio fake;
        fake.addOutputDevice(kDev1, "uid-1", "Speakers", 2);
        fake.setSystemDevices({ kDev1 });
        const LogCounter log("No default CoreAudio output device");
        auto mixer = std::make_shared<MacOSVolumeMixer>(VolumeMixerOptions{}, fake.api());
        fireDevices(fake);
        EXPECT_EQ(log.count(), 1);
    }
    {
        FakeCoreAudio fake;
        fake.addOutputDevice(kDev1, "uid-1", "Speakers", 2);
        fake.setSystemDevices({ kDev1 });
        fake.setDefaultOutputDevice(kDev1);
        const LogCounter log("process object list property is unavailable");
        auto mixer = std::make_shared<MacOSVolumeMixer>(VolumeMixerOptions{}, fake.api());
        fake.fire(kAudioObjectSystemObject, kAudioHardwarePropertyDefaultOutputDevice);
        EXPECT_EQ(log.count(), 1);
    }
}

TEST(MacOSVolumeMixerTest, ATransientProcessOnAnUnlistedDeviceGetsNoTap)
{
    FakeCoreAudio fake;
    fake.addOutputDevice(kDev1, "uid-1", "Speakers", 2);
    fake.setSystemDevices({ kDev1 });
    fake.setDefaultOutputDevice(kDev1);
    fake.addProcess(200, 1003001, "com.apple.PowerChime", { kDev2 }, 1);
    fake.setProcessList({ 200 });

    auto mixer = std::make_shared<MacOSVolumeMixer>(VolumeMixerOptions{}, fake.api());
    EXPECT_TRUE(mixer->getDevices().at("uid-1").lock()->getSessions().empty());
    EXPECT_EQ(fake.liveTapCount(), 0u);
}

} // namespace
