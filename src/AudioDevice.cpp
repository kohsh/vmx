/* ==== Application Includes =============================================== */
#include <vmx/AudioDevice.h>
#include <vmx/Log.h>
#include "NotificationDispatcher.h"
#include "ObserverUtils.h"
#include "PeakSink.h"

/* ==== Standard Library Includes ========================================== */
#include <utility>
#include <vector>

/* ==== Macros ============================================================= */
#define LOCK_GUARD(mutex_var) const std::lock_guard<decltype(mutex_var)> lock(mutex_var)

namespace vmx
{

/* ==== AudioDevice Methods ================================================ */
AudioDevice::AudioDevice(float volumeLimit)
  : m_dispatcher(NotificationDispatcher::acquire()),
    m_pPeakSink(std::make_shared<detail::PeakSink>()),
    m_volumeLimit(volumeLimit)
{
}

AudioDevice::~AudioDevice() = default;

void
AudioDevice::addObserver
(
    std::shared_ptr<AudioDevice::Observer> pObserver,
    bool bNotifyNow
)
{
    if (!pObserver)
    {
        logMessage(LogLevel::Info, "AudioDevice", "Ignoring null observer registration");
        return;
    }

    LOCK_GUARD(m_mutex);
    detail::addUniqueObserver(m_observers, pObserver);

    if (bNotifyNow && m_dispatcher)
    {
        std::weak_ptr<AudioDevice::Observer> weakObs = pObserver;
        std::string name = m_name;
        std::string iconPath = m_iconPath;
        State state = m_state;
        bool bIsDefaultDevice = m_bIsDefaultDevice;
        float volume = m_volume;
        bool bMuted = m_bMuted;
        std::vector<std::pair<std::string, std::weak_ptr<AudioSession>>> sessions;
        sessions.reserve(m_audioSessions.size());
        for (const auto &entry : m_audioSessions)
        {
            sessions.emplace_back(entry.first, entry.second);
        }

        m_dispatcher->enqueue(
            [weakObs = std::move(weakObs),
             name = std::move(name),
             iconPath = std::move(iconPath),
             state,
             bIsDefaultDevice,
             volume,
             bMuted,
             sessions = std::move(sessions)]()
            {
                if (auto obs = weakObs.lock())
                {
                    detail::invokeObserverSafely([&]() { obs->onNameChange(name); });
                    detail::invokeObserverSafely([&]() { obs->onIconPathChange(iconPath); });
                    detail::invokeObserverSafely([&]() { obs->onStateChange(state); });
                    detail::invokeObserverSafely([&]() { obs->onDefaultChange(bIsDefaultDevice); });
                    detail::invokeObserverSafely([&]() { obs->onVolumeChange(volume); });
                    detail::invokeObserverSafely([&]() { obs->onMuteChange(bMuted); });

                    for (const auto &entry : sessions)
                    {
                        detail::invokeObserverSafely([&]() {
                            obs->onAudioSessionAdded(entry.first, entry.second);
                        });
                    }
                }
            }
        );
    }
}

void
AudioDevice::removeObserver
(
    std::shared_ptr<AudioDevice::Observer> pObserver
)
{
    LOCK_GUARD(m_mutex);
    detail::eraseObserver(m_observers, pObserver);
}

std::string
AudioDevice::getName() const
{
    LOCK_GUARD(m_mutex);
    return m_name;
}

std::string
AudioDevice::getIconPath() const
{
    LOCK_GUARD(m_mutex);
    return m_iconPath;
}

AudioDevice::State
AudioDevice::getState() const
{
    LOCK_GUARD(m_mutex);
    return m_state;
}

bool
AudioDevice::isDefault() const
{
    LOCK_GUARD(m_mutex);
    return m_bIsDefaultDevice;
}

float
AudioDevice::getVolume() const
{
    LOCK_GUARD(m_mutex);
    return m_volume;
}

bool
AudioDevice::isMuted() const
{
    LOCK_GUARD(m_mutex);
    return m_bMuted;
}

float
AudioDevice::getPeak() const
{
    LOCK_GUARD(m_mutex);
    return m_peak;
}

std::map<std::string, std::weak_ptr<AudioSession>>
AudioDevice::getSessions() const
{
    LOCK_GUARD(m_mutex);
    std::map<std::string, std::weak_ptr<AudioSession>> result;
    for (const auto &entry : m_audioSessions)
    {
        result.emplace(entry.first, entry.second);
    }
    return result;
}

void
AudioDevice::updateName(std::string name)
{
    detail::updateFieldAndNotify(m_mutex, m_name, std::move(name), m_dispatcher, m_observers, &Observer::onNameChange);
}

void
AudioDevice::updateIconPath(std::string iconPath)
{
    detail::updateFieldAndNotify(m_mutex, m_iconPath, std::move(iconPath), m_dispatcher, m_observers, &Observer::onIconPathChange);
}

void
AudioDevice::updateState(State state)
{
    detail::updateFieldAndNotify(m_mutex, m_state, state, m_dispatcher, m_observers, &Observer::onStateChange);
}

void
AudioDevice::updateDefault(bool bIsDefaultDevice)
{
    detail::updateFieldAndNotify(m_mutex, m_bIsDefaultDevice, bIsDefaultDevice, m_dispatcher, m_observers, &Observer::onDefaultChange);
}

void
AudioDevice::updateVolume(float volume)
{
    const auto sanitized = detail::sanitizeVolume(volume, m_volumeLimit);
    if (!sanitized)
    {
        return;
    }
    detail::updateFieldAndNotify(
        m_mutex,
        m_volume,
        *sanitized,
        [](float a, float b) { return detail::floatNearlyEqual(a, b); },
        m_dispatcher,
        m_observers,
        &Observer::onVolumeChange
    );
}

void
AudioDevice::updateMute(bool bMuted)
{
    detail::updateFieldAndNotify(m_mutex, m_bMuted, bMuted, m_dispatcher, m_observers, &Observer::onMuteChange);
}

void
AudioDevice::updatePeakSample(float peak)
{
    const auto sanitized = detail::sanitizePeak(peak);
    if (!sanitized)
    {
        return;
    }
    {
        LOCK_GUARD(m_mutex);
        m_peak = *sanitized;
    }
    m_pPeakSink->emit(std::string(), *sanitized);
}

void
AudioDevice::addSession
(
    const std::string &audioSessionId,
    std::shared_ptr<AudioSession> pAudioSession
)
{
    if (pAudioSession)
    {
        // The session's peaks reach this device's mixer through this device's sink,
        // which outlives the device for as long as the session holds it.
        pAudioSession->m_pPeakSink->set(
            [sink = m_pPeakSink, audioSessionId](const std::string &, float peak) {
                sink->emit(audioSessionId, peak);
            }
        );
    }

    LOCK_GUARD(m_mutex);
    std::weak_ptr<AudioSession> weakSession = pAudioSession;
    auto &slot = m_audioSessions[audioSessionId];
    if (slot && slot != pAudioSession)
    {
        slot->m_pPeakSink->clear();
    }
    slot = std::move(pAudioSession);
    detail::dispatchToObservers(
        m_dispatcher,
        detail::snapshotAndPrune(m_observers),
        [id = audioSessionId, session = std::move(weakSession)](Observer &obs) {
            obs.onAudioSessionAdded(id, session);
        }
    );
}

void
AudioDevice::removeSession
(
    const std::string &audioSessionId
)
{
    std::shared_ptr<AudioSession> pRemoved;
    {
        LOCK_GUARD(m_mutex);
        auto it = m_audioSessions.find(audioSessionId);
        if (it != m_audioSessions.end())
        {
            pRemoved = std::move(it->second);
            m_audioSessions.erase(it);
        }
    }
    if (pRemoved)
    {
        pRemoved->m_pPeakSink->clear();
        m_pPeakSink->sessionRemoved(audioSessionId);
    }

    LOCK_GUARD(m_mutex);
    detail::dispatchToObservers(
        m_dispatcher,
        detail::snapshotAndPrune(m_observers),
        [id = audioSessionId](Observer &obs) {
            obs.onAudioSessionRemoved(id);
        }
    );
}

} // namespace vmx
