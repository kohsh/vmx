/**
 * @file LinuxAudioDevice.cpp
 * @brief An output device on Linux.
 * @ingroup internal_linux
 */

/* ==== Application Includes =============================================== */
#include "LinuxAudioDevice.h"

/* ==== Standard Library Includes ========================================== */
#include <cmath>
#include <utility>
#include <vector>

namespace vmx
{

LinuxAudioDevice::LinuxAudioDevice
(
    std::shared_ptr<pulse::LinuxPulseClient> pClient,
    std::string deviceId,
    const pulse::DeviceView &view
)
  : AudioDevice(pulse::kReportedVolumeLimit),
    m_pClient(std::move(pClient)),
    m_deviceId(std::move(deviceId))
{
    updateState(State::Active);
    update(view);
}

void
LinuxAudioDevice::update(const pulse::DeviceView &view)
{
    updateName(view.name);
    updateIconPath(view.iconName);
    updateDefault(view.bDefault);
    updateVolume(view.volume);
    updateMute(view.bMuted);

    std::vector<std::pair<std::string, std::shared_ptr<LinuxAudioSession>>> removed;
    std::vector<std::pair<std::string, std::shared_ptr<LinuxAudioSession>>> added;
    {
        const std::lock_guard<std::mutex> lock(m_mutex);
        for (auto it = m_audioSessionsMirror.begin(); it != m_audioSessionsMirror.end();)
        {
            if (view.sessions.contains(it->first))
            {
                ++it;
                continue;
            }
            removed.emplace_back(it->first, std::move(it->second));
            it = m_audioSessionsMirror.erase(it);
        }
        for (const auto &[key, session] : view.sessions)
        {
            const auto it = m_audioSessionsMirror.find(key);
            if (it != m_audioSessionsMirror.end())
            {
                it->second->update(session);
                continue;
            }
            auto pSession = std::make_shared<LinuxAudioSession>(m_pClient, m_deviceId, key, session);
            m_audioSessionsMirror.emplace(key, pSession);
            added.emplace_back(key, std::move(pSession));
        }
    }
    for (const auto &[key, pSession] : removed)
    {
        pSession->expire();
        removeSession(key);
    }
    for (auto &[key, pSession] : added)
    {
        addSession(key, std::move(pSession));
    }
}

void
LinuxAudioDevice::expire()
{
    std::map<std::string, std::shared_ptr<LinuxAudioSession>> sessions;
    {
        const std::lock_guard<std::mutex> lock(m_mutex);
        sessions.swap(m_audioSessionsMirror);
    }
    for (const auto &[key, pSession] : sessions)
    {
        pSession->expire();
        removeSession(key);
    }
    updateDefault(false);
    updateState(State::NotPresent);
}

void
LinuxAudioDevice::setPeak(const std::string &sessionKey, float peak)
{
    if (sessionKey.empty())
    {
        updatePeakSample(peak);
        return;
    }
    std::shared_ptr<LinuxAudioSession> pSession;
    {
        const std::lock_guard<std::mutex> lock(m_mutex);
        const auto it = m_audioSessionsMirror.find(sessionKey);
        if (it != m_audioSessionsMirror.end())
        {
            pSession = it->second;
        }
    }
    if (pSession)
    {
        pSession->setPeak(peak);
    }
}

bool
LinuxAudioDevice::changeVolume(float volume)
{
    return std::isfinite(volume) && m_pClient->setDeviceVolume(m_deviceId, volume);
}

bool
LinuxAudioDevice::changeMute(bool bMuted)
{
    return m_pClient->setDeviceMute(m_deviceId, bMuted);
}

} // namespace vmx
