/**
 * @file MockAudioDevice.cpp
 * @brief Synthetic `vmx::AudioDevice` implementation.
 */

/* ==== Application Includes ================================================ */
#include "MockAudioDevice.h"

#include "MockAudioSession.h"

/* ==== Standard Library Includes =========================================== */
#include <algorithm>
#include <cmath>
#include <utility>

namespace vmx::mock
{

/* ==== Public Function Implementations ===================================== */

MockAudioDevice::MockAudioDevice
(
    std::string name,
    bool        bIsDefault,
    float       vol,
    bool        bMuted,
    float       maxVolume
)
    : vmx::AudioDevice(maxVolume)
{
    updateName(std::move(name));
    updateState(State::Active);
    updateDefault(bIsDefault);
    updateVolume(vol);
    updateMute(bMuted);
}

bool
MockAudioDevice::changeVolume
(
    float volume
)
{
    updateVolume(volume); // clamps to the limit
    return true;
}

bool
MockAudioDevice::changeMute
(
    bool bMuted
)
{
    updateMute(bMuted);
    return true;
}

void
MockAudioDevice::addMockSession
(
    const std::string                &id,
    std::shared_ptr<MockAudioSession> pSess
)
{
    addSession(id, std::move(pSess));
}

void
MockAudioDevice::tickPeak
(
    float phase
)
{
    const float level =
        isMuted() ? 0.0F : (0.4F + (0.5F * std::sin(phase))) * getVolume();
    updatePeakSample(std::clamp(level, 0.0F, 1.0F));
}

} // namespace vmx::mock
