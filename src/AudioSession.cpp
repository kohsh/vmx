/* ==== Application Includes =============================================== */
#include <vmx/AudioSession.h>
#include <vmx/Log.h>
#include "NotificationDispatcher.h"
#include "ObserverUtils.h"
#include "PeakSink.h"

/* ==== Standard Library Includes ========================================== */
#include <utility>

/* ==== Macros ============================================================= */
#define LOCK_GUARD(mutex_var) const std::lock_guard<decltype(mutex_var)> lock(mutex_var)

namespace vmx
{

/* ==== AudioSession Methods =============================================== */
AudioSession::AudioSession(float volumeLimit)
  : m_dispatcher(NotificationDispatcher::acquire()),
    m_pPeakSink(std::make_shared<detail::PeakSink>()),
    m_volumeLimit(volumeLimit)
{
}

AudioSession::~AudioSession() = default;

void
AudioSession::addObserver
(
    std::shared_ptr<AudioSession::Observer> pObserver,
    bool bNotifyNow
)
{
    if (!pObserver)
    {
        logMessage(LogLevel::Info, "AudioSession", "Ignoring null observer registration");
        return;
    }

    LOCK_GUARD(m_mutex);
    detail::addUniqueObserver(m_observers, pObserver);

    if (bNotifyNow && m_dispatcher)
    {
        std::weak_ptr<AudioSession::Observer> weakObs = pObserver;
        std::string name = m_name;
        std::string iconPath = m_iconPath;
        State state = m_state;
        float volume = m_volume;
        bool bMuted = m_bMuted;
        ControlCapability capability = m_controlCapability;

        m_dispatcher->enqueue(
            [weakObs = std::move(weakObs),
             name = std::move(name),
             iconPath = std::move(iconPath),
             state,
             volume,
             bMuted,
             capability]()
            {
                if (auto obs = weakObs.lock())
                {
                    detail::invokeObserverSafely([&]() { obs->onNameChange(name); });
                    detail::invokeObserverSafely([&]() { obs->onIconPathChange(iconPath); });
                    detail::invokeObserverSafely([&]() { obs->onStateChange(state); });
                    detail::invokeObserverSafely([&]() { obs->onVolumeChange(volume); });
                    detail::invokeObserverSafely([&]() { obs->onMuteChange(bMuted); });
                    detail::invokeObserverSafely([&]() { obs->onControlCapabilityChange(capability); });
                }
            }
        );
    }
}

void
AudioSession::removeObserver
(
    std::shared_ptr<AudioSession::Observer> pObserver
)
{
    LOCK_GUARD(m_mutex);
    detail::eraseObserver(m_observers, pObserver);
}

std::string
AudioSession::getName() const
{
    LOCK_GUARD(m_mutex);
    return m_name;
}

std::string
AudioSession::getIconPath() const
{
    LOCK_GUARD(m_mutex);
    return m_iconPath;
}

AudioSession::State
AudioSession::getState() const
{
    LOCK_GUARD(m_mutex);
    return m_state;
}

float
AudioSession::getVolume() const
{
    LOCK_GUARD(m_mutex);
    return m_volume;
}

bool
AudioSession::isMuted() const
{
    LOCK_GUARD(m_mutex);
    return m_bMuted;
}

float
AudioSession::getPeak() const
{
    LOCK_GUARD(m_mutex);
    return m_peak;
}

uint32_t
AudioSession::getProcessId() const
{
    LOCK_GUARD(m_mutex);
    return m_processId;
}

bool
AudioSession::isSystemSounds() const
{
    LOCK_GUARD(m_mutex);
    return m_bSystemSounds;
}

AudioSession::ControlCapability
AudioSession::getControlCapability() const
{
    LOCK_GUARD(m_mutex);
    return m_controlCapability;
}

bool
AudioSession::canControlVolume() const
{
    return getControlCapability() == ControlCapability::Full;
}

void
AudioSession::updateName(std::string name)
{
    detail::updateFieldAndNotify(m_mutex, m_name, std::move(name), m_dispatcher, m_observers, &Observer::onNameChange);
}

void
AudioSession::updateIconPath(std::string iconPath)
{
    detail::updateFieldAndNotify(m_mutex, m_iconPath, std::move(iconPath), m_dispatcher, m_observers, &Observer::onIconPathChange);
}

void
AudioSession::updateState(AudioSession::State state)
{
    detail::updateFieldAndNotify(m_mutex, m_state, state, m_dispatcher, m_observers, &Observer::onStateChange);
}

void
AudioSession::updateVolume(float volume)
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
AudioSession::updateMute(bool bMuted)
{
    detail::updateFieldAndNotify(m_mutex, m_bMuted, bMuted, m_dispatcher, m_observers, &Observer::onMuteChange);
}

void
AudioSession::updatePeakSample(float peak)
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
AudioSession::updateProcessId(uint32_t processId)
{
    LOCK_GUARD(m_mutex);
    m_processId = processId;
}

void
AudioSession::updateSystemSounds(bool bSystemSounds)
{
    LOCK_GUARD(m_mutex);
    m_bSystemSounds = bSystemSounds;
}

void
AudioSession::updateControlCapability(ControlCapability capability)
{
    detail::updateFieldAndNotify(
        m_mutex,
        m_controlCapability,
        capability,
        m_dispatcher,
        m_observers,
        &Observer::onControlCapabilityChange
    );
}

} // namespace vmx
