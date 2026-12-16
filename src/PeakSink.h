/**
 * @file PeakSink.h
 * @brief Internal channel carrying peak samples from sessions and devices up to their mixer.
 * @ingroup internal_core
 */

#pragma once

/* ==== Standard Library Includes ========================================== */
#include <functional>
#include <mutex>
#include <string>
#include <utility>

namespace vmx::detail
{

/**
 * @brief Where an AudioSession or AudioDevice sends every peak sample.
 * @ingroup internal_core
 *
 * A session's sink forwards to its device's sink with the session ID; a
 * device's sink forwards to its mixer's PeakRouter with the device ID. The
 * owner sets the target when it adopts the object and clears it when it lets
 * go. Emitting holds the sink's own mutex, so `clear()` returns only after any
 * emit already running has finished, and nothing reaches an owner that has
 * let go.
 */
class PeakSink
{
public:
    /** @brief Receives a peak: the session ID (empty for the device's own level) and the level. */
    using PeakFn = std::function<void(const std::string &sessionId, float peak)>;
    /** @brief Hears that a session left its device. */
    using RemovedFn = std::function<void(const std::string &sessionId)>;

    /** @brief Sends this object's peaks and session removals to @p onPeak and @p onRemoved. */
    void set(PeakFn onPeak, RemovedFn onRemoved = nullptr)
    {
        const std::lock_guard<std::mutex> lock(m_mutex);
        m_onPeak = std::move(onPeak);
        m_onRemoved = std::move(onRemoved);
    }

    /** @brief Stops sending; waits for an emit already running. */
    void clear()
    {
        set(nullptr, nullptr);
    }

    /** @brief Sends one peak sample, if anyone is listening. */
    void emit(const std::string &sessionId, float peak)
    {
        const std::lock_guard<std::mutex> lock(m_mutex);
        if (m_onPeak)
        {
            m_onPeak(sessionId, peak);
        }
    }

    /** @brief Says that the session @p sessionId left, if anyone is listening. */
    void sessionRemoved(const std::string &sessionId)
    {
        const std::lock_guard<std::mutex> lock(m_mutex);
        if (m_onRemoved)
        {
            m_onRemoved(sessionId);
        }
    }

private:
    std::mutex m_mutex;
    PeakFn m_onPeak;
    RemovedFn m_onRemoved;
};

} // namespace vmx::detail
