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
    [[nodiscard]] std::chrono::milliseconds lastPeakSamplingPeriod() const
    {
        const std::scoped_lock lock(m_mutex);
        return m_peakPeriod;
    }

    [[nodiscard]] int peakSamplingSetCount() const
    {
        const std::scoped_lock lock(m_mutex);
        return m_peakSetCount;
    }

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

    void addFakeDevice(
        const std::string               &deviceId,
        std::shared_ptr<FakeAudioDevice> pDevice
    )
    {
        addDevice(deviceId, std::move(pDevice));
    }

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
    mutable std::mutex              m_mutex;
    mutable std::condition_variable m_cv;
    std::chrono::milliseconds       m_peakPeriod{0};
    int                             m_peakSetCount = 0;
};

} // namespace vmx::mock
