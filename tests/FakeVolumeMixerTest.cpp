/**
 * @file FakeVolumeMixerTest.cpp
 * @brief Unit tests for the public fakes in `<vmx/mock/>`.
 */

#include "TestHelpers.h"

#include <vmx/mock/FakeVolumeMixer.h>

#include <chrono>
#include <memory>

using namespace std::chrono_literals;
using ::testing::_;
using ::testing::NiceMock;
using vmx::mock::FakeAudioDevice;
using vmx::mock::FakeAudioSession;
using vmx::mock::FakeVolumeMixer;
using vmx::test::MockDeviceObserver;
using vmx::test::MockMixerObserver;
using vmx::test::MockSessionObserver;
using vmx::test::flushDispatcher;

TEST(FakeVolumeMixerTest, BuildsDevicesAndSessions)
{
    FakeVolumeMixer mixer;
    auto pDevice  = std::make_shared<FakeAudioDevice>("Speakers", true, 0.5F);
    auto pSession = std::make_shared<FakeAudioSession>("Music", 42U, 0.25F, true);
    pDevice->addFakeSession("music", pSession);
    mixer.addFakeDevice("speakers", pDevice);

    ASSERT_EQ(mixer.getDevices().size(), 1U);
    EXPECT_EQ(pDevice->getName(), "Speakers");
    EXPECT_TRUE(pDevice->isDefault());
    EXPECT_FLOAT_EQ(pDevice->getVolume(), 0.5F);
    ASSERT_EQ(pDevice->getSessions().size(), 1U);
    EXPECT_EQ(pSession->getProcessId(), 42U);
    EXPECT_TRUE(pSession->isMuted());
    EXPECT_EQ(pSession->getControlCapability(), vmx::AudioSession::ControlCapability::Full);

    auto obs = std::make_shared<NiceMock<MockMixerObserver>>();
    EXPECT_CALL(*obs, onAudioDeviceRemoved("speakers"));
    mixer.addObserver(obs, false);
    mixer.removeFakeDevice("speakers");
    flushDispatcher();
    EXPECT_TRUE(mixer.getDevices().empty());
}

TEST(FakeVolumeMixerTest, EmitsChangesToObservers)
{
    auto pDevice  = std::make_shared<FakeAudioDevice>("Speakers");
    auto pSession = std::make_shared<FakeAudioSession>("Music", 1U);
    auto devObs   = std::make_shared<NiceMock<MockDeviceObserver>>();
    auto sessObs  = std::make_shared<NiceMock<MockSessionObserver>>();
    pDevice->addObserver(devObs, false);
    pSession->addObserver(sessObs, false);

    EXPECT_CALL(*devObs, onVolumeChange(0.3F));
    EXPECT_CALL(*devObs, onAudioSessionAdded("music", _));
    EXPECT_CALL(*sessObs, onNameChange("Radio"));
    EXPECT_CALL(*sessObs, onMuteChange(true));
    pDevice->emitVolume(0.3F);
    pDevice->addFakeSession("music", pSession);
    pSession->emitName("Radio");
    pSession->emitMute(true);
    flushDispatcher();
}

TEST(FakeVolumeMixerTest, BackendCanRefuseChanges)
{
    auto pDevice  = std::make_shared<FakeAudioDevice>("Speakers", false, 0.8F);
    auto pSession = std::make_shared<FakeAudioSession>("Music", 1U, 0.6F);

    EXPECT_TRUE(pDevice->changeVolume(0.4F));
    EXPECT_FLOAT_EQ(pDevice->getVolume(), 0.4F);

    pDevice->setFailBackend(true);
    pSession->setFailBackend(true);
    EXPECT_FALSE(pDevice->changeVolume(0.1F));
    EXPECT_FALSE(pDevice->changeMute(true));
    EXPECT_FALSE(pSession->changeVolume(0.1F));
    EXPECT_FLOAT_EQ(pDevice->getVolume(), 0.4F);
    EXPECT_FLOAT_EQ(pSession->getVolume(), 0.6F);
}

TEST(FakeVolumeMixerTest, RecordsThePeakSamplingPeriodItsObserversAskFor)
{
    FakeVolumeMixer mixer;
    EXPECT_EQ(mixer.peakSamplingSetCount(), 0);
    auto obs = std::make_shared<NiceMock<MockMixerObserver>>();
    mixer.addObserver(obs, false, vmx::PeakRate::Hz20);
    EXPECT_TRUE(mixer.waitPeakSamplingPeriod(50ms));
    EXPECT_EQ(mixer.lastPeakSamplingPeriod(), 50ms);
    EXPECT_EQ(mixer.peakSamplingSetCount(), 1);
    mixer.removeObserver(obs);
    EXPECT_EQ(mixer.lastPeakSamplingPeriod(), 0ms);
}

TEST(FakeVolumeMixerTest, EmittedPeaksReachObserversAtTheirRate)
{
    FakeVolumeMixer mixer;
    auto pDevice  = std::make_shared<FakeAudioDevice>("Speakers");
    auto pSession = std::make_shared<FakeAudioSession>("Music", 1U);
    pDevice->addFakeSession("music", pSession);
    mixer.addFakeDevice("speakers", pDevice);
    auto obs = std::make_shared<NiceMock<MockMixerObserver>>();
    mixer.addObserver(obs, false, vmx::PeakRate::Hz20);

    EXPECT_CALL(*obs, onPeakSample("speakers", "", 0.7F));
    EXPECT_CALL(*obs, onPeakSample("speakers", "music", 0.4F));
    pDevice->emitPeak(0.7F);
    pSession->emitPeak(0.4F);
    flushDispatcher();
}
