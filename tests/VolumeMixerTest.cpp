#include "TestHelpers.h"

#include <future>
#include <memory>
#include <stdexcept>

using ::testing::_;
using ::testing::InSequence;
using ::testing::NiceMock;
using ::testing::StrictMock;
using ::testing::Throw;
using vmx::test::FakeAudioDevice;
using vmx::test::FakeAudioSession;
using vmx::test::FakeVolumeMixer;
using vmx::test::MockDeviceObserver;
using vmx::test::MockMixerObserver;
using vmx::test::MockSessionObserver;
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

// A notification on its way holds no observer: one that is released meanwhile goes at once.
TEST(VolumeMixerTest, AnObserverReleasedBeforeItsNotificationsIsNotKeptAlive)
{
    auto mixer = std::make_shared<FakeVolumeMixer>();
    auto device = std::make_shared<FakeAudioDevice>();
    auto session = std::make_shared<FakeAudioSession>();
    mixer->attachDevice("dev", device);

    std::promise<void> go;
    vmx::NotificationDispatcher::acquire()->enqueue([ready = go.get_future().share()] { ready.wait(); });
    auto mixerObs = std::make_shared<StrictMock<MockMixerObserver>>();
    auto deviceObs = std::make_shared<StrictMock<MockDeviceObserver>>();
    auto sessionObs = std::make_shared<StrictMock<MockSessionObserver>>();
    mixer->addObserver(mixerObs, true);
    device->addObserver(deviceObs, true);
    session->addObserver(sessionObs, true);
    device->changeVolume(0.3F);

    const std::weak_ptr<MockMixerObserver> weakMixerObs = mixerObs;
    const std::weak_ptr<MockDeviceObserver> weakDeviceObs = deviceObs;
    const std::weak_ptr<MockSessionObserver> weakSessionObs = sessionObs;
    mixerObs.reset();
    deviceObs.reset();
    sessionObs.reset();
    EXPECT_TRUE(weakMixerObs.expired());
    EXPECT_TRUE(weakDeviceObs.expired());
    EXPECT_TRUE(weakSessionObs.expired());
    go.set_value();
    flushDispatcher();

    // The next change goes to those that are left.
    auto later = std::make_shared<NiceMock<MockDeviceObserver>>();
    EXPECT_CALL(*later, onVolumeChange(::testing::FloatNear(0.4F, 1e-6F)));
    device->addObserver(later, false);
    device->changeVolume(0.4F);
    flushDispatcher();
}
