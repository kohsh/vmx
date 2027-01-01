#include "TestHelpers.h"

#include <memory>
#include <stdexcept>

using ::testing::_;
using ::testing::InSequence;
using ::testing::NiceMock;
using ::testing::Throw;
using vmx::test::FakeAudioDevice;
using vmx::test::FakeVolumeMixer;
using vmx::test::MockMixerObserver;
using vmx::test::flushDispatcher;

TEST(VolumeMixerTest, ObserverReceivesInitialDevicesAndAddRemoveEvents)
{
    auto mixer = std::make_shared<FakeVolumeMixer>();
    auto dev1 = std::make_shared<FakeAudioDevice>();
    auto dev2 = std::make_shared<FakeAudioDevice>();

    mixer->attachDevice("dev-1", dev1);
    ASSERT_EQ(mixer->getDevices().size(), 1u);

    auto obs = std::make_shared<NiceMock<MockMixerObserver>>();
    {
        InSequence seq;
        EXPECT_CALL(*obs, onAudioDeviceAdded("dev-1", _));
        EXPECT_CALL(*obs, onAudioDeviceAdded("dev-2", _));
        EXPECT_CALL(*obs, onAudioDeviceRemoved("dev-1"));
    }

    mixer->addObserver(obs, true);
    mixer->attachDevice("dev-2", dev2);
    mixer->detachDevice("dev-1");
    flushDispatcher();

    EXPECT_EQ(mixer->getDevices().size(), 1u);
    EXPECT_TRUE(mixer->getDevices().contains("dev-2"));
}

TEST(VolumeMixerTest, RemoveObserverStopsDeviceNotifications)
{
    auto mixer = std::make_shared<FakeVolumeMixer>();
    auto dev1 = std::make_shared<FakeAudioDevice>();
    auto obs = std::make_shared<NiceMock<MockMixerObserver>>();

    EXPECT_CALL(*obs, onAudioDeviceAdded(_, _)).Times(0);

    mixer->addObserver(obs, false);
    mixer->removeObserver(obs);
    mixer->attachDevice("dev-1", dev1);
    flushDispatcher();
}

TEST(VolumeMixerTest, ThrowingOnInitialDeviceSnapshotStillDeliversRemainingDevices)
{
    auto mixer = std::make_shared<FakeVolumeMixer>();
    auto dev1 = std::make_shared<FakeAudioDevice>();
    auto dev2 = std::make_shared<FakeAudioDevice>();
    mixer->attachDevice("dev-1", dev1);
    mixer->attachDevice("dev-2", dev2);

    auto obs = std::make_shared<NiceMock<MockMixerObserver>>();
    {
        InSequence seq;
        EXPECT_CALL(*obs, onAudioDeviceAdded("dev-1", _)).WillOnce(Throw(std::runtime_error("boom")));
        EXPECT_CALL(*obs, onAudioDeviceAdded("dev-2", _)).Times(1);
    }

    mixer->addObserver(obs, true);
    flushDispatcher();
}

TEST(VolumeMixerTest, RemovingAnUnknownDeviceLeavesTheOthers)
{
    auto mixer = std::make_shared<FakeVolumeMixer>();
    mixer->attachDevice("dev-1", std::make_shared<FakeAudioDevice>());
    mixer->detachDevice("dev-2");
    EXPECT_TRUE(mixer->getDevices().contains("dev-1"));
}
