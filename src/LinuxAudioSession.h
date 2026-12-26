/**
 * @file LinuxAudioSession.h
 * @brief One app on one device, on Linux.
 * @ingroup internal_linux
 */

#pragma once

/* ==== Application Includes =============================================== */
#include "LinuxPulseClient.h"
#include <vmx/AudioSession.h>

/* ==== Standard Library Includes ========================================== */
#include <memory>
#include <string>

namespace vmx
{

/**
 * @brief All streams of one app on one device, as an `AudioSession`.
 * @ingroup internal_linux
 *
 * Holds no state of its own: requests go to the server, whose answer comes back through update().
 */
class LinuxAudioSession : public AudioSession
{
public: /* Methods */
    /** @brief Creates the session @p sessionKey of the device @p deviceId as @p view describes it. */
    LinuxAudioSession(std::shared_ptr<pulse::LinuxPulseClient> pClient, std::string deviceId, std::string sessionKey, const pulse::SessionView &view);

    /** @brief Takes over the server's state. */
    void update(const pulse::SessionView &view);
    /** @brief Marks the session as ended. */
    void expire() { updateState(State::Expired); }
    /** @brief Publishes a peak. */
    void setPeak(float peak) { updatePeakSample(peak); }

public: /* Virtual Methods */
    bool changeVolume(float volume) override;
    bool changeMute(bool bMuted) override;

private: /* Members */
    const std::shared_ptr<pulse::LinuxPulseClient> m_pClient;
    const std::string m_deviceId;
    const std::string m_sessionKey;
};

} // namespace vmx
