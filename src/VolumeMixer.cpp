/* ==== Application Includes =============================================== */
#include <vmx/VolumeMixer.h>
#include <vmx/Log.h>
#include "NotificationDispatcher.h"
#include "ObserverUtils.h"

/* ==== Standard Library Includes ========================================== */
#include <stdexcept>
#include <utility>
#include <vector>

/* ==== Macros ============================================================= */
#define LOCK_GUARD(mutex_var) const std::lock_guard<decltype(mutex_var)> lock(mutex_var)

namespace vmx
{

/* ==== VolumeMixer Methods ================================================ */
VolumeMixer::VolumeMixer()
  : m_dispatcher(NotificationDispatcher::acquire())
{
}

VolumeMixer::~VolumeMixer() = default;

void
VolumeMixer::addObserver
(
    std::shared_ptr<VolumeMixer::Observer> pObserver,
    bool bNotifyNow
)
{
    if (!pObserver)
    {
        logMessage(LogLevel::Info, "VolumeMixer", "Ignoring null observer registration");
        return;
    }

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
                        obs->onAudioDeviceAdded(entry.first, entry.second);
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
    LOCK_GUARD(m_mutex);
    detail::eraseObserver(m_observers, pObserver);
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
    LOCK_GUARD(m_mutex);
    std::weak_ptr<AudioDevice> weakDevice = pAudioDevice;
    m_audioDevices[audioDeviceId] = std::move(pAudioDevice);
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
    LOCK_GUARD(m_mutex);
    m_audioDevices.erase(audioDeviceId);
    detail::dispatchToObservers(
        m_dispatcher,
        detail::snapshotAndPrune(m_observers),
        [id = audioDeviceId](Observer &obs) {
            obs.onAudioDeviceRemoved(id);
        }
    );
}

#if !defined(_WIN32) && !defined(__APPLE__)
std::unique_ptr<VolumeMixer>
createVolumeMixer()
{
    logMessage(LogLevel::Info, "VolumeMixer", "vmx::createVolumeMixer() is not implemented for this platform");
    throw std::runtime_error("vmx::createVolumeMixer() is not implemented for this platform");
}
#endif

} // namespace vmx
