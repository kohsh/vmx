/**
 * @file PeakRateTest.cpp
 * @brief Peak rates on the mixer observer: arbitration, expiry and per-observer delivery.
 */

#include "TestHelpers.h"

#include <vmx/PeakRate.h>

#include <chrono>
#include <memory>
#include <stdexcept>
#include <string>

using namespace std::chrono_literals;
using ::testing::_;
using ::testing::FloatNear;
using ::testing::InSequence;
using ::testing::NiceMock;
using ::testing::StrictMock;
using vmx::PeakRate;
using vmx::nearestPeakRate;
using vmx::peakPeriod;
using vmx::test::FakeAudioDevice;
using vmx::test::FakeAudioSession;
using vmx::test::FakeVolumeMixer;
using vmx::test::MockMixerObserver;
using vmx::test::flushDispatcher;

namespace
{

/** @brief A mixer with one device ("dev") holding one session ("app"). */
struct Rig
{
    std::shared_ptr<FakeVolumeMixer> mixer = std::make_shared<FakeVolumeMixer>();
    std::shared_ptr<FakeAudioDevice> device = std::make_shared<FakeAudioDevice>();
    std::shared_ptr<FakeAudioSession> session = std::make_shared<FakeAudioSession>();

    Rig()
    {
        device->attachSession("app", session);
        mixer->attachDevice("dev", device);
    }
};

} // namespace

TEST(PeakRateTest, LadderPeriodsAndNearestRate)
{
    EXPECT_EQ(peakPeriod(PeakRate::Off), 0ms);
    EXPECT_EQ(peakPeriod(PeakRate::Hz40), 25ms);
    EXPECT_EQ(peakPeriod(PeakRate::Hz20), 50ms);
    EXPECT_EQ(peakPeriod(PeakRate::Hz10), 100ms);
    EXPECT_EQ(peakPeriod(PeakRate::Hz5), 200ms);
    EXPECT_EQ(peakPeriod(PeakRate::Hz2_5), 400ms);

    EXPECT_EQ(nearestPeakRate(0ms), PeakRate::Off);
    EXPECT_EQ(nearestPeakRate(-5ms), PeakRate::Off);
    EXPECT_EQ(nearestPeakRate(1ms), PeakRate::Hz40);
    EXPECT_EQ(nearestPeakRate(20ms), PeakRate::Hz40);
    EXPECT_EQ(nearestPeakRate(50ms), PeakRate::Hz20);
    EXPECT_EQ(nearestPeakRate(75ms), PeakRate::Hz20); // halfway: the faster one
    EXPECT_EQ(nearestPeakRate(125ms), PeakRate::Hz10);
    EXPECT_EQ(nearestPeakRate(250ms), PeakRate::Hz5);
    EXPECT_EQ(nearestPeakRate(500ms), PeakRate::Hz2_5);
    EXPECT_EQ(nearestPeakRate(10s), PeakRate::Hz2_5);
}

TEST(PeakRateTest, MixerSamplesAtTheFastestLiveRequest)
{
    Rig rig;
    EXPECT_EQ(rig.mixer->m_period.load(), 0ms);
    EXPECT_EQ(rig.mixer->activePeakRate(), PeakRate::Off);

    auto slow = std::make_shared<NiceMock<MockMixerObserver>>();
    auto fast = std::make_shared<NiceMock<MockMixerObserver>>();
    auto none = std::make_shared<NiceMock<MockMixerObserver>>();
    rig.mixer->addObserver(none, false);
    EXPECT_EQ(rig.mixer->m_period.load(), 0ms) << "an observer without a rate starts no sampling";

    rig.mixer->addObserver(slow, false, PeakRate::Hz10);
    EXPECT_EQ(rig.mixer->m_period.load(), 100ms);
    rig.mixer->addObserver(fast, false, PeakRate::Hz40);
    EXPECT_EQ(rig.mixer->m_period.load(), 25ms);
    EXPECT_EQ(rig.mixer->activePeakRate(), PeakRate::Hz40);

    rig.mixer->setPeakRate(fast, PeakRate::Hz20);
    EXPECT_EQ(rig.mixer->m_period.load(), 50ms);
    rig.mixer->removeObserver(fast);
    EXPECT_EQ(rig.mixer->m_period.load(), 100ms);
    rig.mixer->setPeakRate(slow, PeakRate::Off);
    EXPECT_EQ(rig.mixer->m_period.load(), 0ms) << "no observer wants peaks: sampling stops";
    EXPECT_EQ(rig.mixer->activePeakRate(), PeakRate::Off);
}

