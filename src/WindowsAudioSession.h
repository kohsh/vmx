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

class WindowsAudioSession : public AudioSession
{
public: /* Methods */
    WindowsAudioSession(IAudioSessionControl *pAudioSessionControl);
    std::string getId() const { return m_id; }

public: /* Virtual Methods */
    virtual ~WindowsAudioSession();
    virtual bool changeVolume(float volume) override;
    virtual bool changeMute(bool bMute) override;

private: /* Methods */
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

class CAudioSessionEvents : public IAudioSessionEvents
{
public: /* Methods */
    CAudioSessionEvents(WindowsAudioSession &parent);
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

private: /* Members */
    LONG m_ref;
    WindowsAudioSession &m_parent;
};

} // namespace vmx
