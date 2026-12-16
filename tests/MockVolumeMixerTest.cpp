/**
 * @file MockVolumeMixerTest.cpp
 * @brief Unit tests for `vmx::mock::MockVolumeMixer`.
 */

/* ==== Library Includes ==================================================== */
#include <gtest/gtest.h>
#include <vmx/AudioDevice.h>
#include <vmx/AudioSession.h>
#include <vmx/mock/MockVolumeMixer.h>

/* ==== Standard Library Includes =========================================== */
#include <atomic>
#include <chrono>
#include <memory>
#include <string>
#include <thread>

namespace
{

using namespace std::chrono_literals;
using vmx::mock::MockVolumeMixer;

/* ==== Internal Types ====================================================== */

/** @brief Device observer that only counts peak samples. */
class PeakCounter final : public vmx::AudioDevice::Observer
{
  public:
    void onNameChange(
        std::string /*name*/
    ) override
    {
    }
    void onIconPathChange(
        std::string /*iconPath*/
    ) override
    {
    }
    void onStateChange(
        vmx::AudioDevice::State /*state*/
    ) override
    {
    }
    void onDefaultChange(
        bool /*bIsDefaultDevice*/
    ) override
    {
    }
    void onVolumeChange(
        float /*volume*/
    ) override
    {
    }
    void onMuteChange(
        bool /*bMuted*/
    ) override
    {
    }
    void onPeakSample(
        float /*peak*/
    ) override
    {
        m_count.fetch_add(1, std::memory_order_relaxed);
    }
    void onAudioSessionAdded(
        const std::string & /*audioSessionId*/,
        std::weak_ptr<vmx::AudioSession> /*pAudioSession*/
    ) override
    {
    }
    void onAudioSessionRemoved(
        const std::string & /*audioSessionId*/
    ) override
    {
    }

    [[nodiscard]] int count() const
    {
        return m_count.load(std::memory_order_relaxed);
    }

  private:
    std::atomic<int> m_count{0};
};

/* ==== Forward Declarations ================================================ */

std::shared_ptr<vmx::AudioDevice>
lockDevice(const MockVolumeMixer &mixer, const std::string &id);

/* ==== Static Function Implementations ===================================== */

std::shared_ptr<vmx::AudioDevice>
lockDevice
(
    const MockVolumeMixer &mixer,
    const std::string     &id
)
{
    const auto devices = mixer.getDevices();
    const auto it      = devices.find(id);
    return (it == devices.end()) ? nullptr : it->second.lock();
}

} // namespace

/* ==== Tests =============================================================== */

TEST(
    MockVolumeMixerTest,
    ExposesTwoDevicesAndTwoSessions
)
{
    const MockVolumeMixer mixer;
    ASSERT_EQ(mixer.getDevices().size(), 2U);

    const auto pSpeakers   = lockDevice(mixer, "mock-speakers");
    const auto pHeadphones = lockDevice(mixer, "mock-headphones");
    ASSERT_NE(pSpeakers, nullptr);
    ASSERT_NE(pHeadphones, nullptr);
    EXPECT_EQ(pSpeakers->getName(), "Mock Speakers");
    EXPECT_TRUE(pSpeakers->isDefault());
    EXPECT_FALSE(pHeadphones->isDefault());
    EXPECT_FLOAT_EQ(pSpeakers->getVolume(), 0.75F);

    const auto sessions = pSpeakers->getSessions();
    ASSERT_EQ(sessions.size(), 2U);
    const auto pMusic = sessions.at("mock-music").lock();
    ASSERT_NE(pMusic, nullptr);
    EXPECT_EQ(pMusic->getName(), "Mock Music");
    EXPECT_EQ(pMusic->getProcessId(), 1001U);
    EXPECT_TRUE(pHeadphones->getSessions().empty());
}

TEST(
    MockVolumeMixerTest,
    AppliesVolumeAndMuteChanges
)
{
    const MockVolumeMixer mixer;
    const auto            pSpeakers = lockDevice(mixer, "mock-speakers");
    ASSERT_NE(pSpeakers, nullptr);

    EXPECT_TRUE(pSpeakers->changeVolume(0.3F));
    EXPECT_TRUE(pSpeakers->changeMute(true));
    EXPECT_FLOAT_EQ(pSpeakers->getVolume(), 0.3F);
    EXPECT_TRUE(pSpeakers->isMuted());

    const auto pBrowser = pSpeakers->getSessions().at("mock-browser").lock();
    ASSERT_NE(pBrowser, nullptr);
    EXPECT_TRUE(pBrowser->changeVolume(0.1F));
    EXPECT_FLOAT_EQ(pBrowser->getVolume(), 0.1F);
}

TEST(
    MockVolumeMixerTest,
    AnimatesPeaksOnlyWhileSamplingIsOn
)
{
    MockVolumeMixer mixer;
    const auto      pSpeakers = lockDevice(mixer, "mock-speakers");
    ASSERT_NE(pSpeakers, nullptr);
    const auto pCounter = std::make_shared<PeakCounter>();
    pSpeakers->addObserver(pCounter, false);

    std::this_thread::sleep_for(60ms);
    EXPECT_EQ(pCounter->count(), 0) << "no peaks before sampling starts";

    mixer.setPeakSamplingPeriod(5ms);
    const auto deadline = std::chrono::steady_clock::now() + 2s;
    while ((pCounter->count() < 3) &&
           (std::chrono::steady_clock::now() < deadline))
    {
        std::this_thread::sleep_for(5ms);
    }
    EXPECT_GE(pCounter->count(), 3);

    mixer.setPeakSamplingPeriod(0ms);
    std::this_thread::sleep_for(30ms); // let an in-flight sample land
    const int stopped = pCounter->count();
    std::this_thread::sleep_for(60ms);
    EXPECT_EQ(pCounter->count(), stopped) << "peaks continued after period 0";
    pSpeakers->removeObserver(pCounter);
}
