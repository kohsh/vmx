#include "TestHelpers.h"

#include <limits>
#include <memory>
#include <stdexcept>

using ::testing::_;
using ::testing::FloatNear;
using ::testing::InSequence;
using ::testing::NiceMock;
using ::testing::Throw;
using vmx::AudioSession;
using vmx::test::FakeAudioSession;
using vmx::test::MockSessionObserver;
using vmx::test::flushDispatcher;

TEST(AudioSessionTest, SynchronousGettersReflectState)
{
    auto session = std::make_shared<FakeAudioSession>();
    session->setName("Music");
    session->setIconPath("/Applications/Music.app");
    session->setState(AudioSession::State::Active);
    session->changeVolume(0.5f);
    session->changeMute(true);
    session->setPeak(0.25f);
    session->setProcessId(4242);
    session->setSystemSounds(false);
    session->setControlCapability(AudioSession::ControlCapability::PendingAuthorization);

    EXPECT_EQ(session->getName(), "Music");
    EXPECT_EQ(session->getIconPath(), "/Applications/Music.app");
    EXPECT_EQ(session->getState(), AudioSession::State::Active);
    EXPECT_FLOAT_EQ(session->getVolume(), 0.5f);
    EXPECT_TRUE(session->isMuted());
    EXPECT_FLOAT_EQ(session->getPeak(), 0.25f);
    EXPECT_EQ(session->getProcessId(), 4242u);
    EXPECT_FALSE(session->isSystemSounds());
    EXPECT_EQ(session->getControlCapability(), AudioSession::ControlCapability::PendingAuthorization);
    EXPECT_FALSE(session->canControlVolume());
}

TEST(AudioSessionTest, AddObserverWithNotifyNowDeliversSnapshotBeforeSubsequentUpdates)
{
    auto session = std::make_shared<FakeAudioSession>();
    session->setName("Browser");
    session->changeVolume(0.4f);

    auto obs = std::make_shared<NiceMock<MockSessionObserver>>();
    {
        InSequence seq;
        EXPECT_CALL(*obs, onNameChange("Browser"));
        EXPECT_CALL(*obs, onVolumeChange(FloatNear(0.4f, 1e-6f)));
        EXPECT_CALL(*obs, onVolumeChange(FloatNear(0.8f, 1e-6f)));
    }

    session->addObserver(obs, true);
    session->changeVolume(0.8f);
    flushDispatcher();
}

TEST(AudioSessionTest, DeduplicatesDuplicateObserverRegistrations)
{
    auto session = std::make_shared<FakeAudioSession>();
    auto obs = std::make_shared<NiceMock<MockSessionObserver>>();

    EXPECT_CALL(*obs, onNameChange("App")).Times(1);

    session->addObserver(obs, false);
    session->addObserver(obs, false);
    session->setName("App");
    flushDispatcher();
}

TEST(AudioSessionTest, RemoveObserverStopsNotifications)
{
    auto session = std::make_shared<FakeAudioSession>();
    auto obs = std::make_shared<NiceMock<MockSessionObserver>>();

    EXPECT_CALL(*obs, onVolumeChange(FloatNear(0.5f, 1e-6f))).Times(1);

    session->addObserver(obs, false);
    session->changeVolume(0.5f);
    flushDispatcher();

    session->removeObserver(obs);
    session->changeVolume(0.9f);
    flushDispatcher();
}

TEST(AudioSessionTest, ThrowingObserverDoesNotBlockOtherObservers)
{
    auto session = std::make_shared<FakeAudioSession>();
    auto throwingObs = std::make_shared<NiceMock<MockSessionObserver>>();
    auto healthyObs = std::make_shared<NiceMock<MockSessionObserver>>();

    EXPECT_CALL(*throwingObs, onVolumeChange(_)).WillOnce(Throw(std::runtime_error("observer failure")));
    EXPECT_CALL(*healthyObs, onVolumeChange(FloatNear(0.6f, 1e-6f))).Times(1);

    session->addObserver(throwingObs, false);
    session->addObserver(healthyObs, false);
    session->changeVolume(0.6f);
    flushDispatcher();
}

TEST(AudioSessionTest, FloatEpsilonSuppressesJitterButPreservesBoundaries)
{
    auto session = std::make_shared<FakeAudioSession>();
    session->changeVolume(0.5f);

    auto obs = std::make_shared<NiceMock<MockSessionObserver>>();
    {
        InSequence seq;
        EXPECT_CALL(*obs, onVolumeChange(FloatNear(0.99995f, 1e-6f)));
        EXPECT_CALL(*obs, onVolumeChange(FloatNear(1.0f, 1e-6f)));
    }

    session->addObserver(obs, false);
    session->changeVolume(0.50002f); // within 1e-4 epsilon -> suppressed
    session->changeVolume(0.99995f); // outside epsilon -> delivered
    session->changeVolume(1.0f);     // exact 1.0 boundary -> delivered even though delta < 1e-4
    flushDispatcher();
}

