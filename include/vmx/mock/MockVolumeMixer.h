/**
 * @file MockVolumeMixer.h
 * @brief Synthetic `vmx::VolumeMixer` with two devices and two sessions.
 * @ingroup mock_api
 */
#pragma once

/* ==== Library Includes ==================================================== */
#include <vmx/VolumeMixer.h>

/* ==== Standard Library Includes =========================================== */
#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <thread>

namespace vmx::mock
{

class MockAudioDevice;
class MockAudioSession;

/**
 * @ingroup mock_api
 * @brief Fake mixer exposing "Mock Speakers" (default, with "Mock Music" and
 *        "Mock Browser" sessions) and "Mock Headphones".
 *
 * A background thread animates every peak meter at the fastest rate its
 * observers ask for (see VolumeMixer::addObserver()). Works on any OS and
 * needs no audio hardware.
 */
class MockVolumeMixer final : public vmx::VolumeMixer
{
  public:
    /**
     * @brief Creates the synthetic devices and sessions and starts the paused animation thread.
     * @param maxVolume What maxVolume() returns and changeVolume() accepts; above 1.0 to act like Linux.
     */
    explicit MockVolumeMixer(float maxVolume = 1.0F);
    /** @brief Stops the animation thread and releases the synthetic devices and sessions. */
    ~MockVolumeMixer() override;

    MockVolumeMixer(const MockVolumeMixer &)            = delete;
    MockVolumeMixer &operator=(const MockVolumeMixer &) = delete;

    /** @brief The highest volume given to the constructor. */
    [[nodiscard]] float maxVolume() const override { return m_maxVolume; }

  protected:
    /** @brief Animates the peak meters every @p period (0 ms stops them). */
    void setPeakSamplingPeriod(std::chrono::milliseconds period) override;

  private:
    void peakLoop();

    const float m_maxVolume;

    std::shared_ptr<MockAudioDevice>  m_pDev1;
    std::shared_ptr<MockAudioDevice>  m_pDev2;
    std::shared_ptr<MockAudioSession> m_pSess1;
    std::shared_ptr<MockAudioSession> m_pSess2;

    std::mutex                m_mutex;
    std::condition_variable   m_cv;
    bool                      m_bStopping = false;
    std::chrono::milliseconds m_period{0};
    std::thread               m_peakThread;
};

} // namespace vmx::mock

