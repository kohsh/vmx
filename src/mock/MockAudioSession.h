/**
 * @file MockAudioSession.h
 * @ingroup internal_impl
 * @brief Synthetic `vmx::AudioSession` used by `vmx::mock::MockVolumeMixer`.
 */
#pragma once

/* ==== Library Includes ==================================================== */
#include <vmx/AudioSession.h>

/* ==== Standard Library Includes =========================================== */
#include <cstdint>
#include <string>

namespace vmx::mock
{

/**
 * @brief Fully controllable fake audio session whose peak meter follows a
 *        sine wave scaled by its volume.
 */
class MockAudioSession final : public vmx::AudioSession
{
  public:
    MockAudioSession(std::string name, uint32_t pid, float vol, bool bMuted, float maxVolume);

    bool changeVolume(float volume) override;
    bool changeMute(bool bMuted) override;

    /** @brief Publishes a new peak sample for animation phase @p phase. */
    void tickPeak(float phase);
};

} // namespace vmx::mock
