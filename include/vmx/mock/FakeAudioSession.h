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
    /** @brief Constructs an active fake session with initial name, PID, volume, mute, control capability, and highest volume. */
    FakeAudioSession(
        std::string       name,
        uint32_t          pid,
        float             volume     = 1.0F,
        bool              bMuted     = false,
        ControlCapability capability = ControlCapability::Full,
        float             volumeLimit = 1.0F
    )
        : vmx::AudioSession(volumeLimit)
    {
        updateName(std::move(name));
        updateProcessId(pid);
        updateState(State::Active);
        updateVolume(volume);
        updateMute(bMuted);
        updateControlCapability(capability);
    }

    /** @brief Applies @p volume immediately unless setFailBackend(true) is set. */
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

    /** @brief Applies @p bMuted immediately unless setFailBackend(true) is set. */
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

    /** @brief Configures whether changeVolume() and changeMute() refuse changes and return false. */
    void setFailBackend(
        bool bFail
    )
    {
        m_bFailBackend.store(bFail, std::memory_order_release);
    }

    /** @brief Publishes a display name change to observers. */
    void emitName(
        std::string name
    )
    {
        updateName(std::move(name));
    }

    /** @brief Publishes an icon path change to observers. */
    void emitIconPath(
        std::string iconPath
    )
    {
        updateIconPath(std::move(iconPath));
    }

    /** @brief Updates whether this fake session represents OS system sounds. */
    void emitSystemSounds(
        bool bSystemSounds
    )
    {
        updateSystemSounds(bSystemSounds);
    }

    /** @brief Publishes a playback state change to observers. */
    void emitState(
        State state
    )
    {
        updateState(state);
    }

    /** @brief Publishes a session volume change to observers. */
    void emitVolume(
        float volume
    )
    {
        updateVolume(volume);
    }

    /** @brief Publishes a session mute state change to observers. */
    void emitMute(
        bool bMuted
    )
    {
        updateMute(bMuted);
    }

    /** @brief Publishes a session peak sample through the owning device and mixer's PeakRouter. */
    void emitPeak(
        float peak
    )
    {
        updatePeakSample(peak);
    }

    /** @brief Publishes a control capability change to observers. */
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
