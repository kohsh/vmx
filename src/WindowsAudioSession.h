/**
 * @file WindowsAudioSession.h
 * @brief Windows WASAPI implementation of AudioSession and its COM event adapter.
 * @ingroup internal_windows
 */

#pragma once

/* ==== Application Includes =============================================== */
#include "WindowsUtils.h"
#include <vmx/AudioSession.h>

/* ==== Standard Library Includes ========================================== */
#include <mutex>
#include <string>

namespace vmx
{

class WindowsAudioDevice;
class CAudioSessionEvents;

/**
 * @brief WASAPI per-application audio session wrapper implementing `AudioSession` on Windows.
 * @ingroup internal_windows
 *
 * Key architectural adaptations over WASAPI `IAudioSessionControl`:
 * - **Display-name fallback chain**: Normalizes System Sounds (`IsSystemSoundsSession() == S_OK`)
 *   to `"System Sounds"`, and when `GetDisplayName()` is empty queries `OpenProcess()` +
 *   dynamically resized `QueryFullProcessImageNameW()` + PE `FileDescription` (`Version.lib`),
 *   falling back to the executable path and finally the WASAPI session instance identifier.
 * - **Native scalar & peak control**: Uses `ISimpleAudioVolume` and `IAudioMeterInformation`
 *   directly (throttling transient `GetPeakValue()` errors per outage) and publishes
 *   `ControlCapability::Full` immediately.
 * - **Intentional WASAPI scope**: Deliberately ignores `OnChannelVolumeChanged` and
 *   `OnGroupingParamChanged` to maintain cross-platform scalar per-session parity.
 *
 * @see @ref windows_architecture
 */
class WindowsAudioSession : public AudioSession
{
public: /* Methods */
    /**
     * @brief Wraps @p pAudioSessionControl, populates initial metadata, and registers `CAudioSessionEvents`.
     * @param pAudioSessionControl WASAPI session control interface (retained via `AddRef()`).
     */
    WindowsAudioSession(IAudioSessionControl *pAudioSessionControl);

    /** @brief Returns the UTF-8 WASAPI session instance identifier. */
    std::string getId() const { return m_id; }

public: /* Virtual Methods */
    /** @brief Unregisters `CAudioSessionEvents` and releases all held COM interfaces. */
    virtual ~WindowsAudioSession();

    /** @brief Sets the session's scalar master volume via `ISimpleAudioVolume`. */
    virtual bool changeVolume(float volume) override;

    /** @brief Sets the session's mute flag via `ISimpleAudioVolume`. */
    virtual bool changeMute(bool bMute) override;

private: /* Methods */
    /** @brief Unregisters the COM callbacks registered so far; the destructor, and a constructor that throws. */
    void unregisterCallbacks() noexcept;
    void peakSample();

private: /* Members */
    std::recursive_mutex m_mutex;
    SmartComPtr<IAudioSessionControl> m_pAudioSessionControl = { nullptr, false };
    SmartComPtr<IAudioSessionEvents> m_pAudioSessionEvents = { nullptr, false };
    bool m_bAudioSessionEventsRegistered = false;
    SmartComPtr<IAudioSessionControl2> m_pAudioSessionControl2 = { nullptr, false };
    SmartComPtr<ISimpleAudioVolume> m_pSimpleAudioVolume = { nullptr, false };
    SmartComPtr<IAudioMeterInformation> m_pAudioMeterInformation = { nullptr, false };
    std::string m_id = "";
    unsigned int m_pid = 0;
    bool m_bSystemsSoundSession = false;
    bool m_bLoggedPeakFailure = false;

public: /* Friends */
    friend class WindowsAudioDevice;
    friend class CAudioSessionEvents;
};

/**
 * @brief COM `IAudioSessionEvents` adapter forwarding session property changes to `WindowsAudioSession`.
 * @ingroup internal_windows
 */
class CAudioSessionEvents : public IAudioSessionEvents
{
public: /* Methods */
    /** @brief Constructs a session event adapter bound to @p parent. */
    CAudioSessionEvents(WindowsAudioSession &parent);

    /**
     * @name COM IUnknown & IAudioSessionEvents Overrides
     * @{
     */
    virtual ULONG STDMETHODCALLTYPE AddRef() override;
    virtual ULONG STDMETHODCALLTYPE Release() override;
    virtual HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, VOID **ppvInterface) override;
    virtual HRESULT STDMETHODCALLTYPE OnDisplayNameChanged(LPCWSTR NewDisplayName, LPCGUID EventContext) override;
    virtual HRESULT STDMETHODCALLTYPE OnIconPathChanged(LPCWSTR NewIconPath, LPCGUID EventContext) override;
    virtual HRESULT STDMETHODCALLTYPE OnSimpleVolumeChanged(float NewVolume, BOOL NewMute, LPCGUID EventContext) override;
    virtual HRESULT STDMETHODCALLTYPE OnChannelVolumeChanged(DWORD ChannelCount, float NewChannelVolumeArray[], DWORD ChangedChannel, LPCGUID EventContext) override;
    virtual HRESULT STDMETHODCALLTYPE OnGroupingParamChanged(LPCGUID NewGroupingParam, LPCGUID EventContext) override;
    virtual HRESULT STDMETHODCALLTYPE OnStateChanged(AudioSessionState NewState) override;
    virtual HRESULT STDMETHODCALLTYPE OnSessionDisconnected(AudioSessionDisconnectReason DisconnectReason) override;
    /** @} */

private: /* Members */
    LONG m_ref;
    WindowsAudioSession &m_parent;
};

} // namespace vmx
