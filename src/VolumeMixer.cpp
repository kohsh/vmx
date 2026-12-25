/* ==== Application Includes =============================================== */
#include <vmx/VolumeMixer.h>
#include <vmx/Log.h>
#include "NotificationDispatcher.h"
#include "ObserverUtils.h"
#include "PeakRouter.h"
#include "PeakSink.h"

/* ==== Standard Library Includes ========================================== */
#include <algorithm>
#include <stdexcept>
#include <utility>
#include <vector>

/* ==== Macros ============================================================= */
#define LOCK_GUARD(mutex_var) const std::lock_guard<decltype(mutex_var)> lock(mutex_var)

namespace vmx
{

/* ==== VolumeMixer Methods ================================================ */
VolumeMixer::VolumeMixer()
  : m_dispatcher(NotificationDispatcher::acquire()),
    m_pPeakRouter(std::make_shared<detail::PeakRouter>(m_dispatcher))
{
    m_pPeakRouter->attach([this](std::chrono::milliseconds period) { setPeakSamplingPeriod(period); });
}

VolumeMixer::~VolumeMixer()
{
    m_pPeakRouter->detach();
    std::map<std::string, std::shared_ptr<AudioDevice>> devices;
    {
        LOCK_GUARD(m_mutex);
        devices = m_audioDevices;
    }
    for (const auto &entry : devices)
    {
        entry.second->m_pPeakSink->clear();
    }
}

void
VolumeMixer::addObserver
(
    std::shared_ptr<VolumeMixer::Observer> pObserver,
    bool bNotifyNow,
    PeakRate peakRate
)
{
    if (!pObserver)
    {
        logMessage(LogLevel::Info, "VolumeMixer", "Ignoring null observer registration");
        return;
    }

    m_pPeakRouter->setRate(pObserver, peakRate);

    LOCK_GUARD(m_mutex);
    detail::addUniqueObserver(m_observers, pObserver);

    if (bNotifyNow && m_dispatcher)
    {
        std::weak_ptr<VolumeMixer::Observer> weakObs = pObserver;
        std::vector<std::pair<std::string, std::weak_ptr<AudioDevice>>> devices;
        devices.reserve(m_audioDevices.size());
        for (const auto &entry : m_audioDevices)
        {
            devices.emplace_back(entry.first, entry.second);
        }

        m_dispatcher->enqueue(
            [weakObs = std::move(weakObs), devices = std::move(devices)]()
            {
                if (auto obs = weakObs.lock())
                {
                    for (const auto &entry : devices)
                    {
                        detail::invokeObserverSafely([&obs, &entry]() {
                            obs->onAudioDeviceAdded(entry.first, entry.second);
                        });
                    }
                }
            }
        );
    }
}

void
VolumeMixer::removeObserver
(
    std::shared_ptr<VolumeMixer::Observer> pObserver
)
{
    {
        LOCK_GUARD(m_mutex);
        detail::eraseObserver(m_observers, pObserver);
    }
    m_pPeakRouter->remove(pObserver);
}

void
VolumeMixer::setPeakRate
(
    const std::shared_ptr<VolumeMixer::Observer> &pObserver,
    PeakRate peakRate
)
{
    if (!pObserver)
    {
        return;
    }
    bool bRegistered = false;
    {
        LOCK_GUARD(m_mutex);
        bRegistered = std::any_of(m_observers.begin(), m_observers.end(),
            [&pObserver](const std::weak_ptr<Observer> &w) { return w.lock() == pObserver; });
    }
    if (!bRegistered)
    {
        logMessage(LogLevel::Info, "VolumeMixer", "Ignoring a peak rate for an observer that is not registered");
        return;
    }
    m_pPeakRouter->setRate(pObserver, peakRate);
}

PeakRate
VolumeMixer::activePeakRate() const
{
    return m_pPeakRouter->activeRate();
}

std::map<std::string, std::weak_ptr<AudioDevice>>
VolumeMixer::getDevices() const
{
    LOCK_GUARD(m_mutex);
    std::map<std::string, std::weak_ptr<AudioDevice>> result;
    for (const auto &entry : m_audioDevices)
    {
        result.emplace(entry.first, entry.second);
    }
    return result;
}

void
VolumeMixer::addDevice
(
    const std::string &audioDeviceId,
    std::shared_ptr<AudioDevice> pAudioDevice
)
{
    if (pAudioDevice)
    {
        pAudioDevice->m_pPeakSink->set(
            [router = m_pPeakRouter, audioDeviceId](const std::string &sessionId, float peak) {
                router->onPeak(audioDeviceId, sessionId, peak);
            },
            [router = m_pPeakRouter, audioDeviceId](const std::string &sessionId) {
                router->onSessionRemoved(audioDeviceId, sessionId);
            }
        );
    }

    LOCK_GUARD(m_mutex);
    std::weak_ptr<AudioDevice> weakDevice = pAudioDevice;
    auto &slot = m_audioDevices[audioDeviceId];
    if (slot && slot != pAudioDevice)
    {
        slot->m_pPeakSink->clear();
    }
    slot = std::move(pAudioDevice);
    detail::dispatchToObservers(
        m_dispatcher,
        detail::snapshotAndPrune(m_observers),
        [id = audioDeviceId, device = std::move(weakDevice)](Observer &obs) {
            obs.onAudioDeviceAdded(id, device);
        }
    );
}

void
VolumeMixer::removeDevice
(
    const std::string &audioDeviceId
)
{
    std::shared_ptr<AudioDevice> pRemoved;
    {
        LOCK_GUARD(m_mutex);
        auto it = m_audioDevices.find(audioDeviceId);
        if (it != m_audioDevices.end())
        {
            pRemoved = std::move(it->second);
            m_audioDevices.erase(it);
        }
    }
    if (pRemoved)
    {
        pRemoved->m_pPeakSink->clear();
        m_pPeakRouter->onDeviceRemoved(audioDeviceId);
    }

    LOCK_GUARD(m_mutex);
    detail::dispatchToObservers(
        m_dispatcher,
        detail::snapshotAndPrune(m_observers),
        [id = audioDeviceId](Observer &obs) {
            obs.onAudioDeviceRemoved(id);
        }
    );
}

#if !defined(_WIN32) && !defined(__APPLE__) && !defined(VMX_LINUX_PULSE)
std::unique_ptr<VolumeMixer>
createVolumeMixer(const VolumeMixerOptions & /*options*/)
{
    logMessage(LogLevel::Info, "VolumeMixer", "vmx::createVolumeMixer() is not implemented for this platform");
    throw std::runtime_error("vmx::createVolumeMixer() is not implemented for this platform");
}
#endif

} // namespace vmx
