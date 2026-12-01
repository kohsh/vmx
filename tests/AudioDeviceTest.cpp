#include "TestHelpers.h"

#include <memory>

using ::testing::_;
using ::testing::FloatNear;
using ::testing::InSequence;
using ::testing::NiceMock;
using vmx::AudioDevice;
using vmx::test::FakeAudioDevice;
using vmx::test::FakeAudioSession;
using vmx::test::MockDeviceObserver;
using vmx::test::flushDispatcher;

TEST(AudioDeviceTest, SynchronousGettersAndSessionMap)
{
    auto device = std::make_shared<FakeAudioDevice>();
    auto session = std::make_shared<FakeAudioSession>();

    device->setName("Speakers");
    device->setIconPath("/icons/speakers.icns");
    device->setState(AudioDevice::State::Active);
    device->setDefault(true);
    device->changeVolume(0.8f);
    device->changeMute(true);
    device->setPeak(0.3f);
    device->attachSession("sess-1", session);

    EXPECT_EQ(device->getName(), "Speakers");
    EXPECT_EQ(device->getIconPath(), "/icons/speakers.icns");
    EXPECT_EQ(device->getState(), AudioDevice::State::Active);
    EXPECT_TRUE(device->isDefault());
    EXPECT_FLOAT_EQ(device->getVolume(), 0.8f);
    EXPECT_TRUE(device->isMuted());
    EXPECT_FLOAT_EQ(device->getPeak(), 0.3f);
    ASSERT_EQ(device->getSessions().size(), 1u);
    EXPECT_EQ(device->getSessions().at("sess-1").lock(), session);
}

TEST(AudioDeviceTest, ObserverReceivesInitialSnapshotAndSessionLifecycle)
{
    auto device = std::make_shared<FakeAudioDevice>();
    auto session = std::make_shared<FakeAudioSession>();

    device->setName("Headphones");
    device->setDefault(true);
    device->attachSession("sess-1", session);

    auto obs = std::make_shared<NiceMock<MockDeviceObserver>>();
    {
        InSequence seq;
        EXPECT_CALL(*obs, onNameChange("Headphones"));
        EXPECT_CALL(*obs, onDefaultChange(true));
        EXPECT_CALL(*obs, onAudioSessionAdded("sess-1", _));
        EXPECT_CALL(*obs, onAudioSessionRemoved("sess-1"));
    }

    device->addObserver(obs, true);
    device->detachSession("sess-1");
    flushDispatcher();

    EXPECT_TRUE(device->getSessions().empty());
}

TEST(AudioDeviceTest, FloatEpsilonSuppressesDeviceVolumeAndPeakJitter)
{
    auto device = std::make_shared<FakeAudioDevice>();
    device->changeVolume(0.5f);
    device->setPeak(0.1f);

    auto obs = std::make_shared<NiceMock<MockDeviceObserver>>();
    EXPECT_CALL(*obs, onVolumeChange(FloatNear(0.6f, 1e-6f))).Times(1);
    EXPECT_CALL(*obs, onPeakSample(FloatNear(0.0f, 1e-6f))).Times(1);

    device->addObserver(obs, false);
    device->changeVolume(0.50005f); // suppressed
    device->changeVolume(0.6f);     // delivered
    device->setPeak(0.10005f);      // suppressed
    device->setPeak(0.0f);          // delivered
    flushDispatcher();
}