TEST(PeakRateTest, ReRegisteringReplacesTheRate)
{
    Rig rig;
    auto obs = std::make_shared<NiceMock<MockMixerObserver>>();
    rig.mixer->addObserver(obs, false, PeakRate::Hz40);
    rig.mixer->addObserver(obs, false, PeakRate::Hz5);
    EXPECT_EQ(rig.mixer->m_period.load(), 200ms);
}

TEST(PeakRateTest, RateForAnUnregisteredObserverIsIgnored)
{
    Rig rig;
    auto stranger = std::make_shared<NiceMock<MockMixerObserver>>();
    rig.mixer->setPeakRate(stranger, PeakRate::Hz40);
    EXPECT_EQ(rig.mixer->m_period.load(), 0ms);
}

TEST(PeakRateTest, ExpiredObserverLeavesArbitrationOnTheNextSample)
{
    Rig rig;
    auto slow = std::make_shared<NiceMock<MockMixerObserver>>();
    rig.mixer->addObserver(slow, false, PeakRate::Hz10);
    {
        auto fast = std::make_shared<NiceMock<MockMixerObserver>>();
        rig.mixer->addObserver(fast, false, PeakRate::Hz40);
        EXPECT_EQ(rig.mixer->m_period.load(), 25ms);
    } // fast dies without unregistering

    rig.device->setPeak(0.5f);
    EXPECT_EQ(rig.mixer->m_period.load(), 100ms);
    flushDispatcher();
}

TEST(PeakRateTest, EachObserverGetsTheLoudestSampleOfItsOwnPeriod)
{
    Rig rig;
    auto fast = std::make_shared<StrictMock<MockMixerObserver>>();
    auto slow = std::make_shared<StrictMock<MockMixerObserver>>();
    rig.mixer->addObserver(fast, false, PeakRate::Hz40); // every sample
    rig.mixer->addObserver(slow, false, PeakRate::Hz10); // every 4th, the loudest of 4

    {
        InSequence seq;
        EXPECT_CALL(*fast, onPeakSample("dev", "", FloatNear(0.1f, 1e-6f)));
        EXPECT_CALL(*fast, onPeakSample("dev", "", FloatNear(0.7f, 1e-6f)));
        EXPECT_CALL(*fast, onPeakSample("dev", "", FloatNear(0.2f, 1e-6f)));
        EXPECT_CALL(*fast, onPeakSample("dev", "", FloatNear(0.3f, 1e-6f)));
        EXPECT_CALL(*fast, onPeakSample("dev", "", FloatNear(0.4f, 1e-6f)));
    }
    EXPECT_CALL(*slow, onPeakSample("dev", "", FloatNear(0.7f, 1e-6f))).Times(1);

    for (float level : {0.1f, 0.7f, 0.2f, 0.3f, 0.4f})
    {
        rig.device->setPeak(level);
    }
    flushDispatcher();
}

TEST(PeakRateTest, SessionPeaksCarryTheSessionId)
{
    Rig rig;
    auto obs = std::make_shared<StrictMock<MockMixerObserver>>();
    rig.mixer->addObserver(obs, false, PeakRate::Hz20);
    EXPECT_CALL(*obs, onPeakSample("dev", "app", FloatNear(0.6f, 1e-6f))).Times(1);
    rig.session->setPeak(0.6f);
    flushDispatcher();
}

TEST(PeakRateTest, UnchangedLevelIsNotDeliveredAgain)
{
    Rig rig;
    auto obs = std::make_shared<StrictMock<MockMixerObserver>>();
    rig.mixer->addObserver(obs, false, PeakRate::Hz40);
    {
        InSequence seq;
        EXPECT_CALL(*obs, onPeakSample("dev", "", FloatNear(0.5f, 1e-6f)));
        EXPECT_CALL(*obs, onPeakSample("dev", "", FloatNear(0.0f, 1e-6f)));
    }
    rig.device->setPeak(0.5f);
    rig.device->setPeak(0.50005f); // within the float tolerance: skipped
    rig.device->setPeak(0.0f);     // silence always shows
    rig.device->setPeak(0.0f);     // unchanged: skipped
    flushDispatcher();
}

