/**
 * @file ObserverUtils.h
 * @brief Internal helpers for observer list management, deduplication, and dispatch.
 * @ingroup internal_core
 */

#pragma once

/* ==== Application Includes =============================================== */
#include "NotificationDispatcher.h"
#include <vmx/Log.h>

/* ==== Standard Library Includes ========================================== */
#include <algorithm>
#include <cmath>
#include <exception>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace vmx
{

/**
 * @brief Internal implementation utilities not part of the public vmx API.
 * @ingroup internal_core
 */
namespace detail
{

/** @brief Sanitizes a volume update: ignores non-finite values, clamps finite values to [0.0, @p limit]. */
inline std::optional<float>
sanitizeVolume(float volume, float limit = 1.0f) noexcept
{
    if (!std::isfinite(volume))
    {
        return std::nullopt;
    }
    volume = std::clamp(volume, 0.0f, limit);
    return (volume == 0.0f) ? 0.0f : volume;
}

/** @brief Sanitizes a peak sample: ignores non-finite values, clamps negative values to 0.0, keeps peaks > 1.0. */
inline std::optional<float>
sanitizePeak(float peak) noexcept
{
    if (!std::isfinite(peak))
    {
        return std::nullopt;
    }
    peak = std::max(0.0f, peak);
    return (peak == 0.0f) ? 0.0f : peak;
}

/** @brief Default tolerance used to suppress insignificant floating-point jitter in volume/peak updates. */
constexpr float kFloatComparisonEpsilon = 1e-4f;

/**
 * @brief Compares two normalized floating-point audio values while preserving exact `0.0f` and `1.0f` boundaries.
 *
 * Boundary values (`0.0f` and `1.0f`) are never coalesced with non-boundary values so
 * silence and full-scale transitions always notify observers.
 *
 * @param a       First value.
 * @param b       Second value.
 * @param epsilon Maximum absolute difference considered equal for interior values.
 * @return true if @p a and @p b are considered equivalent.
 */
inline bool
floatNearlyEqual(float a, float b, float epsilon = kFloatComparisonEpsilon)
{
    if ((a == 0.0f) != (b == 0.0f) || (a == 1.0f) != (b == 1.0f))
    {
        return false;
    }
    return std::fabs(a - b) <= epsilon;
}

/**
 * @brief Removes expired weak observer entries in place and returns a snapshot of live entries.
 *
 * Caller must hold the mutex guarding @p observers.
 */
template <typename ObserverT>
std::vector<std::weak_ptr<ObserverT>>
snapshotAndPrune(std::vector<std::weak_ptr<ObserverT>> &observers)
{
    std::vector<std::weak_ptr<ObserverT>> active;
    active.reserve(observers.size());
    for (auto it = observers.begin(); it != observers.end();)
    {
        if (it->expired())
        {
            it = observers.erase(it);
        }
        else
        {
            active.push_back(*it);
            ++it;
        }
    }
    return active;
}

/**
 * @brief Invokes a single observer callback inside an exception firewall.
 */
template <typename CallbackT>
void
invokeObserverSafely(CallbackT &&callback)
{
    try
    {
        callback();
    }
    catch (const std::exception &e)
    {
        logMessage(LogLevel::Error, "Observer", std::string("Uncaught exception in observer callback: ") + e.what());
    }
    catch (...)
    {
        logMessage(LogLevel::Error, "Observer", "Unknown exception in observer callback");
    }
}

/**
 * @brief Enqueues @p callback on @p dispatcher for every live observer in @p observers.
 *
 * Each observer invocation is individually wrapped in a `try/catch` block so an exception
 * thrown by one observer is logged and never prevents delivery to remaining observers.
 */
template <typename ObserverT, typename CallbackT>
void
dispatchToObservers(
    const std::shared_ptr<NotificationDispatcher> &dispatcher,
    std::vector<std::weak_ptr<ObserverT>> observers,
    CallbackT callback
)
{
    if (observers.empty() || !dispatcher)
    {
        return;
    }

    dispatcher->enqueue(
        [obsList = std::move(observers), fn = std::move(callback)]()
        {
            for (const auto &wptr : obsList)
            {
                if (auto sptr = wptr.lock())
                {
                    invokeObserverSafely([&fn, &sptr]() { fn(*sptr); });
                }
            }
        }
    );
}

/**
 * @brief Appends @p pObserver to @p observers if not already registered.
 *
 * Caller must hold the mutex guarding @p observers.
 */
template <typename ObserverT>
void
addUniqueObserver(
    std::vector<std::weak_ptr<ObserverT>> &observers,
    const std::shared_ptr<ObserverT> &pObserver
)
{
    auto isEqual = [&pObserver](const std::weak_ptr<ObserverT> &wptr)
    {
        return wptr.lock() == pObserver;
    };
    if (std::find_if(observers.begin(), observers.end(), isEqual) == observers.end())
    {
        observers.emplace_back(pObserver);
    }
}

/**
 * @brief Removes @p pObserver and any expired entries from @p observers.
 *
 * Caller must hold the mutex guarding @p observers.
 */
template <typename ObserverT>
void
eraseObserver(
    std::vector<std::weak_ptr<ObserverT>> &observers,
    const std::shared_ptr<ObserverT> &pObserver
)
{
    observers.erase(
        std::remove_if(
            observers.begin(),
            observers.end(),
            [&pObserver](const std::weak_ptr<ObserverT> &wptr)
            {
                return wptr.expired() || wptr.lock() == pObserver;
            }
        ),
        observers.end()
    );
}

/**
 * @brief Updates @p field under @p mutex using a custom equality predicate and notifies observers on change.
 */
template <typename MutexT, typename ValueT, typename EqualFn, typename ObserverT>
void
updateFieldAndNotify(
    MutexT &mutex,
    ValueT &field,
    ValueT newValue,
    EqualFn equalFn,
    const std::shared_ptr<NotificationDispatcher> &dispatcher,
    std::vector<std::weak_ptr<ObserverT>> &observers,
    void (ObserverT::*callback)(ValueT)
)
{
    std::lock_guard<MutexT> lock(mutex);
    if (equalFn(field, newValue))
    {
        return;
    }
    field = newValue;
    dispatchToObservers(dispatcher, snapshotAndPrune(observers), [val = std::move(newValue), callback](ObserverT &obs) {
        (obs.*callback)(val);
    });
}

/**
 * @brief Convenience overload of `updateFieldAndNotify()` using `std::equal_to<ValueT>`.
 */
template <typename MutexT, typename ValueT, typename ObserverT>
void
updateFieldAndNotify(
    MutexT &mutex,
    ValueT &field,
    ValueT newValue,
    const std::shared_ptr<NotificationDispatcher> &dispatcher,
    std::vector<std::weak_ptr<ObserverT>> &observers,
    void (ObserverT::*callback)(ValueT)
)
{
    updateFieldAndNotify(
        mutex,
        field,
        std::move(newValue),
        std::equal_to<ValueT>{},
        dispatcher,
        observers,
        callback
    );
}

} // namespace detail
} // namespace vmx
