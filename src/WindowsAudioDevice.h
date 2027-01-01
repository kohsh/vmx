/**
 * @file WindowsAudioDevice.h
 * @brief Windows WASAPI implementation of AudioDevice and its COM event adapters.
 * @ingroup internal_windows
 */

#pragma once

/* ==== Application Includes =============================================== */
#include "WindowsAudioSession.h"
#include "WindowsUtils.h"
#include <vmx/AudioDevice.h>

/* ==== Standard Library Includes ========================================== */
#include <map>
#include <memory>
#include <mutex>
#include <string>

namespace vmx
{

class WindowsVolumeMixer;
class CMMNotificationClient;
class CAudioSessionLifetimeObserver;
class CAudioSessionNotification;
class CAudioEndpointVolumeCallback;

/**
 * @brief WASAPI render endpoint wrapper implementing `AudioDevice` on Windows.
 * @ingroup internal_windows
 *
 * Key architectural adaptations over WASAPI session and endpoint APIs:
 * - **Split COM event sinks**: Pairs each session with both `WindowsAudioSession`'s
 *   `CAudioSessionEvents` (for property updates) and a dedicated `CAudioSessionLifetimeObserver`
 *   owned by the device (watching `AudioSessionStateExpired`).
 * - **Two-phase dormant deferred teardown**: Calling `UnregisterAudioSessionNotification()`
 *   synchronously inside `IAudioSessionEvents::OnStateChanged()` deadlocks WASAPI, and
 *   immediate cross-thread destruction races with callback unwind. `killSession()` runs on
 *   `QueuedWorkThread<std::string>` (`std::jthread`) to (1) sweep previously dormant observers,
 *   (2) destroy the expiring `WindowsAudioSession`, and (3) mark the current lifetime observer
 *   dormant for the next sweep or device teardown.
 * - **Destruction order invariant**: `m_queuedWorkThread` is declared last so `~WindowsAudioDevice()`
 *   stops and joins the worker before releasing `m_audioSessionsMirror`,
 *   `m_audioSessionLifetimeObservers`, or COM interfaces.
 *
 * @see @ref windows_architecture
 */
class WindowsAudioDevice : public AudioDevice
{
public: /* Methods */
    /**
     * @brief Wraps an `IMMDevice`, reads initial properties/sessions, and registers COM callbacks.
     *
     * @param pMMDevice      WASAPI render endpoint interface (retained via `AddRef()`).
     * @param bDefaultDevice Whether this endpoint is currently the system default console render device.
     */
    WindowsAudioDevice(IMMDevice *pMMDevice, bool bDefaultDevice);

    /** @brief Returns the UTF-8 Windows endpoint identifier string. */
    std::string getId() const { return m_id; }

public: /* Virtual Methods */
    /** @brief Unregisters COM callbacks, drains deferred teardown work, and releases sessions. */
    virtual ~WindowsAudioDevice();

    /** @brief Sets the endpoint's scalar master volume via `IAudioEndpointVolume`. */
    virtual bool changeVolume(float volume) override;

