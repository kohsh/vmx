/**
 * @file FakeAudioDevice.h
 * @brief Deterministic in-memory `vmx::AudioDevice` for unit tests.
 * @ingroup mock_api
 */

#pragma once

/* ==== VMX Includes ======================================================= */
#include <vmx/AudioDevice.h>
#include <vmx/mock/FakeAudioSession.h>

/* ==== Standard Library Includes ========================================== */
#include <atomic>
#include <memory>
#include <string>
#include <utility>

namespace vmx::mock
{

/**
 * @ingroup mock_api
 * @brief Deterministic in-memory device for unit tests.
 *
 * Starts active with the given name, default flag, volume and mute.
 * `changeVolume()` and `changeMute()` apply at once unless
 * `setFailBackend(true)`; the `emit*()` methods publish a change as if the
 * platform had reported it, and `addFakeSession()` / `removeFakeSession()`
 * add and remove sessions.
 */
class FakeAudioDevice final : public vmx::AudioDevice
{
  public:
    /** @brief Constructs an active fake device with initial name, default flag, volume, mute, and highest volume. */
    explicit FakeAudioDevice(
        std::string name,
        bool        bIsDefault = false,
        float       volume     = 0.8F,
        bool        bMuted     = false,
        float       volumeLimit = 1.0F
    )
        : vmx::AudioDevice(volumeLimit)
    {
        updateName(std::move(name));
        updateState(State::Active);
        updateDefault(bIsDefault);
        updateVolume(volume);
        updateMute(bMuted);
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

    /** @brief Publishes a device availability state change to observers. */
    void emitState(
        State state
    )
    {
        updateState(state);
    }

    /** @brief Publishes a default-device flag change to observers. */
    void emitDefault(
        bool bIsDefault
    )
    {
        updateDefault(bIsDefault);
    }

    /** @brief Publishes a master volume change to observers. */
    void emitVolume(
        float volume
    )
    {
        updateVolume(volume);
    }

    /** @brief Publishes a master mute state change to observers. */
    void emitMute(
        bool bMuted
    )
    {
        updateMute(bMuted);
    }

    /** @brief Publishes a device peak sample through the owning mixer's PeakRouter. */
    void emitPeak(
        float peak
    )
    {
        updatePeakSample(peak);
    }

    /** @brief Attaches @p pSession under @p sessionId and notifies device observers. */
    void addFakeSession(
        const std::string                &sessionId,
        std::shared_ptr<FakeAudioSession> pSession
    )
    {
        addSession(sessionId, std::move(pSession));
    }

    /** @brief Removes the session identified by @p sessionId and notifies device observers. */
    void removeFakeSession(
        const std::string &sessionId
    )
    {
        removeSession(sessionId);
    }

  private:
    std::atomic<bool> m_bFailBackend{false};
};

} // namespace vmx::mock