TEST(AudioSessionTest, ControlCapabilityTransitions)
{
    auto session = std::make_shared<FakeAudioSession>();
    session->setControlCapability(AudioSession::ControlCapability::PendingAuthorization);

    auto obs = std::make_shared<NiceMock<MockSessionObserver>>();
    {
        InSequence seq;
        EXPECT_CALL(*obs, onControlCapabilityChange(AudioSession::ControlCapability::PendingAuthorization));
        EXPECT_CALL(*obs, onControlCapabilityChange(AudioSession::ControlCapability::Full));
    }

    session->addObserver(obs, true);
    session->setControlCapability(AudioSession::ControlCapability::Full);
    flushDispatcher();

    EXPECT_TRUE(session->canControlVolume());
}

TEST(AudioSessionTest, IgnoresNonFiniteLevelsClampsVolumesAndKeepsPeaksAboveOne)
{
    auto mixer = std::make_shared<vmx::test::FakeVolumeMixer>();
    auto device = std::make_shared<vmx::test::FakeAudioDevice>();
    auto session = std::make_shared<FakeAudioSession>();
    device->attachSession("sess", session);
    mixer->attachDevice("dev", device);

    auto sessObs = std::make_shared<NiceMock<MockSessionObserver>>();
    auto mixObs = std::make_shared<NiceMock<vmx::test::MockMixerObserver>>();
    session->changeVolume(0.5f);
    session->setPeak(0.3f);
    session->addObserver(sessObs, false);
    mixer->addObserver(mixObs, false, vmx::PeakRate::Hz40);

    {
        InSequence seq;
        EXPECT_CALL(*sessObs, onVolumeChange(FloatNear(1.0f, 1e-6f)));
        EXPECT_CALL(*sessObs, onVolumeChange(FloatNear(0.0f, 1e-6f)));
    }
    {
        InSequence seq;
        EXPECT_CALL(*mixObs, onPeakSample("dev", "sess", FloatNear(1.75f, 1e-6f)));
        EXPECT_CALL(*mixObs, onPeakSample("dev", "sess", FloatNear(0.0f, 1e-6f)));
    }

    const float qnan = std::numeric_limits<float>::quiet_NaN();
    const float inf = std::numeric_limits<float>::infinity();

    session->changeVolume(qnan);
    EXPECT_FLOAT_EQ(session->getVolume(), 0.5f);
    session->changeVolume(inf);
    EXPECT_FLOAT_EQ(session->getVolume(), 0.5f);
    session->changeVolume(-inf);
    EXPECT_FLOAT_EQ(session->getVolume(), 0.5f);

    session->changeVolume(3.0f);
    EXPECT_FLOAT_EQ(session->getVolume(), 1.0f);
    session->changeVolume(-1.0f);
    EXPECT_FLOAT_EQ(session->getVolume(), 0.0f);

    session->setPeak(qnan);
    EXPECT_FLOAT_EQ(session->getPeak(), 0.3f);
    session->setPeak(inf);
    EXPECT_FLOAT_EQ(session->getPeak(), 0.3f);
    session->setPeak(-inf);
    EXPECT_FLOAT_EQ(session->getPeak(), 0.3f);

    session->setPeak(1.75f);
    EXPECT_FLOAT_EQ(session->getPeak(), 1.75f);
    session->setPeak(-0.2f);
    EXPECT_FLOAT_EQ(session->getPeak(), 0.0f);

    flushDispatcher();
}

TEST(AudioSessionTest, AnObserverThatThrowsSomethingElseDoesNotBlockOtherObservers)
{
    auto session = std::make_shared<FakeAudioSession>();
    auto throwingObs = std::make_shared<NiceMock<MockSessionObserver>>();
    auto healthyObs = std::make_shared<NiceMock<MockSessionObserver>>();
    EXPECT_CALL(*throwingObs, onVolumeChange(_)).WillOnce(Throw(42));
    EXPECT_CALL(*healthyObs, onVolumeChange(FloatNear(0.6f, 1e-6f))).Times(1);
    session->addObserver(throwingObs, false);
    session->addObserver(healthyObs, false);
    session->changeVolume(0.6f);
    flushDispatcher();
}
