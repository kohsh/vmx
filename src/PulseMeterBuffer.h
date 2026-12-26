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
 * @brief Samples a second in a meter stream: plain audio.
 * @ingroup internal_linux
 *
 * libpulse can also deliver peaks only, a few a second (`PA_STREAM_PEAK_DETECT`). But that part
 * of PipeWire loses values at some rates (1.0.5 at 40 a second) and ends the whole sound server
 * at others (0.3.65 at 200). Plain audio works everywhere, and finding its peaks costs little.
 */
inline constexpr uint32_t kMeterRate = 48000;

/**
 * @brief Channels of a meter stream, of which the louder counts.
 * @ingroup internal_linux
 *
 * Not one: mixing stereo to mono halves a sound on one side only, and PipeWire 0.3.65
 * makes it louder by the square root of 2.
 */
inline constexpr uint8_t kMeterChannels = 2;

/** @brief Samples combined into one step. @ingroup internal_linux */
inline constexpr size_t kMeterValuesPerStep = kMeterChannels * kMeterRate * static_cast<size_t>(kMeterStep.count()) / 1000U;

/**
 * @brief Samples in each delivery of a meter stream: 50 ms.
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
    /** @param valuesPerStep How many values make a step; tests use fewer. */
    explicit PulseMeterBuffer(size_t valuesPerStep = kMeterValuesPerStep) : m_valuesPerStep(valuesPerStep) {}

    /** @brief Adds a value from the stream; broken ones count as silence. */
    void push(float value)
    {
        m_step = std::max(m_step, std::isfinite(value) ? std::fabs(value) : 0.0f);
        if (++m_valuesInStep < m_valuesPerStep)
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

    const size_t m_valuesPerStep;
    std::deque<float> m_steps;
    float m_step = 0.0f;
    size_t m_valuesInStep = 0;
    std::chrono::milliseconds m_idle{0};
    float m_last = 0.0f;
};

} // namespace vmx::pulse
