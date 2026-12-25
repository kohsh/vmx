/**
 * @file LinuxAudioDevice.h
 * @brief An output device on Linux.
 * @ingroup internal_linux
 */

#pragma once

/* ==== Application Includes =============================================== */
#include "LinuxAudioSession.h"
#include "LinuxPulseClient.h"
#include <vmx/AudioDevice.h>

/* ==== Standard Library Includes ========================================== */
#include <map>
#include <memory>
#include <mutex>
#include <string>

namespace vmx
{

/**
 * @brief A sink of the sound server, as an `AudioDevice`.
 * @ingroup internal_linux
 */
class LinuxAudioDevice : public AudioDevice
{
public: /* Methods */
    /** @brief Creates the device @p deviceId and its sessions as @p view describes them. */
    LinuxAudioDevice(std::shared_ptr<pulse::LinuxPulseClient> pClient, std::string deviceId, const pulse::DeviceView &view);

    /** @brief Takes over the server's state, adding and removing sessions. */
    void update(const pulse::DeviceView &view);
    /** @brief Ends all sessions and marks the device as gone. */
    void expire();
    /** @brief Publishes the peak of a session, or of the device if @p sessionKey is empty. */
    void setPeak(const std::string &sessionKey, float peak);

public: /* Virtual Methods */
    bool changeVolume(float volume) override;
    bool changeMute(bool bMuted) override;

private: /* Members */
    const std::shared_ptr<pulse::LinuxPulseClient> m_pClient;
    const std::string m_deviceId;
    std::mutex m_mutex; ///< Guards the map: updates and peaks come from different threads
    std::map<std::string /*sessionKey*/, std::shared_ptr<LinuxAudioSession>> m_audioSessionsMirror;
};

} // namespace vmx
