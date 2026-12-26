/**
 * @file PulseMeterBuffer.h
 * @brief Plays out peak values that arrive a few at a time.
 * @ingroup internal_linux
 */

#pragma once

/* ==== Standard Library Includes ========================================== */
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <deque>

namespace vmx::pulse
{

/** @brief Time covered by one step of a meter, the fastest PeakRate. @ingroup internal_linux */
inline constexpr std::chrono::milliseconds kMeterStep{25};

/**
 * @brief Values a second a meter stream asks for.
 * @ingroup internal_linux
 *
 * Asking PipeWire 1.0 for just the 40 a second that are shown loses some of them, with pauses
 * of over a second in an app's meter. With 200 none is lost, and no pause exceeds 200 ms
 * (about a second on PipeWire 0.3.48, on a busy machine).
 */
inline constexpr uint32_t kMeterRate = 200;

/** @brief Values combined into one step. @ingroup internal_linux */
inline constexpr size_t kMeterValuesPerStep = kMeterRate * static_cast<size_t>(kMeterStep.count()) / 1000U;

/**
 * @brief Values in each delivery of a meter stream: 50 ms.
 * @ingroup internal_linux
 *
 * Asking for 25 ms or less makes PipeWire 1.0 silence programs that use it natively, such as
 * `pw-play`, when meters are detached and attached again at once: measured about every second
 * time with 25 ms, never with 50 ms.
 */
inline constexpr size_t kMeterValuesPerChunk = 2U * kMeterValuesPerStep;

/**
 * @brief Queue between a meter stream, which delivers in bursts, and the steady peak sampling.
 * @ingroup internal_linux
 *
 * Plays one step at a time, so a burst after a pause fills the queue and bridges the next
 * pause. Not thread-safe.
 */
class PulseMeterBuffer
{
public: /* Methods */
    /** @brief Adds a value from the stream; broken ones count as silence. */
    void push(float value)
    {
        m_step = std::max(m_step, std::isfinite(value) ? std::fabs(value) : 0.0f);
        if (++m_valuesInStep < kMeterValuesPerStep)
        {
            return;
        }
        m_steps.push_back(m_step);
        m_step = 0.0f;
        m_valuesInStep = 0;
        if (m_steps.size() > kMaxQueued) // Nobody is taking them: keep the loudest
        {
            const float oldest = m_steps.front();
            m_steps.pop_front();
            m_steps.front() = std::max(m_steps.front(), oldest);
        }
    }

    /**
     * @brief The loudest value of the next @p period.
     *
     * Repeats the last one while a burst is late. A playing stream always sends values, zeros
     * included, and a paused one has no meter; so 0 for a lack of values is a last resort.
     */
    float take(std::chrono::milliseconds period)
    {
        if (m_steps.empty())
        {
            m_idle += period;
            return m_idle <= kPatience ? m_last : 0.0f;
        }
        m_idle = std::chrono::milliseconds(0);
        size_t count = static_cast<size_t>(std::max<std::chrono::milliseconds::rep>(1, (period + kMeterStep / 2) / kMeterStep));
        if (m_steps.size() > count + kMaxLag) // Fell behind
        {
            count = m_steps.size() - kMaxLag;
        }
        count = std::min(count, m_steps.size());
        const auto end = m_steps.begin() + static_cast<std::ptrdiff_t>(count);
        m_last = *std::max_element(m_steps.begin(), end);
        m_steps.erase(m_steps.begin(), end);
        return m_last;
    }

private: /* Members */
    static constexpr size_t kMaxQueued = 40;                   ///< One second
    static constexpr size_t kMaxLag = 10;                      ///< A quarter of a second
    static constexpr std::chrono::milliseconds kPatience{1500}; ///< Above the longest pause

    std::deque<float> m_steps;
    float m_step = 0.0f;
    size_t m_valuesInStep = 0;
    std::chrono::milliseconds m_idle{0};
    float m_last = 0.0f;
};

} // namespace vmx::pulse