TEST(PeakRateTest, ObserverWithoutARateGetsNoPeaks)
{
    Rig rig;
    auto quiet = std::make_shared<StrictMock<MockMixerObserver>>();
    auto loud = std::make_shared<NiceMock<MockMixerObserver>>();
    rig.mixer->addObserver(quiet, false);
    rig.mixer->addObserver(loud, false, PeakRate::Hz40);
    rig.device->setPeak(0.9f);
    rig.session->setPeak(0.8f);
    flushDispatcher();
}

TEST(PeakRateTest, RemovedSessionsAndDevicesStopSendingPeaks)
{
    Rig rig;
    auto obs = std::make_shared<StrictMock<MockMixerObserver>>();
    rig.mixer->addObserver(obs, false, PeakRate::Hz40);
    EXPECT_CALL(*obs, onAudioDeviceRemoved("dev")).Times(1);

    rig.device->detachSession("app");
    rig.session->setPeak(0.4f); // no longer the device's
    rig.mixer->detachDevice("dev");
    rig.device->setPeak(0.4f);  // no longer the mixer's
    flushDispatcher();
}

TEST(PeakRateTest, PeaksAfterTheMixerIsGoneGoNowhere)
{
    auto device = std::make_shared<FakeAudioDevice>();
    {
        auto mixer = std::make_shared<FakeVolumeMixer>();
        auto obs = std::make_shared<NiceMock<MockMixerObserver>>();
        mixer->addObserver(obs, false, PeakRate::Hz40);
        mixer->attachDevice("dev", device);
    }
    device->setPeak(0.3f); // must not reach the destroyed mixer
    EXPECT_FLOAT_EQ(device->getPeak(), 0.3f);
    flushDispatcher();
}

TEST(PeakRateTest, NoObserverMeansNoRate)
{
    Rig rig;
    rig.mixer->setPeakRate(nullptr, PeakRate::Hz40);
    rig.mixer->addObserver(nullptr, true, PeakRate::Hz40);
    EXPECT_EQ(rig.mixer->activePeakRate(), PeakRate::Off);
}

TEST(PeakRateTest, AReplacedDeviceOrSessionStopsSendingPeaks)
{
    Rig rig;
    auto obs = std::make_shared<StrictMock<MockMixerObserver>>();
    // All set before the first peak: the dispatcher's thread uses them from then on.
    EXPECT_CALL(*obs, onAudioDeviceAdded("dev", _));
    EXPECT_CALL(*obs, onPeakSample("dev", "app", FloatNear(0.4f, 1e-6f)));
    EXPECT_CALL(*obs, onPeakSample("dev", "", FloatNear(0.8f, 1e-6f)));
    rig.mixer->addObserver(obs, false, PeakRate::Hz40);

    auto newSession = std::make_shared<FakeAudioSession>();
    rig.device->attachSession("app", newSession);
    auto newDevice = std::make_shared<FakeAudioDevice>();
    rig.session->setPeak(0.2f); // Replaced: goes nowhere.
    newSession->setPeak(0.4f);

    rig.mixer->attachDevice("dev", newDevice);
    rig.device->setPeak(0.6f); // Replaced: goes nowhere.
    newDevice->setPeak(0.8f);
    flushDispatcher();
}

TEST(PeakRateTest, AskingForTheSameRateAgainKeepsThePeriodUnderWay)
{
    Rig rig;
    auto fast = std::make_shared<NiceMock<MockMixerObserver>>();
    auto slow = std::make_shared<StrictMock<MockMixerObserver>>();
    rig.mixer->addObserver(fast, false, PeakRate::Hz40);
    rig.mixer->addObserver(slow, false, PeakRate::Hz20);

    EXPECT_CALL(*slow, onPeakSample("dev", "", FloatNear(0.9F, 1e-6F)));
    rig.device->setPeak(0.9F); // The first of the two samples in its period.
    rig.mixer->setPeakRate(slow, PeakRate::Hz20);
    rig.device->setPeak(0.1F);
    flushDispatcher();
}

TEST(PeakRateTest, ABackendThatFailsToChangeItsRateDoesNotStopTheCaller)
{
    struct FailingMixer : FakeVolumeMixer
    {
        void setPeakSamplingPeriod(std::chrono::milliseconds) override { throw std::runtime_error("no timer"); }
    };
    const vmx::test::LogCounter failures("no timer");
    FailingMixer mixer;
    auto obs = std::make_shared<NiceMock<MockMixerObserver>>();
    EXPECT_NO_THROW(mixer.addObserver(obs, false, PeakRate::Hz20));
    EXPECT_EQ(mixer.activePeakRate(), PeakRate::Hz20);
    EXPECT_GE(failures.count(), 1);
}
