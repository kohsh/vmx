/**
 * @file FakeVolumeMixer.h
 * @brief Deterministic in-memory `vmx::VolumeMixer` for unit tests.
 * @ingroup mock_api
 */

#pragma once

/* ==== VMX Includes ======================================================= */
#include <vmx/VolumeMixer.h>
#include <vmx/mock/FakeAudioDevice.h>

/* ==== Standard Library Includes ========================================== */
#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <string>
#include <utility>

namespace vmx::mock
{

/**
 * @ingroup mock_api
 * @brief Deterministic in-memory mixer for unit tests.
 *
 * Starts with no devices: add them with `addFakeDevice()`. It never samples
 * on its own: a test publishes levels with FakeAudioDevice::emitPeak() and
 * FakeAudioSession::emitPeak(), and the mixer delivers them to its observers
 * at their rates. It records the sampling period the mixer gives its backend,
 * so a test can check the rate its observers asked for.
 */
class FakeVolumeMixer final : public vmx::VolumeMixer
{
  public:
    /** @brief Constructs an empty mixer that reports @p maxVolume from maxVolume(). */
    explicit FakeVolumeMixer(
        float maxVolume = 1.0F
    )
        : m_maxVolume(maxVolume)
    {
    }

    /** @brief The highest volume given to the constructor. */
    [[nodiscard]] float maxVolume() const override { return m_maxVolume; }

    /** @brief Returns the most recent peak sampling period requested by the base mixer. */
    [[nodiscard]] std::chrono::milliseconds lastPeakSamplingPeriod() const
    {
        const std::scoped_lock lock(m_mutex);
        return m_peakPeriod;
    }

    /** @brief Returns how many times setPeakSamplingPeriod() has been called. */
    [[nodiscard]] int peakSamplingSetCount() const
    {
        const std::scoped_lock lock(m_mutex);
        return m_peakSetCount;
    }

    /**
     * @brief Waits until lastPeakSamplingPeriod() equals @p expected or @p timeout elapses.
     * @param expected Target peak sampling period.
     * @param timeout  Maximum time to wait.
     * @return true if @p expected was observed before @p timeout.
     */
    [[nodiscard]] bool waitPeakSamplingPeriod(
        std::chrono::milliseconds expected,
        std::chrono::milliseconds timeout = std::chrono::milliseconds(2000)
    ) const
    {
        std::unique_lock<std::mutex> lock(m_mutex);
        return m_cv.wait_for(
            lock, timeout, [this, expected] { return m_peakPeriod == expected; }
        );
    }

    /** @brief Registers @p pDevice under @p deviceId and notifies mixer observers. */
    void addFakeDevice(
        const std::string               &deviceId,
        std::shared_ptr<FakeAudioDevice> pDevice
    )
    {
        addDevice(deviceId, std::move(pDevice));
    }

    /** @brief Removes the device identified by @p deviceId and notifies mixer observers. */
    void removeFakeDevice(
        const std::string &deviceId
    )
    {
        removeDevice(deviceId);
    }

  protected:
    /** @brief Records @p period instead of sampling; see lastPeakSamplingPeriod(). */
    void setPeakSamplingPeriod(
        std::chrono::milliseconds period
    ) override
    {
        {
            const std::scoped_lock lock(m_mutex);
            m_peakPeriod = period;
            m_peakSetCount++;
        }
        m_cv.notify_all();
    }

  private:
    const float                     m_maxVolume;
    mutable std::mutex              m_mutex;
    mutable std::condition_variable m_cv;
    std::chrono::milliseconds       m_peakPeriod{0};
    int                             m_peakSetCount = 0;
};

} // namespace vmx::mock