    /** @brief Sets the endpoint's master mute state via `IAudioEndpointVolume`. */
    virtual bool changeMute(bool bMute) override;

private: /* Methods */
    /** @brief Unregisters the COM callbacks registered so far; the destructor, and a constructor that throws. */
    void unregisterCallbacks() noexcept;
    void markSessionForDeletion(const std::string &audioSessionId);
    void killSession(const std::string &sessionId);
    void peakSample();

private: /* Members */
    std::recursive_mutex m_mutex;
    SmartComPtr<IMMDevice> m_pMMDevice = { nullptr, false };
    SmartComPtr<IPropertyStore> m_pPropertyStore = { nullptr, false };
    SmartComPtr<IAudioSessionManager2> m_pAudioSessionManager2 = { nullptr, false };
    SmartComPtr<IAudioSessionNotification> m_pAudioSessionNotification = { nullptr, false };
    bool m_bAudioSessionNotificationRegistered = false;
    SmartComPtr<IAudioSessionEnumerator> m_pAudioSessionEnumerator = { nullptr, false };
    SmartComPtr<IAudioEndpointVolume> m_pAudioEndpointVolume = { nullptr, false };
    SmartComPtr<IAudioMeterInformation> m_pAudioMeterInformation = { nullptr, false };
    SmartComPtr<IAudioEndpointVolumeCallback> m_pAudioEndpointVolumeCallback = { nullptr, false };
    bool m_bAudioEndpointVolumeCallbackRegistered = false;
    std::map<std::string /* AudioSessionId */, SmartComPtr<CAudioSessionLifetimeObserver>> m_audioSessionLifetimeObservers;
    std::map<std::string /* AudioSessionId */, std::shared_ptr<WindowsAudioSession>> m_audioSessionsMirror;
    std::string m_id = "";
    QueuedWorkThread<std::string> m_queuedWorkThread;

public: /* Friends */
    friend class WindowsVolumeMixer;
    friend class CMMNotificationClient;
    friend class CAudioSessionNotification;
    friend class CAudioEndpointVolumeCallback;
    friend class CAudioSessionLifetimeObserver;
};

/**
 * @brief COM `IAudioSessionEvents` observer monitoring `AudioSessionStateExpired` for teardown.
 * @ingroup internal_windows
 */
class CAudioSessionLifetimeObserver : public IAudioSessionEvents
{
public: /* Methods */
    /** @brief Registers for lifecycle events on @p pAudioSessionControl for @p audioSessionId. */
    CAudioSessionLifetimeObserver(WindowsAudioDevice &parent, const std::string &audioSessionId, IAudioSessionControl *pAudioSessionControl);

    /** @brief Unregisters from `IAudioSessionControl` on destruction. */
    virtual ~CAudioSessionLifetimeObserver();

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

    /** @brief Marks the observed session as eligible for deferred teardown. */
    void markForDeletion();

    /** @brief Returns true if the session has been marked for deferred teardown. */
    bool isReadyForDeletion() const;

private: /* Members */
    LONG m_ref;
    WindowsAudioDevice &m_parent;
    std::string m_id;
    SmartComPtr<IAudioSessionControl> m_pAudioSessionControl = { nullptr, false };
    bool m_bReadyForDeletion;
};

/**
 * @brief COM `IAudioSessionNotification` adapter notifying `WindowsAudioDevice` of newly created sessions.
 * @ingroup internal_windows
 */
class CAudioSessionNotification : public IAudioSessionNotification
{
public: /* Methods */
    /** @brief Constructs a session-creation listener bound to @p parent. */
    CAudioSessionNotification(WindowsAudioDevice &parent);

    /**
     * @name COM IUnknown & IAudioSessionNotification Overrides
     * @{
     */
    virtual ULONG STDMETHODCALLTYPE AddRef() override;
    virtual ULONG STDMETHODCALLTYPE Release() override;
    virtual HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, VOID **ppvInterface) override;
    virtual HRESULT STDMETHODCALLTYPE OnSessionCreated(IAudioSessionControl *NewSession) override;
    /** @} */

private: /* Members */
    LONG m_ref;
    WindowsAudioDevice &m_parent;
};

/**
 * @brief COM `IAudioEndpointVolumeCallback` adapter forwarding master volume/mute changes to `WindowsAudioDevice`.
 * @ingroup internal_windows
 */
class CAudioEndpointVolumeCallback : public IAudioEndpointVolumeCallback
{
public: /* Methods */
    /** @brief Constructs an endpoint volume callback bound to @p parent. */
    CAudioEndpointVolumeCallback(WindowsAudioDevice &parent);

    /**
     * @name COM IUnknown & IAudioEndpointVolumeCallback Overrides
     * @{
     */
    virtual ULONG STDMETHODCALLTYPE AddRef() override;
    virtual ULONG STDMETHODCALLTYPE Release() override;
    virtual HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, VOID **ppvInterface) override;
    virtual HRESULT STDMETHODCALLTYPE OnNotify(PAUDIO_VOLUME_NOTIFICATION_DATA pNotify) override;
    /** @} */

private: /* Members */
    LONG m_ref;
    WindowsAudioDevice &m_parent;
};

} // namespace vmx
