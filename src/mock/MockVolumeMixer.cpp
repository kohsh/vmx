/**
 * @file MockVolumeMixer.cpp
 * @brief Synthetic `vmx::VolumeMixer` implementation.
 */

/* ==== Application Includes ================================================ */
#include <vmx/mock/MockVolumeMixer.h>

#include "MockAudioDevice.h"
#include "MockAudioSession.h"

namespace vmx::mock
{

/* ==== Public Function Implementations ===================================== */

MockVolumeMixer::MockVolumeMixer
(
    float maxVolume
)
    : m_maxVolume(maxVolume)
{
    m_pDev1 =
        std::make_shared<MockAudioDevice>("Mock Speakers", true, 0.75F, false, maxVolume);
    m_pDev2 = std::make_shared<MockAudioDevice>(
        "Mock Headphones", false, 0.50F, false, maxVolume
    );
    m_pSess1 =
        std::make_shared<MockAudioSession>("Mock Music", 1001U, 0.80F, false, maxVolume);
    m_pSess2 =
        std::make_shared<MockAudioSession>("Mock Browser", 2002U, 0.60F, false, maxVolume);

    m_pDev1->addMockSession("mock-music", m_pSess1);
    m_pDev1->addMockSession("mock-browser", m_pSess2);
    addDevice("mock-speakers", m_pDev1);
    addDevice("mock-headphones", m_pDev2);

    m_peakThread = std::thread([this] { peakLoop(); });
}

MockVolumeMixer::~MockVolumeMixer()
{
    try
    {
        {
            const std::scoped_lock lock(m_mutex);
            m_bStopping = true;
        }
        m_cv.notify_all();
        if (m_peakThread.joinable())
        {
            m_peakThread.join();
        }
    }
    catch (...) // NOLINT(bugprone-empty-catch)
    {
        // Destructor must never propagate exceptions.
    }
}

void
MockVolumeMixer::setPeakSamplingPeriod
(
    std::chrono::milliseconds period
)
{
    {
        const std::scoped_lock lock(m_mutex);
        m_period = period;
    }
    m_cv.notify_all();
}

/* ==== Private Function Implementations ==================================== */

void
MockVolumeMixer::peakLoop()
{
    float                        phase = 0.0F;
    std::unique_lock<std::mutex> lock(m_mutex);
    while (!m_bStopping)
    {
        if (m_period.count() <= 0)
        {
            m_cv.wait(
                lock, [this] { return m_bStopping || (m_period.count() > 0); }
            );
            continue;
        }
        const auto waitPeriod = m_period;
        (void)m_cv.wait_for(lock, waitPeriod, [this] { return m_bStopping; });
        if (m_bStopping || (m_period.count() <= 0))
        {
            continue;
        }

        phase += 0.25F;
        lock.unlock();
        m_pDev1->tickPeak(phase);
        m_pDev2->tickPeak(phase + 1.1F);
        m_pSess1->tickPeak(phase * 1.3F);
        m_pSess2->tickPeak((phase * 0.8F) + 0.7F);
        lock.lock();
    }
}

} // namespace vmx::mock
