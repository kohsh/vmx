/**
 * @file LinuxAudioSession.cpp
 * @brief One app on one device, on Linux.
 * @ingroup internal_linux
 */

/* ==== Application Includes =============================================== */
#include "LinuxAudioSession.h"

/* ==== Standard Library Includes ========================================== */
#include <cmath>
#include <utility>

namespace vmx
{

LinuxAudioSession::LinuxAudioSession
(
    std::shared_ptr<pulse::LinuxPulseClient> pClient,
    std::string deviceId,
    std::string sessionKey,
    const pulse::SessionView &view
)
  : AudioSession(pulse::kReportedVolumeLimit),
    m_pClient(std::move(pClient)),
    m_deviceId(std::move(deviceId)),
    m_sessionKey(std::move(sessionKey))
{
    update(view);
}

void
LinuxAudioSession::update(const pulse::SessionView &view)
{
    updateName(view.app.name);
    updateIconPath(view.app.iconName);
    updateProcessId(view.app.processId);
    updateSystemSounds(view.app.bSystemSounds);
    updateState(view.bActive ? State::Active : State::Inactive);
    updateVolume(view.volume);
    updateMute(view.bMuted);
    updateControlCapability(view.bWritable ? ControlCapability::Full : ControlCapability::Unsupported);
}

bool
LinuxAudioSession::changeVolume(float volume)
{
    return std::isfinite(volume) && m_pClient->setSessionVolume(m_deviceId, m_sessionKey, volume);
}

bool
LinuxAudioSession::changeMute(bool bMuted)
{
    return m_pClient->setSessionMute(m_deviceId, m_sessionKey, bMuted);
}

} // namespace vmx
