/**
 * @file MockAudioSession.cpp
 * @brief Synthetic `vmx::AudioSession` implementation.
 */

/* ==== Application Includes ================================================ */
#include "MockAudioSession.h"

/* ==== Standard Library Includes =========================================== */
#include <algorithm>
#include <cmath>
#include <utility>

namespace vmx::mock
{

/* ==== Public Function Implementations ===================================== */

MockAudioSession::MockAudioSession
(
    std::string name,
    uint32_t    pid,
    float       vol,
    bool        bMuted,
    float       maxVolume
)
    : vmx::AudioSession(maxVolume)
{
    updateName(std::move(name));
    updateProcessId(pid);
    updateState(State::Active);
    updateVolume(vol);
    updateMute(bMuted);
    updateControlCapability(ControlCapability::Full);
}

bool
MockAudioSession::changeVolume
(
    float volume
)
{
    updateVolume(volume); // clamps to the limit
    return true;
}

bool
MockAudioSession::changeMute
(
    bool bMuted
)
{
    updateMute(bMuted);
    return true;
}

void
MockAudioSession::tickPeak
(
    float phase
)
{
    const float level =
        isMuted() ? 0.0F : (0.5F + (0.45F * std::sin(phase))) * getVolume();
    updatePeakSample(std::clamp(level, 0.0F, 1.0F));
}

} // namespace vmx::mock
