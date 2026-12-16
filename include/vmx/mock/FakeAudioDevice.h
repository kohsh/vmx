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
    explicit FakeAudioDevice(
        std::string name,
        bool        bIsDefault = false,
        float       volume     = 0.8F,
        bool        bMuted     = false
    )
    {
        updateName(std::move(name));
        updateState(State::Active);
        updateDefault(bIsDefault);
        updateVolume(volume);
        updateMute(bMuted);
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

    void emitState(
        State state
    )
    {
        updateState(state);
    }

    void emitDefault(
        bool bIsDefault
    )
    {
        updateDefault(bIsDefault);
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

    void addFakeSession(
        const std::string                &sessionId,
        std::shared_ptr<FakeAudioSession> pSession
    )
    {
        addSession(sessionId, std::move(pSession));
    }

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
