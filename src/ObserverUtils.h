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
#include <string>
#include <utility>
#include <vector>

namespace vmx
{
namespace detail
{

constexpr float kFloatComparisonEpsilon = 1e-4f;

inline bool
floatNearlyEqual(float a, float b, float epsilon = kFloatComparisonEpsilon)
{
    if ((a == 0.0f) != (b == 0.0f) || (a == 1.0f) != (b == 1.0f))
    {
        return false;
    }
    return std::fabs(a - b) <= epsilon;
}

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
                    try
                    {
                        fn(*sptr);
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
            }
        }
    );
}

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
