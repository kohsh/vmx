/**
 * @file MockAudioDevice.h
 * @ingroup internal_impl
 * @brief Synthetic `vmx::AudioDevice` used by `vmx::mock::MockVolumeMixer`.
 */
#pragma once

/* ==== Library Includes ==================================================== */
#include <vmx/AudioDevice.h>

/* ==== Standard Library Includes =========================================== */
#include <memory>
#include <string>

namespace vmx::mock
{

class MockAudioSession;

/**
 * @brief Fully controllable fake audio device that can host mock sessions
 *        and animates its own peak meter.
 */
class MockAudioDevice final : public vmx::AudioDevice
{
  public:
    MockAudioDevice(std::string name, bool bIsDefault, float vol, bool bMuted, float maxVolume);

    bool changeVolume(float volume) override;
    bool changeMute(bool bMuted) override;

    /** @brief Attaches @p pSess to this device under session ID @p id. */
    void addMockSession(
        const std::string                &id,
        std::shared_ptr<MockAudioSession> pSess
    );

    /** @brief Publishes a new peak sample for animation phase @p phase. */
    void tickPeak(float phase);
};

} // namespace vmx::mock
