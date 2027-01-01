/* ==== Test Includes ====================================================== */
#include "MacOSAudioDevice.h"
#include "MacOSFakeCoreAudio.h"
#include "TestHelpers.h"

/* ==== GoogleTest Includes ================================================ */
#include <gmock/gmock.h>
#include <gtest/gtest.h>

/* ==== Standard Library Includes ========================================== */
#include <limits>
#include <memory>
#include <string>
#include <vector>

namespace
{

using ::testing::_;
using ::testing::FloatNear;
using ::testing::NiceMock;
using vmx::AudioDevice;
using vmx::MacOSAudioDevice;
using vmx::MacOSSessionStateCache;
using vmx::test::FakeCoreAudio;
using vmx::test::LogCounter;
using vmx::test::MockDeviceObserver;
using vmx::test::flushDispatcher;

constexpr AudioDeviceID kDevId = 42;

TEST(MacOSAudioDeviceTest, MetadataIconDefaultAndAvailabilityState)
{
    FakeCoreAudio fake;
    fake.addOutputDevice(kDevId, "uid-speakers", "Built-in Speakers", 2);
    fake.setUrlProperty(kDevId, kAudioDevicePropertyIcon, kAudioObjectPropertyScopeGlobal, "/System/Speakers.icns");

    {
        auto device = std::make_shared<MacOSAudioDevice>(kDevId, true, nullptr, nullptr, fake.api());
        EXPECT_EQ(device->getUid(), "uid-speakers");
        EXPECT_EQ(device->getDeviceId(), kDevId);
        EXPECT_EQ(device->getName(), "Built-in Speakers");
        EXPECT_EQ(device->getIconPath(), "/System/Speakers.icns");
        EXPECT_EQ(device->getState(), AudioDevice::State::Active);
        EXPECT_TRUE(device->isDefault());
        EXPECT_FLOAT_EQ(device->getPeak(), 0.0f);

        auto obs = std::make_shared<NiceMock<MockDeviceObserver>>();
        EXPECT_CALL(*obs, onDefaultChange(false)).Times(1);
        device->addObserver(obs, false);
        device->setDefaultDevice(false);
        flushDispatcher();
        EXPECT_FALSE(device->isDefault());
    }
    EXPECT_EQ(fake.listenerCount(), 0u);

    // Jack unplugged -> State::Unplugged
    fake.setProperty<UInt32>(kDevId, kAudioDevicePropertyJackIsConnected, kAudioObjectPropertyScopeOutput, 0u);
    {
        auto device = std::make_shared<MacOSAudioDevice>(kDevId, false, nullptr, nullptr, fake.api());
        EXPECT_EQ(device->getState(), AudioDevice::State::Unplugged);
    }

    // Device not alive takes precedence over jack state -> State::NotPresent
    fake.setProperty<UInt32>(kDevId, kAudioDevicePropertyDeviceIsAlive, kAudioObjectPropertyScopeGlobal, 0u);
    {
        auto device = std::make_shared<MacOSAudioDevice>(kDevId, false, nullptr, nullptr, fake.api());
        EXPECT_EQ(device->getState(), AudioDevice::State::NotPresent);
    }

    EXPECT_EQ(fake.listenerCount(), 0u);
}

TEST(MacOSAudioDeviceTest, FallsBackToNumericUidAndUidAsNameWhenMissing)
{
    FakeCoreAudio fake;
    fake.setStreamConfig(kDevId, kAudioObjectPropertyScopeOutput, { 2 });

    {
        auto device = std::make_shared<MacOSAudioDevice>(kDevId, false, nullptr, nullptr, fake.api());
        EXPECT_EQ(device->getUid(), "42");
        EXPECT_EQ(device->getName(), "42");
        EXPECT_EQ(device->getIconPath(), "");
        EXPECT_EQ(device->getState(), AudioDevice::State::Active);
    }
    EXPECT_EQ(fake.listenerCount(), 0u);
}

TEST(MacOSAudioDeviceTest, VolumeThreeTiersReadWriteUnsettableAndFailing)
{
    // Tier 1: VirtualMainVolume
    {
        FakeCoreAudio fake;
        fake.addOutputDevice(kDevId, "uid-t1", "Tier1", 2);
        fake.setProperty<Float32>(kDevId, kAudioHardwareServiceDeviceProperty_VirtualMainVolume,
            kAudioObjectPropertyScopeOutput, 0.35f);

        auto device = std::make_shared<MacOSAudioDevice>(kDevId, false, nullptr, nullptr, fake.api());
        EXPECT_FLOAT_EQ(device->getVolume(), 0.35f);

        EXPECT_TRUE(device->changeVolume(0.75f));
        EXPECT_FLOAT_EQ(device->getVolume(), 0.75f);

        EXPECT_TRUE(device->changeVolume(1.5f));
        EXPECT_FLOAT_EQ(device->getVolume(), 1.0f);

        fake.setPropertyError(kDevId, kAudioHardwareServiceDeviceProperty_VirtualMainVolume,
            kAudioObjectPropertyScopeOutput, FakeCoreAudio::ErrorOp::Set, kAudioHardwareUnspecifiedError);
        EXPECT_FALSE(device->changeVolume(0.2f));
        EXPECT_FLOAT_EQ(device->getVolume(), 1.0f);
    }

    // Tier 2: Main element VolumeScalar
    {
        FakeCoreAudio fake;
        fake.addOutputDevice(kDevId, "uid-t2", "Tier2", 2);
        fake.setProperty<Float32>(kDevId, kAudioDevicePropertyVolumeScalar,
            kAudioObjectPropertyScopeOutput, 0.6f);

        auto device = std::make_shared<MacOSAudioDevice>(kDevId, false, nullptr, nullptr, fake.api());
        EXPECT_FLOAT_EQ(device->getVolume(), 0.6f);

        EXPECT_TRUE(device->changeVolume(0.25f));
        EXPECT_FLOAT_EQ(device->getVolume(), 0.25f);

        fake.setPropertyError(kDevId, kAudioDevicePropertyVolumeScalar,
            kAudioObjectPropertyScopeOutput, FakeCoreAudio::ErrorOp::Set, kAudioHardwareUnspecifiedError);
        EXPECT_FALSE(device->changeVolume(0.9f));
        EXPECT_FLOAT_EQ(device->getVolume(), 0.25f);
    }

    // Tier 3: Per-channel VolumeScalar (average on read, set each settable channel on write)
    {
        FakeCoreAudio fake;
        fake.addOutputDevice(kDevId, "uid-t3", "Tier3", 2);
        fake.setProperty<Float32>(kDevId, kAudioDevicePropertyVolumeScalar, kAudioObjectPropertyScopeOutput, 0.2f, 1);
        fake.setProperty<Float32>(kDevId, kAudioDevicePropertyVolumeScalar, kAudioObjectPropertyScopeOutput, 0.6f, 2);

        auto device = std::make_shared<MacOSAudioDevice>(kDevId, false, nullptr, nullptr, fake.api());
        EXPECT_NEAR(device->getVolume(), 0.4f, 1e-5f);

        EXPECT_TRUE(device->changeVolume(0.8f));
        EXPECT_NEAR(device->getVolume(), 0.8f, 1e-5f);

        fake.setPropertyError(kDevId, kAudioDevicePropertyVolumeScalar, kAudioObjectPropertyScopeOutput,
            FakeCoreAudio::ErrorOp::Set, kAudioHardwareUnspecifiedError, 1);
        fake.setPropertyError(kDevId, kAudioDevicePropertyVolumeScalar, kAudioObjectPropertyScopeOutput,
            FakeCoreAudio::ErrorOp::Set, kAudioHardwareUnspecifiedError, 2);
        EXPECT_FALSE(device->changeVolume(0.1f));
        EXPECT_NEAR(device->getVolume(), 0.8f, 1e-5f);
    }

    // Fixed-gain / unsettable device: defaults to 1.0f, rejects writes
    {
        FakeCoreAudio fake;
        fake.addOutputDevice(kDevId, "uid-fixed", "HDMI", 2);

        auto device = std::make_shared<MacOSAudioDevice>(kDevId, false, nullptr, nullptr, fake.api());
        EXPECT_FLOAT_EQ(device->getVolume(), 1.0f);
        EXPECT_FALSE(device->changeVolume(0.5f));
        EXPECT_FLOAT_EQ(device->getVolume(), 1.0f);
    }
}

TEST(MacOSAudioDeviceTest, IgnoresNonFiniteVolume)
{
    FakeCoreAudio fake;
    fake.addOutputDevice(kDevId, "uid-1", "Speakers", 2);
    fake.setProperty<Float32>(kDevId, kAudioHardwareServiceDeviceProperty_VirtualMainVolume,
        kAudioObjectPropertyScopeOutput, 0.35f);
    auto device = std::make_shared<MacOSAudioDevice>(kDevId, false, nullptr, nullptr, fake.api());

    constexpr float kInfinity = std::numeric_limits<float>::infinity();
    for (const float volume : { std::numeric_limits<float>::quiet_NaN(), kInfinity, -kInfinity })
    {
        EXPECT_FALSE(device->changeVolume(volume)) << volume;
        EXPECT_FLOAT_EQ(device->getVolume(), 0.35f) << volume;
        const auto written = vmx::macos::getPropertyData<Float32>(fake.api(), kDevId,
            kAudioHardwareServiceDeviceProperty_VirtualMainVolume, kAudioObjectPropertyScopeOutput);
        ASSERT_TRUE(written.has_value());
        EXPECT_FLOAT_EQ(*written, 0.35f) << volume;
    }
}

TEST(MacOSAudioDeviceTest, MuteTwoTiersReadWriteUnsettableAndFailing)
{
    // Tier 1: Main element Mute
    {
        FakeCoreAudio fake;
        fake.addOutputDevice(kDevId, "uid-m1", "MainMute", 2);
        fake.setProperty<UInt32>(kDevId, kAudioDevicePropertyMute, kAudioObjectPropertyScopeOutput, 0u);

        auto device = std::make_shared<MacOSAudioDevice>(kDevId, false, nullptr, nullptr, fake.api());
        EXPECT_FALSE(device->isMuted());

        EXPECT_TRUE(device->changeMute(true));
        EXPECT_TRUE(device->isMuted());

        fake.setPropertyError(kDevId, kAudioDevicePropertyMute, kAudioObjectPropertyScopeOutput,
            FakeCoreAudio::ErrorOp::Set, kAudioHardwareUnspecifiedError);
        EXPECT_FALSE(device->changeMute(false));
        EXPECT_TRUE(device->isMuted());
    }

    // Tier 2: Per-channel Mute (muted only when all present channels are muted)
    {
        FakeCoreAudio fake;
        fake.addOutputDevice(kDevId, "uid-m2", "ChannelMute", 2);
        fake.setProperty<UInt32>(kDevId, kAudioDevicePropertyMute, kAudioObjectPropertyScopeOutput, 1u, 1);
        fake.setProperty<UInt32>(kDevId, kAudioDevicePropertyMute, kAudioObjectPropertyScopeOutput, 0u, 2);

        auto device = std::make_shared<MacOSAudioDevice>(kDevId, false, nullptr, nullptr, fake.api());
        EXPECT_FALSE(device->isMuted());

        EXPECT_TRUE(device->changeMute(true));
        EXPECT_TRUE(device->isMuted());

        fake.setPropertyError(kDevId, kAudioDevicePropertyMute, kAudioObjectPropertyScopeOutput,
            FakeCoreAudio::ErrorOp::Set, kAudioHardwareUnspecifiedError, 1);
        fake.setPropertyError(kDevId, kAudioDevicePropertyMute, kAudioObjectPropertyScopeOutput,
            FakeCoreAudio::ErrorOp::Set, kAudioHardwareUnspecifiedError, 2);
        EXPECT_FALSE(device->changeMute(false));
        EXPECT_TRUE(device->isMuted());
    }

    // Unsettable / absent mute control
    {
        FakeCoreAudio fake;
        fake.addOutputDevice(kDevId, "uid-m0", "NoMute", 2);
        fake.setProperty<UInt32>(kDevId, kAudioDevicePropertyMute, kAudioObjectPropertyScopeOutput, 0u,
            kAudioObjectPropertyElementMain, false);

        auto device = std::make_shared<MacOSAudioDevice>(kDevId, false, nullptr, nullptr, fake.api());
        EXPECT_FALSE(device->isMuted());
        EXPECT_FALSE(device->changeMute(true));
        EXPECT_FALSE(device->isMuted());
    }
}

TEST(MacOSAudioDeviceTest, ListenersUpdatePublicStateAndUnregisterOnDestruction)
{
    FakeCoreAudio fake;
    fake.addOutputDevice(kDevId, "uid-listen", "Initial", 2);
    fake.setProperty<Float32>(kDevId, kAudioHardwareServiceDeviceProperty_VirtualMainVolume,
        kAudioObjectPropertyScopeOutput, 0.5f);
    fake.setProperty<Float32>(kDevId, kAudioDevicePropertyVolumeScalar, kAudioObjectPropertyScopeOutput, 0.5f, 1);
    fake.setProperty<UInt32>(kDevId, kAudioDevicePropertyMute, kAudioObjectPropertyScopeOutput, 0u);
    // Inject a listener registration failure on one property to confirm the device tolerates it.
    fake.setPropertyError(kDevId, kAudioDevicePropertyVolumeScalar, kAudioObjectPropertyScopeOutput,
        FakeCoreAudio::ErrorOp::AddListener, kAudioHardwareUnspecifiedError, 1);

    {
        auto device = std::make_shared<MacOSAudioDevice>(kDevId, false, nullptr, nullptr, fake.api());
        auto obs = std::make_shared<NiceMock<MockDeviceObserver>>();
        device->addObserver(obs, false);

        EXPECT_CALL(*obs, onNameChange("Renamed")).Times(1);
        EXPECT_CALL(*obs, onNameChange("uid-listen")).Times(1);
        EXPECT_CALL(*obs, onStateChange(AudioDevice::State::Unplugged)).Times(1);
        EXPECT_CALL(*obs, onStateChange(AudioDevice::State::NotPresent)).Times(1);
        EXPECT_CALL(*obs, onVolumeChange(FloatNear(0.2f, 1e-5f))).Times(1);
        EXPECT_CALL(*obs, onMuteChange(true)).Times(1);

        fake.setStringProperty(kDevId, kAudioObjectPropertyName, kAudioObjectPropertyScopeGlobal, "Renamed");
        fake.fire(kDevId, kAudioObjectPropertyName, kAudioObjectPropertyScopeGlobal);

        fake.setProperty<UInt32>(kDevId, kAudioDevicePropertyJackIsConnected, kAudioObjectPropertyScopeOutput, 0u);
        fake.fire(kDevId, kAudioDevicePropertyJackIsConnected, kAudioObjectPropertyScopeOutput);

        fake.setProperty<UInt32>(kDevId, kAudioDevicePropertyDeviceIsAlive, kAudioObjectPropertyScopeGlobal, 0u);
        fake.fire(kDevId, kAudioDevicePropertyDeviceIsAlive, kAudioObjectPropertyScopeGlobal);

        fake.setProperty<Float32>(kDevId, kAudioHardwareServiceDeviceProperty_VirtualMainVolume,
            kAudioObjectPropertyScopeOutput, 0.2f);
        fake.fire(kDevId, kAudioHardwareServiceDeviceProperty_VirtualMainVolume, kAudioObjectPropertyScopeOutput);

        fake.setProperty<UInt32>(kDevId, kAudioDevicePropertyMute, kAudioObjectPropertyScopeOutput, 1u);
        fake.fire(kDevId, kAudioDevicePropertyMute, kAudioObjectPropertyScopeOutput);

        EXPECT_EQ(device->getName(), "Renamed");
        EXPECT_EQ(device->getState(), AudioDevice::State::NotPresent);
        EXPECT_FLOAT_EQ(device->getVolume(), 0.2f);
        EXPECT_TRUE(device->isMuted());

        // Missing name falls back to UID when listener fires again
        fake.removeProperty(kDevId, kAudioObjectPropertyName, kAudioObjectPropertyScopeGlobal);
        fake.fire(kDevId, kAudioObjectPropertyName, kAudioObjectPropertyScopeGlobal);
        flushDispatcher();
        EXPECT_EQ(device->getName(), "uid-listen");
    }

    EXPECT_EQ(fake.listenerCount(), 0u);
}

TEST(MacOSAudioDeviceTest, SyncSessionsAddsRefreshesAndRemovesSessions)
{
    FakeCoreAudio fake;
    fake.addOutputDevice(kDevId, "uid-sess", "Speakers", 2);
    fake.addProcess(100, 1001001, "com.example.Player", { kDevId }, 1);
    fake.addProcess(101, 1001002, "com.example.Browser", { kDevId }, 1);

    {
        auto cache = std::make_shared<MacOSSessionStateCache>();
        auto device = std::make_shared<MacOSAudioDevice>(kDevId, true, cache, nullptr, fake.api());
        auto obs = std::make_shared<NiceMock<MockDeviceObserver>>();
        device->addObserver(obs, false);

        EXPECT_CALL(*obs, onAudioSessionAdded("100", _)).Times(1);
        EXPECT_CALL(*obs, onAudioSessionAdded("101", _)).Times(1);
        EXPECT_CALL(*obs, onAudioSessionRemoved("101")).Times(1);
        EXPECT_CALL(*obs, onAudioSessionRemoved("100")).Times(1);

        device->syncSessions({ 100, 101 });
        EXPECT_EQ(device->getSessions().size(), 2u);
        EXPECT_EQ(fake.liveTapCount(), 2u);

        // Update proc 100 playback state without firing its listener; syncSessions refreshes retained sessions.
        fake.setProperty<UInt32>(100, kAudioProcessPropertyIsRunningOutput, kAudioObjectPropertyScopeGlobal, 0u);
        device->syncSessions({ 100 });
        flushDispatcher();

        {
            const auto sessions = device->getSessions();
            ASSERT_EQ(sessions.size(), 1u);
            auto retained = sessions.at("100").lock();
            ASSERT_NE(retained, nullptr);
            EXPECT_EQ(retained->getState(), vmx::AudioSession::State::Inactive);
        }
        EXPECT_EQ(fake.liveTapCount(), 1u);

        device->syncSessions({});
        flushDispatcher();
        EXPECT_TRUE(device->getSessions().empty());
        EXPECT_EQ(fake.liveTapCount(), 0u);
    }

    EXPECT_EQ(fake.listenerCount(), 0u);
    EXPECT_EQ(fake.liveTapCount(), 0u);
    EXPECT_EQ(fake.liveAggregateCount(), 0u);
    EXPECT_EQ(fake.liveIOProcCount(), 0u);
}

TEST(MacOSAudioDeviceTest, SyncPeakOnlyTapsAddsRemovesAndHandlesCreationFailure)
{
    FakeCoreAudio fake;
    fake.addOutputDevice(kDevId, "uid-peak", "Speakers", 2);

    {
        auto device = std::make_shared<MacOSAudioDevice>(kDevId, true, nullptr, nullptr, fake.api());

        device->syncPeakOnlyTaps({ 200, 201 });
        EXPECT_TRUE(device->getSessions().empty());
        EXPECT_EQ(fake.liveTapCount(), 2u);
        EXPECT_EQ(fake.liveAggregateCount(), 2u);
        EXPECT_EQ(fake.liveIOProcCount(), 2u);

        // Retain 200, drop 201
        device->syncPeakOnlyTaps({ 200 });
        EXPECT_EQ(fake.liveTapCount(), 1u);

        // Creation failure for 202 leaves existing tap intact
        fake.setCreateTapError(kAudioHardwareUnspecifiedError);
        device->syncPeakOnlyTaps({ 200, 202 });
        EXPECT_EQ(fake.liveTapCount(), 1u);

        device->syncPeakOnlyTaps({});
        EXPECT_EQ(fake.liveTapCount(), 0u);
    }

    EXPECT_EQ(fake.listenerCount(), 0u);
    EXPECT_EQ(fake.liveTapCount(), 0u);
    EXPECT_EQ(fake.liveAggregateCount(), 0u);
    EXPECT_EQ(fake.liveIOProcCount(), 0u);
}

TEST(MacOSAudioDeviceTest, PeakSampleCombinesSessionAndPeakOnlyTapWithVolumeAndMute)
{
    FakeCoreAudio fake;
    fake.addOutputDevice(kDevId, "uid-meter", "Speakers", 2);
    fake.setProperty<Float32>(kDevId, kAudioHardwareServiceDeviceProperty_VirtualMainVolume,
        kAudioObjectPropertyScopeOutput, 0.5f);
    fake.setProperty<UInt32>(kDevId, kAudioDevicePropertyMute, kAudioObjectPropertyScopeOutput, 0u);
    fake.addProcess(100, 1001001, "com.example.App", { kDevId }, 1);

    {
        auto device = std::make_shared<MacOSAudioDevice>(kDevId, true, nullptr, nullptr, fake.api());
        device->syncSessions({ 100 });
        const auto afterSession = fake.liveAggregateIds();
        ASSERT_EQ(afterSession.size(), 1u);
        const AudioDeviceID sessionAgg = afterSession[0];

        device->syncPeakOnlyTaps({ 200 });
        const auto afterBoth = fake.liveAggregateIds();
        ASSERT_EQ(afterBoth.size(), 2u);
        const AudioDeviceID peakOnlyAgg = afterBoth[1];

        // Prime session tap authorization if this process hasn't seen audio yet, then clear peak.
        if (!vmx::MacOSProcessTap::isProcessAuthorized())
        {
            ASSERT_TRUE(fake.runIOProc(sessionAgg, { 0.1f, 0.1f }));
            device->peakSample();
        }

        // Session peak (0.8) > peak-only tap peak (0.4), scaled by device volume (0.5) => 0.4
        ASSERT_TRUE(fake.runIOProc(sessionAgg, std::vector<float>(512, 0.8f)));
        ASSERT_TRUE(fake.runIOProc(peakOnlyAgg, std::vector<float>(512, 0.4f)));
        device->peakSample();
        EXPECT_NEAR(device->getPeak(), 0.4f, 1e-4f);

        // Peak-only tap peak (0.9) > session peak (0.2), scaled by device volume (0.5) => 0.45
        ASSERT_TRUE(fake.runIOProc(sessionAgg, std::vector<float>(512, 0.2f)));
        ASSERT_TRUE(fake.runIOProc(peakOnlyAgg, std::vector<float>(512, 0.9f)));
        device->peakSample();
        EXPECT_NEAR(device->getPeak(), 0.45f, 1e-4f);

        // Muted device reports 0.0 peak even when children report non-zero audio
        EXPECT_TRUE(device->changeMute(true));
        ASSERT_TRUE(fake.runIOProc(sessionAgg, std::vector<float>(512, 0.8f)));
        ASSERT_TRUE(fake.runIOProc(peakOnlyAgg, std::vector<float>(512, 0.8f)));
        device->peakSample();
        EXPECT_FLOAT_EQ(device->getPeak(), 0.0f);
    }

    EXPECT_EQ(fake.listenerCount(), 0u);
    EXPECT_EQ(fake.liveTapCount(), 0u);
    EXPECT_EQ(fake.liveAggregateCount(), 0u);
    EXPECT_EQ(fake.liveIOProcCount(), 0u);
}

TEST(MacOSAudioDeviceTest, AMissingNameIsLoggedOncePerLoss)
{
    FakeCoreAudio fake;
    fake.addOutputDevice(kDevId, "uid-1", "Speakers", 2);
    auto device = std::make_shared<MacOSAudioDevice>(kDevId, false, nullptr, nullptr, fake.api());

    const LogCounter log("falling back to device UID");
    const auto fireName = [&fake] { fake.fire(kDevId, kAudioObjectPropertyName); };
    fake.removeProperty(kDevId, kAudioObjectPropertyName, kAudioObjectPropertyScopeGlobal);
    fireName();
    fireName();
    EXPECT_EQ(device->getName(), "uid-1");
    EXPECT_EQ(log.count(), 1);

    fake.setStringProperty(kDevId, kAudioObjectPropertyName, kAudioObjectPropertyScopeGlobal, "Speakers");
    fireName();
    EXPECT_EQ(device->getName(), "Speakers");
    fake.removeProperty(kDevId, kAudioObjectPropertyName, kAudioObjectPropertyScopeGlobal);
    fireName();
    EXPECT_EQ(log.count(), 2);
}

} // namespace
