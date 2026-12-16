/**
 * @file FakeAudioSession.h
 * @brief Deterministic in-memory `vmx::AudioSession` for unit tests.
 * @ingroup mock_api
 */

#pragma once

/* ==== VMX Includes ======================================================= */
#include <vmx/AudioSession.h>

/* ==== Standard Library Includes ========================================== */
#include <atomic>
#include <cstdint>
#include <string>
#include <utility>

namespace vmx::mock
{


/**
 * @ingroup mock_api
 * @brief Deterministic in-memory session for unit tests.
 *
 * Starts active with the given name, process ID, volume, mute and control
 * capability. `changeVolume()` and `changeMute()` apply at once unless
 * `setFailBackend(true)`; the `emit*()` methods publish a change as if the
 * platform had reported it.
 */
class FakeAudioSession final : public vmx::AudioSession
{
  public:
    FakeAudioSession(
        std::string       name,
        uint32_t          pid,
        float             volume     = 1.0F,
        bool              bMuted     = false,
        ControlCapability capability = ControlCapability::Full
    )
    {
        updateName(std::move(name));
        updateProcessId(pid);
        updateState(State::Active);
        updateVolume(volume);
        updateMute(bMuted);
        updateControlCapability(capability);
    }

    bool changeVolume(
        float volume
    ) override
    {
        if (m_bFailBackend.load(std::memory_order_acquire))
        {
            return false;
        }
        updateVolume(volume);
        return true;
    }

    bool changeMute(
        bool bMuted
    ) override
    {
        if (m_bFailBackend.load(std::memory_order_acquire))
        {
            return false;
        }
        updateMute(bMuted);
        return true;
    }

    void setFailBackend(
        bool bFail
    )
    {
        m_bFailBackend.store(bFail, std::memory_order_release);
    }

    void emitName(
        std::string name
    )
    {
        updateName(std::move(name));
    }

    void emitIconPath(
        std::string iconPath
    )
    {
        updateIconPath(std::move(iconPath));
    }

    void emitSystemSounds(
        bool bSystemSounds
    )
    {
        updateSystemSounds(bSystemSounds);
    }

    void emitState(
        State state
    )
    {
        updateState(state);
    }

    void emitVolume(
        float volume
    )
    {
        updateVolume(volume);
    }

    void emitMute(
        bool bMuted
    )
    {
        updateMute(bMuted);
    }

    void emitPeak(
        float peak
    )
    {
        updatePeakSample(peak);
    }

    void emitControlCapability(
        ControlCapability cap
    )
    {
        updateControlCapability(cap);
    }

  private:
    std::atomic<bool> m_bFailBackend{false};
};

} // namespace vmx::mock
