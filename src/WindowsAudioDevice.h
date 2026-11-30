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

class WindowsAudioDevice : public AudioDevice
{
public: /* Methods */
    WindowsAudioDevice(IMMDevice *pMMDevice, bool bDefaultDevice);
    std::string getId() const { return m_id; }

public: /* Virtual Methods */
    virtual ~WindowsAudioDevice();
    virtual void changeVolume(float volume) override;
    virtual void changeMute(bool bMute) override;

private: /* Methods */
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

class CAudioSessionLifetimeObserver : public IAudioSessionEvents
{
public: /* Methods */
    CAudioSessionLifetimeObserver(WindowsAudioDevice &parent, const std::string &audioSessionId, IAudioSessionControl *pAudioSessionControl);
    virtual ~CAudioSessionLifetimeObserver();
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
    void markForDeletion();
    bool isReadyForDeletion() const;

private: /* Members */
    LONG m_ref;
    WindowsAudioDevice &m_parent;
    std::string m_id;
    SmartComPtr<IAudioSessionControl> m_pAudioSessionControl = { nullptr, false };
    bool m_bReadyForDeletion;
};

class CAudioSessionNotification : public IAudioSessionNotification
{
public: /* Methods */
    CAudioSessionNotification(WindowsAudioDevice &parent);
    virtual ULONG STDMETHODCALLTYPE AddRef() override;
    virtual ULONG STDMETHODCALLTYPE Release() override;
    virtual HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, VOID **ppvInterface) override;
    virtual HRESULT STDMETHODCALLTYPE OnSessionCreated(IAudioSessionControl *NewSession) override;

private: /* Members */
    LONG m_ref;
    WindowsAudioDevice &m_parent;
};

class CAudioEndpointVolumeCallback : public IAudioEndpointVolumeCallback
{
public: /* Methods */
    CAudioEndpointVolumeCallback(WindowsAudioDevice &parent);
    virtual ULONG STDMETHODCALLTYPE AddRef() override;
    virtual ULONG STDMETHODCALLTYPE Release() override;
    virtual HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, VOID **ppvInterface) override;
    virtual HRESULT STDMETHODCALLTYPE OnNotify(PAUDIO_VOLUME_NOTIFICATION_DATA pNotify) override;

private: /* Members */
    LONG m_ref;
    WindowsAudioDevice &m_parent;
};

} // namespace vmx
