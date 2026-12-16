/**
 * @file PeakRouter.h
 * @brief Internal arbiter of a VolumeMixer's peak sampling rate and per-observer peak delivery.
 * @ingroup internal_core
 */

#pragma once

/* ==== Application Includes =============================================== */
#include <vmx/PeakRate.h>
#include <vmx/VolumeMixer.h>

/* ==== Standard Library Includes ========================================== */
#include <chrono>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace vmx
{

class NotificationDispatcher;

namespace detail
{

/**
 * @brief Decides how fast a mixer samples peaks and hands each observer its own share.
 * @ingroup internal_core
 *
 * Every observer registered with a rate other than PeakRate::Off is a
 * subscriber. The mixer samples at the fastest rate any live subscriber
 * wants, applied through the backend hook given to `attach()`; with no
 * subscriber left it stops sampling. A subscriber whose observer has expired
 * is dropped on the next sample, so a dead observer holds the sampling rate
 * for at most one more sample.
 *
 * Each subscriber receives, per device or session, the loudest sample of
 * every one of its periods: with the mixer at 25 ms, a 100 ms subscriber gets
 * the maximum of 4 samples. A delivery equal to the last one for that device
 * or session (within the usual float tolerance) is skipped, as observers'
 * other notifications are.
 *
 * Owned through a std::shared_ptr so that devices' peak sinks can keep it
 * alive; the mixer detaches it before it is destroyed.
 */
class PeakRouter
{
public:
    /** @brief Applies a sampling period to the mixer's backend (0 ms stops sampling). */
    using ApplyFn = std::function<void(std::chrono::milliseconds period)>;

    /** @brief Delivers through @p dispatcher, as every other notification is. */
    explicit PeakRouter(std::shared_ptr<NotificationDispatcher> dispatcher);

    /** @brief Sets the backend hook; until then, and after `detach()`, rates are only recorded. */
    void attach(ApplyFn apply);

    /** @brief Clears the backend hook, waiting for a call already running. */
    void detach();

    /** @brief Sets @p pObserver's rate (adding or dropping it as a subscriber) and re-arbitrates. */
    void setRate(const std::shared_ptr<VolumeMixer::Observer> &pObserver, PeakRate rate);

    /** @brief Drops @p pObserver and re-arbitrates. */
    void remove(const std::shared_ptr<VolumeMixer::Observer> &pObserver);

    /** @brief The rate the mixer currently samples at. */
    PeakRate activeRate() const;

    /** @brief Takes one sample of a device (@p sessionId empty) or of one of its sessions. */
    void onPeak(const std::string &deviceId, const std::string &sessionId, float peak);

    /** @brief Forgets what was held for a session that left its device. */
    void onSessionRemoved(const std::string &deviceId, const std::string &sessionId);

    /** @brief Forgets what was held for a device and its sessions. */
    void onDeviceRemoved(const std::string &deviceId);

private:
    /** @brief Device ID and session ID (empty for the device itself). */
    using Key = std::pair<std::string, std::string>;

    /** @brief What one subscriber holds for one device or session. */
    struct Held
    {
        float max = 0.0f;                /**< Loudest sample of the period so far. */
        unsigned count = 0;              /**< Samples so far this period. */
        std::optional<float> delivered;  /**< Last level delivered. */
    };

    /** @brief One observer that wants peaks. */
    struct Subscriber
    {
        std::weak_ptr<VolumeMixer::Observer> observer;
        PeakRate rate = PeakRate::Off;
        std::map<Key, Held> held;
    };

    /** @brief Drops expired subscribers; true if any went. Caller holds m_mutex. */
    bool pruneLocked();

    /** @brief Recomputes the fastest wanted rate and applies it if it changed. Caller holds m_mutex. */
    void arbitrateLocked();

    std::shared_ptr<NotificationDispatcher> m_dispatcher;
    mutable std::mutex m_mutex;
    ApplyFn m_apply;
    PeakRate m_activeRate = PeakRate::Off;
    std::vector<Subscriber> m_subscribers;
};

} // namespace detail
} // namespace vmx
