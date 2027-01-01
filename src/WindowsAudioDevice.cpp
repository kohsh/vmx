/* ==== Application Includes =============================================== */
#include "WindowsAudioDevice.h"
#include <vmx/Log.h>

/* ==== Standard Library Includes ========================================== */
#include <algorithm>
#include <cmath>
#include <exception>
#include <utility>
#include <vector>

namespace vmx
{

/* ==== WindowsAudioDevice Class =========================================== */
WindowsAudioDevice::WindowsAudioDevice
(
    IMMDevice *pMMDevice,
    bool bDefaultDevice
)
  : m_pMMDevice(pMMDevice, true),
    m_pAudioSessionNotification(new CAudioSessionNotification(*this), false),
    m_pAudioEndpointVolumeCallback(new CAudioEndpointVolumeCallback(*this), false),
    m_queuedWorkThread([this](const std::string &str){ killSession(str); })
{
    HRESULT           hr;
    ScopedPropVariant varString;
    float             volume;
    BOOL              bMuted;
    float             peak;
    int               sessionCount;
    DWORD             state;
    LPWSTR            deviceId = nullptr;
    void*             ptr = nullptr;
    ScopeGuard        unregisterOnThrow([this]() { unregisterCallbacks(); });

    ptr = nullptr;
    hr = m_pMMDevice->Activate(
        __uuidof(IAudioSessionManager2),
        CLSCTX_ALL,
        nullptr,
        &ptr);
    m_pAudioSessionManager2 = { (IAudioSessionManager2*)ptr, false };
    CHECK_HRESULT(hr);

    ptr = nullptr;
    hr = m_pAudioSessionManager2->GetSessionEnumerator((IAudioSessionEnumerator**)&ptr);
    m_pAudioSessionEnumerator = { (IAudioSessionEnumerator*)ptr, false };
    CHECK_HRESULT(hr);

    hr = m_pAudioSessionManager2->RegisterSessionNotification(m_pAudioSessionNotification.get());
    CHECK_HRESULT(hr);
    m_bAudioSessionNotificationRegistered = true;

    hr = m_pAudioSessionEnumerator->GetCount(&sessionCount);
    CHECK_HRESULT(hr);

    ptr = nullptr;
    hr = m_pMMDevice->Activate(
        __uuidof(IAudioEndpointVolume),
        CLSCTX_ALL,
        nullptr,
        &ptr);
    m_pAudioEndpointVolume = { (IAudioEndpointVolume*)ptr, false };
    CHECK_HRESULT(hr);

    ptr = nullptr;
    hr = m_pMMDevice->Activate(
        __uuidof(IAudioMeterInformation),
        CLSCTX_ALL,
        nullptr,
        &ptr);
    m_pAudioMeterInformation = { (IAudioMeterInformation*)ptr, false };
    CHECK_HRESULT(hr);

    ptr = nullptr;
    hr = m_pMMDevice->OpenPropertyStore(STGM_READ, (IPropertyStore**)&ptr);
    m_pPropertyStore = { (IPropertyStore*)ptr, false };
    CHECK_HRESULT(hr);

    hr = m_pMMDevice->GetId(&deviceId);
    CHECK_HRESULT(hr);
    if (deviceId)
    {
        m_id = win::utf8Encode(deviceId);
        CoTaskMemFree(deviceId);
        deviceId = nullptr;
    }

    hr = m_pPropertyStore->GetValue(PKEY_Device_DeviceDesc, varString.ptr());
    CHECK_HRESULT(hr);
    if (varString.get().vt == VT_LPWSTR && varString.get().pwszVal != nullptr)
    {
        updateName(win::utf8Encode(varString.get().pwszVal));
    }
    else
    {
        logMessage(LogLevel::Info, "WindowsAudioDevice",
            std::format("Device '{}' did not provide a string description; name will be empty", m_id));
    }

    hr = m_pAudioEndpointVolume->GetMasterVolumeLevelScalar(&volume);
    CHECK_HRESULT(hr);
    updateVolume(volume);

    hr = m_pAudioEndpointVolume->GetMute(&bMuted);
    CHECK_HRESULT(hr);
    updateMute(bMuted);

    hr = m_pAudioEndpointVolume->RegisterControlChangeNotify(m_pAudioEndpointVolumeCallback.get());
    CHECK_HRESULT(hr);
    m_bAudioEndpointVolumeCallbackRegistered = true;

    hr = m_pAudioMeterInformation->GetPeakValue(&peak);
    CHECK_HRESULT(hr);
    updatePeakSample(peak);

    // TODO: updateIconPath() maybe from EndpointFormFactor property?

    // TODO: Defer all session, volume, and peak information until device is in an active state
    hr = m_pMMDevice->GetState(&state);
    CHECK_HRESULT(hr);
    updateState(win::fromDeviceState(state));

    updateDefault(bDefaultDevice);

    for (int i = 0; i < sessionCount; i++)
    {
        IAudioSessionControl *pSessionControl = nullptr;

        hr = m_pAudioSessionEnumerator->GetSession(i, &pSessionControl);
        SmartComPtr<IAudioSessionControl> cleanup{ pSessionControl, false };
        CHECK_HRESULT(hr);

        auto pWindowsAudioSession = std::make_shared<WindowsAudioSession>(pSessionControl);
        m_audioSessionsMirror[pWindowsAudioSession->getId()] = pWindowsAudioSession;
        addSession(pWindowsAudioSession->getId(), pWindowsAudioSession);

        auto pListener = SmartComPtr<CAudioSessionLifetimeObserver>(new CAudioSessionLifetimeObserver(*this, pWindowsAudioSession->getId(), pSessionControl), false);
        m_audioSessionLifetimeObservers.insert({pWindowsAudioSession->getId(), std::move(pListener)});
    }

    unregisterOnThrow.dismiss();
}

WindowsAudioDevice::~WindowsAudioDevice()
{
    unregisterCallbacks();
}

void
WindowsAudioDevice::unregisterCallbacks() noexcept
{
    if (m_bAudioEndpointVolumeCallbackRegistered)
    {
        (void)m_pAudioEndpointVolume->UnregisterControlChangeNotify(m_pAudioEndpointVolumeCallback.get());
        m_bAudioEndpointVolumeCallbackRegistered = false;
    }

    if (m_bAudioSessionNotificationRegistered)
    {
        (void)m_pAudioSessionManager2->UnregisterSessionNotification(m_pAudioSessionNotification.get());
        m_bAudioSessionNotificationRegistered = false;
    }
}

bool
WindowsAudioDevice::changeVolume
(
    float volume
)
{
    LOCK_GUARD(m_mutex);
    if (!m_pAudioEndpointVolume.get())
    {
        logMessage(LogLevel::Info, "WindowsAudioDevice",
            std::format("Cannot change volume for device '{}': endpoint volume interface unavailable", m_id));
        return false;
    }

    if (!std::isfinite(volume))
    {
        return false;
    }

    CoInitializer com{};
    volume = std::clamp(volume, 0.0f, 1.0f);
    HRESULT hr = m_pAudioEndpointVolume->SetMasterVolumeLevelScalar(volume, nullptr);
    if (FAILED(hr))
    {
        logMessage(LogLevel::Error, "WindowsAudioDevice", std::format("SetMasterVolumeLevelScalar failed: hr=0x{:x}", static_cast<unsigned>(hr)));
        return false;
    }
    updateVolume(volume);
    return true;
}

bool
WindowsAudioDevice::changeMute
(
    bool bMute
)
{
    LOCK_GUARD(m_mutex);
    if (!m_pAudioEndpointVolume.get())
    {
        logMessage(LogLevel::Info, "WindowsAudioDevice",
            std::format("Cannot change mute for device '{}': endpoint volume interface unavailable", m_id));
        return false;
    }

    CoInitializer com{};
    HRESULT hr = m_pAudioEndpointVolume->SetMute(bMute, nullptr);
    if (FAILED(hr))
    {
        logMessage(LogLevel::Error, "WindowsAudioDevice", std::format("SetMute failed: hr=0x{:x}", static_cast<unsigned>(hr)));
        return false;
    }
    updateMute(bMute);
    return true;
}

void
WindowsAudioDevice::markSessionForDeletion
(
    const std::string &audioSessionId
)
{
    std::string session = audioSessionId;
    m_queuedWorkThread.queue(std::move(session));
}

void
WindowsAudioDevice::killSession
(
    const std::string &sessionId
)
{
    LOCK_GUARD(m_mutex);

    try
    {
        // Delete any CAudioSessionLifetimeObserver that is already marked for deletion
        std::erase_if(m_audioSessionLifetimeObservers, [](const auto& item) {
            return item.second->isReadyForDeletion();
        });

        // Delete the session associated with the id
        m_audioSessionsMirror.erase(sessionId);
        removeSession(sessionId);

        //
        // Mark the CAudioSessionLifetimeObserver for deletion.
        // This is not deleted above in order to allow the observer to go dormant
        // (race condition between CAudioSessionLifetimeObserver::OnStateChanged()
        // and WindowsAudioDevice::killSession())
        //
        auto it = m_audioSessionLifetimeObservers.find(sessionId);
        if (it != m_audioSessionLifetimeObservers.end())
        {
            it->second->markForDeletion();
        }
    }
    catch (const std::exception &e)
    {
        logMessage(LogLevel::Warning, "WindowsAudioDevice", std::string("killSession failed: ") + e.what());
    }
    catch (...)
    {
        logMessage(LogLevel::Warning, "WindowsAudioDevice", "killSession failed with unknown exception");
    }
}

void
WindowsAudioDevice::peakSample()
{
    CoInitializer com{};
    float peak = 0.0f;
    std::vector<std::shared_ptr<WindowsAudioSession>> sessionsSnapshot;

    {
        LOCK_GUARD(m_mutex);
        if (m_pAudioMeterInformation.get())
        {
            HRESULT hr = m_pAudioMeterInformation->GetPeakValue(&peak);
            if (FAILED(hr))
            {
                logMessage(LogLevel::Debug, "WindowsAudioDevice", std::format("Device GetPeakValue failed: hr=0x{:x}", static_cast<unsigned>(hr)));
                peak = 0.0f;
            }
        }

        sessionsSnapshot.reserve(m_audioSessionsMirror.size());
        for (const auto &entry : m_audioSessionsMirror)
        {
            sessionsSnapshot.push_back(entry.second);
        }
    }

    updatePeakSample(peak);

    for (const auto &session : sessionsSnapshot)
    {
        try
        {
            session->peakSample();
        }
        catch (const std::exception &e)
        {
            logMessage(LogLevel::Debug, "WindowsAudioDevice", std::string("Session peakSample failed: ") + e.what());
        }
        catch (...)
        {
            logMessage(LogLevel::Debug, "WindowsAudioDevice", "Session peakSample failed with unknown exception");
        }
    }
}

/* ==== CAudioSessionLifetimeObserver Class ================================ */
CAudioSessionLifetimeObserver::CAudioSessionLifetimeObserver
(
    WindowsAudioDevice &parent,
    const std::string &audioSessionId,
    IAudioSessionControl *pAudioSessionControl
)
  : m_ref(1),
    m_parent(parent),
    m_id(audioSessionId),
    m_pAudioSessionControl{ pAudioSessionControl, true },
    m_bReadyForDeletion(false)
{
    HRESULT hr = m_pAudioSessionControl->RegisterAudioSessionNotification(this);
    CHECK_HRESULT(hr);
}

CAudioSessionLifetimeObserver::~CAudioSessionLifetimeObserver()
{
    (void)m_pAudioSessionControl->UnregisterAudioSessionNotification(this);
}

ULONG STDMETHODCALLTYPE
CAudioSessionLifetimeObserver::AddRef()
{
    return InterlockedIncrement(&m_ref);
}

ULONG STDMETHODCALLTYPE
CAudioSessionLifetimeObserver::Release()
{
    ULONG ulRef = InterlockedDecrement(&m_ref);
    if (0 == ulRef)
    {
        delete this;
    }
    return ulRef;
}

HRESULT STDMETHODCALLTYPE
CAudioSessionLifetimeObserver::QueryInterface
(
    REFIID riid,
    VOID **ppvInterface
)
{
    if (IID_IUnknown == riid)
    {
        AddRef();
        *ppvInterface = (IUnknown*)this;
    }
    else if (__uuidof(IAudioSessionEvents) == riid)
    {
        AddRef();
        *ppvInterface = (IAudioSessionEvents*)this;
    }
    else
    {
        *ppvInterface = NULL;
        return E_NOINTERFACE;
    }
    return S_OK;
}

HRESULT STDMETHODCALLTYPE
CAudioSessionLifetimeObserver::OnDisplayNameChanged
(
    LPCWSTR NewDisplayName,
    LPCGUID EventContext
)
{
    (void)NewDisplayName;
    (void)EventContext;
    return S_OK;
}

HRESULT STDMETHODCALLTYPE
CAudioSessionLifetimeObserver::OnIconPathChanged
(
    LPCWSTR NewIconPath,
    LPCGUID EventContext
)
{
    (void)NewIconPath;
    (void)EventContext;
    return S_OK;
}

HRESULT STDMETHODCALLTYPE
CAudioSessionLifetimeObserver::OnSimpleVolumeChanged
(
    float NewVolume,
    BOOL NewMute,
    LPCGUID EventContext
)
{
    (void)NewVolume;
    (void)NewMute;
    (void)EventContext;
    return S_OK;
}

HRESULT STDMETHODCALLTYPE
CAudioSessionLifetimeObserver::OnChannelVolumeChanged
(
    DWORD ChannelCount,
    float NewChannelVolumeArray[],
    DWORD ChangedChannel,
    LPCGUID EventContext
)
{
    (void)ChannelCount;
    (void)NewChannelVolumeArray;
    (void)ChangedChannel;
    (void)EventContext;
    return S_OK;
}

HRESULT STDMETHODCALLTYPE
CAudioSessionLifetimeObserver::OnGroupingParamChanged
(
    LPCGUID NewGroupingParam,
    LPCGUID EventContext
)
{
    (void)NewGroupingParam;
    (void)EventContext;
    return S_OK;
}

HRESULT STDMETHODCALLTYPE
CAudioSessionLifetimeObserver::OnStateChanged
(
    AudioSessionState NewState
)
{
    try
    {
        if (win::fromAudioSessionState(NewState) == AudioSession::State::Expired)
        {
            m_parent.markSessionForDeletion(m_id);
        }
        return S_OK;
    }
    catch (const std::exception &e)
    {
        logMessage(LogLevel::Info, "WindowsAudioDevice",
            std::string("Unexpected exception in CAudioSessionLifetimeObserver::OnStateChanged: ") + e.what());
        return E_FAIL;
    }
    catch (...)
    {
        logMessage(LogLevel::Info, "WindowsAudioDevice",
            "Unexpected unknown exception in CAudioSessionLifetimeObserver::OnStateChanged");
        return E_FAIL;
    }
}

HRESULT STDMETHODCALLTYPE
CAudioSessionLifetimeObserver::OnSessionDisconnected
(
    AudioSessionDisconnectReason DisconnectReason
)
{
    (void)DisconnectReason;
    return S_OK;
}

void
CAudioSessionLifetimeObserver::markForDeletion()
{
    m_bReadyForDeletion = true;
}

bool
CAudioSessionLifetimeObserver::isReadyForDeletion() const
{
    return m_bReadyForDeletion;
}

/* ==== CAudioSessionNotification Class ==================================== */
CAudioSessionNotification::CAudioSessionNotification
(
    WindowsAudioDevice &parent
)
  : m_ref(1),
    m_parent(parent)
{
}

ULONG STDMETHODCALLTYPE
CAudioSessionNotification::AddRef()
{
    return InterlockedIncrement(&m_ref);
}

ULONG STDMETHODCALLTYPE
CAudioSessionNotification::Release()
{
    ULONG ulRef = InterlockedDecrement(&m_ref);
    if (0 == ulRef)
    {
        delete this;
    }
    return ulRef;
}

HRESULT STDMETHODCALLTYPE
CAudioSessionNotification::QueryInterface
(
    REFIID riid,
    VOID **ppvInterface
)
{
    if (IID_IUnknown == riid)
    {
        AddRef();
        *ppvInterface = (IUnknown*)this;
    }
    else if (__uuidof(IAudioSessionNotification) == riid)
    {
        AddRef();
        *ppvInterface = (IAudioSessionNotification*)this;
    }
    else
    {
        *ppvInterface = NULL;
        return E_NOINTERFACE;
    }
    return S_OK;
}

HRESULT STDMETHODCALLTYPE
CAudioSessionNotification::OnSessionCreated
(
    IAudioSessionControl *NewSession
)
{
    if (!NewSession)
    {
        return E_POINTER;
    }

    try
    {
        LOCK_GUARD(m_parent.m_mutex);
        CoInitializer com{};

        auto pWindowsAudioSession = std::make_shared<WindowsAudioSession>(NewSession);
        m_parent.m_audioSessionsMirror[pWindowsAudioSession->getId()] = pWindowsAudioSession;
        m_parent.addSession(pWindowsAudioSession->getId(), pWindowsAudioSession);

        auto pListener = SmartComPtr<CAudioSessionLifetimeObserver>(new CAudioSessionLifetimeObserver(m_parent, pWindowsAudioSession->getId(), NewSession), false);
        m_parent.m_audioSessionLifetimeObservers.insert({pWindowsAudioSession->getId(), std::move(pListener)});

        return S_OK;
    }
    catch (const std::exception &e)
    {
        logMessage(LogLevel::Info, "WindowsAudioDevice",
            std::string("Unexpected exception in CAudioSessionNotification::OnSessionCreated: ") + e.what());
        return E_FAIL;
    }
    catch (...)
    {
        logMessage(LogLevel::Info, "WindowsAudioDevice",
            "Unexpected unknown exception in CAudioSessionNotification::OnSessionCreated");
        return E_FAIL;
    }
}

/* ==== CAudioEndpointVolumeCallback Class ================================= */
CAudioEndpointVolumeCallback::CAudioEndpointVolumeCallback
(
    WindowsAudioDevice &parent
)
  : m_ref(1),
    m_parent(parent)
{
}

ULONG STDMETHODCALLTYPE
CAudioEndpointVolumeCallback::AddRef()
{
    return InterlockedIncrement(&m_ref);
}

ULONG STDMETHODCALLTYPE
CAudioEndpointVolumeCallback::Release()
{
    ULONG ulRef = InterlockedDecrement(&m_ref);
    if (0 == ulRef)
    {
        delete this;
    }
    return ulRef;
}

HRESULT STDMETHODCALLTYPE
CAudioEndpointVolumeCallback::QueryInterface
(
    REFIID riid,
    VOID **ppvInterface
)
{
    if (IID_IUnknown == riid)
    {
        AddRef();
        *ppvInterface = (IUnknown*)this;
    }
    else if (__uuidof(IAudioEndpointVolumeCallback) == riid)
    {
        AddRef();
        *ppvInterface = (IAudioEndpointVolumeCallback*)this;
    }
    else
    {
        *ppvInterface = NULL;
        return E_NOINTERFACE;
    }
    return S_OK;
}

HRESULT STDMETHODCALLTYPE
CAudioEndpointVolumeCallback::OnNotify
(
    PAUDIO_VOLUME_NOTIFICATION_DATA pNotify
)
{
    try
    {
        if (pNotify)
        {
            m_parent.updateVolume(pNotify->fMasterVolume);
            m_parent.updateMute(pNotify->bMuted);
        }
        return S_OK;
    }
    catch (const std::exception &e)
    {
        logMessage(LogLevel::Info, "WindowsAudioDevice",
            std::string("Unexpected exception in CAudioEndpointVolumeCallback::OnNotify: ") + e.what());
        return E_FAIL;
    }
    catch (...)
    {
        logMessage(LogLevel::Info, "WindowsAudioDevice",
            "Unexpected unknown exception in CAudioEndpointVolumeCallback::OnNotify");
        return E_FAIL;
    }
}

} // namespace vmx
