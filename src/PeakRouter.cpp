/* ==== Application Includes =============================================== */
#include "PeakRouter.h"
#include "NotificationDispatcher.h"
#include "ObserverUtils.h"
#include <vmx/Log.h>

/* ==== Standard Library Includes ========================================== */
#include <algorithm>
#include <exception>

namespace vmx::detail
{

namespace
{

/** @brief True if @p a is a faster rate than @p b (PeakRate::Off is the slowest). */
bool
isFaster(PeakRate a, PeakRate b)
{
    return static_cast<int>(a) > static_cast<int>(b);
}

} // namespace

PeakRouter::PeakRouter(std::shared_ptr<NotificationDispatcher> dispatcher)
  : m_dispatcher(std::move(dispatcher))
{
}

void
PeakRouter::attach(ApplyFn apply)
{
    const std::lock_guard<std::mutex> lock(m_mutex);
    m_apply = std::move(apply);
}

void
PeakRouter::detach()
{
    const std::lock_guard<std::mutex> lock(m_mutex);
    m_apply = nullptr;
}

void
PeakRouter::setRate
(
    const std::shared_ptr<VolumeMixer::Observer> &pObserver,
    PeakRate rate
)
{
    if (!pObserver)
    {
        return;
    }
    const std::lock_guard<std::mutex> lock(m_mutex);
    auto it = std::find_if(m_subscribers.begin(), m_subscribers.end(),
        [&pObserver](const Subscriber &s) { return s.observer.lock() == pObserver; });
    if (rate == PeakRate::Off)
    {
        if (it != m_subscribers.end())
        {
            m_subscribers.erase(it);
        }
    }
    else if (it == m_subscribers.end())
    {
        m_subscribers.push_back(Subscriber{pObserver, rate, {}});
    }
    else if (it->rate != rate)
    {
        it->rate = rate;
        it->held.clear(); // A new period starts now.
    }
    (void)pruneLocked();
    arbitrateLocked();
}

void
PeakRouter::remove(const std::shared_ptr<VolumeMixer::Observer> &pObserver)
{
    setRate(pObserver, PeakRate::Off);
}

PeakRate
PeakRouter::activeRate() const
{
    const std::lock_guard<std::mutex> lock(m_mutex);
    return m_activeRate;
}

void
PeakRouter::onPeak
(
    const std::string &deviceId,
    const std::string &sessionId,
    float peak
)
{
    const auto sanitized = sanitizePeak(peak);
    if (!sanitized)
    {
        return;
    }
    peak = *sanitized;
    const std::lock_guard<std::mutex> lock(m_mutex);
    if (pruneLocked())
    {
        arbitrateLocked();
    }
    if (m_activeRate == PeakRate::Off)
    {
        return; // A sample still in flight after sampling stopped.
    }
    const auto activePeriod = peakPeriod(m_activeRate).count();
    const Key key{deviceId, sessionId};
    for (auto &sub : m_subscribers)
    {
        const auto wanted = static_cast<unsigned>(std::max<long long>(1, peakPeriod(sub.rate).count() / activePeriod));
        Held &held = sub.held[key];
        held.max = (held.count == 0) ? peak : std::max(held.max, peak);
        if (++held.count < wanted)
        {
            continue;
        }
        const float level = held.max;
        held.count = 0;
        if (held.delivered && floatNearlyEqual(*held.delivered, level))
        {
            continue;
        }
        held.delivered = level;
        dispatchToObservers(
            m_dispatcher,
            std::vector<std::weak_ptr<VolumeMixer::Observer>>{sub.observer},
            [deviceId, sessionId, level](VolumeMixer::Observer &obs) {
                obs.onPeakSample(deviceId, sessionId, level);
            }
        );
    }
}

void
PeakRouter::onSessionRemoved
(
    const std::string &deviceId,
    const std::string &sessionId
)
{
    const std::lock_guard<std::mutex> lock(m_mutex);
    for (auto &sub : m_subscribers)
    {
        sub.held.erase(Key{deviceId, sessionId});
    }
}

void
PeakRouter::onDeviceRemoved(const std::string &deviceId)
{
    const std::lock_guard<std::mutex> lock(m_mutex);
    for (auto &sub : m_subscribers)
    {
        std::erase_if(sub.held, [&deviceId](const auto &entry) { return entry.first.first == deviceId; });
    }
}

bool
PeakRouter::pruneLocked()
{
    const auto before = m_subscribers.size();
    std::erase_if(m_subscribers, [](const Subscriber &s) { return s.observer.expired(); });
    return m_subscribers.size() != before;
}

void
PeakRouter::arbitrateLocked()
{
    PeakRate fastest = PeakRate::Off;
    for (const auto &sub : m_subscribers)
    {
        if (isFaster(sub.rate, fastest))
        {
            fastest = sub.rate;
        }
    }
    if (fastest == m_activeRate)
    {
        return;
    }
    m_activeRate = fastest;
    for (auto &sub : m_subscribers)
    {
        for (auto &entry : sub.held)
        {
            entry.second.count = 0; // Periods restart at the new rate.
        }
    }
    if (m_apply)
    {
        try
        {
            m_apply(peakPeriod(fastest));
        }
        catch (const std::exception &e)
        {
            logMessage(LogLevel::Error, "VolumeMixer", std::string("Setting the peak sampling period failed: ") + e.what());
        }
    }
}

} // namespace vmx::detail
