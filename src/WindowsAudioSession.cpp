/* ==== Application Includes =============================================== */
#include "WindowsAudioSession.h"
#include "SystemSounds.h"
#include <vmx/Log.h>

/* ==== Standard Library Includes ========================================== */
#include <algorithm>
#include <exception>
#include <iterator>
#include <vector>

/* ==== Operating System Includes ========================================== */
#include <strsafe.h>

namespace vmx
{

namespace
{

std::string windowName(unsigned int processId, bool bSystemsSoundSession)
{
    struct LANGANDCODEPAGE
    {
        WORD wLanguage;
        WORD wCodePage;
    };

    if (bSystemsSoundSession)
    {
        return std::string(kSystemSoundsName);
    }

    ScopedHandle handle(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, processId));
    if (!handle)
    {
        logMessage(LogLevel::Info, "WindowsAudioSession",
            std::format("Could not open process {} to resolve display name (Win32 error {}); falling back to session identifier",
                processId, GetLastError()));
        return "";
    }

    std::vector<wchar_t> imagePath(MAX_PATH, L'\0');
    DWORD len = static_cast<DWORD>(imagePath.size());
    while (!QueryFullProcessImageNameW(handle.get(), 0, imagePath.data(), &len))
    {
        const DWORD lastError = GetLastError();
        if (lastError == ERROR_INSUFFICIENT_BUFFER && imagePath.size() < 32768)
        {
            imagePath.resize(imagePath.size() * 2, L'\0');
            len = static_cast<DWORD>(imagePath.size());
            continue;
        }
        logMessage(LogLevel::Info, "WindowsAudioSession",
            std::format("Could not query image path for process {} (Win32 error {}); falling back to session identifier",
                processId, lastError));
        return "";
    }

    std::wstring imagePathW(imagePath.data(), len);
    std::string ret = win::utf8Encode(imagePathW);

    DWORD dummyHandle = 0;
    DWORD dwSize = GetFileVersionInfoSizeW(imagePathW.c_str(), &dummyHandle);
    if (dwSize == 0)
    {
        return ret;
    }

    std::vector<BYTE> versionData(dwSize, 0);
    if (GetFileVersionInfoW(imagePathW.c_str(), 0, dwSize, versionData.data()))
    {
        LANGANDCODEPAGE *lpTranslate = nullptr;
        UINT cbTranslate = 0;
        if (VerQueryValueW(
                versionData.data(),
                L"\\VarFileInfo\\Translation",
                reinterpret_cast<LPVOID*>(&lpTranslate),
                &cbTranslate) &&
            lpTranslate != nullptr &&
            cbTranslate >= sizeof(LANGANDCODEPAGE))
        {
            wchar_t strSubBlock[64] = { 0 };
            const size_t count = cbTranslate / sizeof(LANGANDCODEPAGE);
            for (size_t i = 0; i < count; i++)
            {
                if (SUCCEEDED(StringCchPrintfW(
                        strSubBlock,
                        std::size(strSubBlock),
                        L"\\StringFileInfo\\%04x%04x\\FileDescription",
                        lpTranslate[i].wLanguage,
                        lpTranslate[i].wCodePage)))
                {
                    wchar_t *lpBuffer = nullptr;
                    UINT cchBuffer = 0;
                    if (VerQueryValueW(
                            versionData.data(),
                            strSubBlock,
                            reinterpret_cast<LPVOID*>(&lpBuffer),
                            &cchBuffer) &&
                        lpBuffer != nullptr &&
                        cchBuffer > 0)
                    {
                        std::wstring desc(lpBuffer);
                        if (!desc.empty())
                        {
                            ret = win::utf8Encode(desc);
                            break;
                        }
                    }
                }
            }
        }
    }

    return ret;
}

} // namespace

/* ==== WindowsAudioSession Class ========================================== */
WindowsAudioSession::WindowsAudioSession
(
    IAudioSessionControl *pAudioSessionControl
)
  : m_pAudioSessionControl(pAudioSessionControl, true),
    m_pAudioSessionEvents(new CAudioSessionEvents(*this), false)
{
    HRESULT             hr;
    AudioSessionState   sessionState;
    DWORD               processId;
    float               sessionVolume;
    BOOL                bSessionMuted;
    float               peak;
    void*               ptr = nullptr;
    LPWSTR              wstring = nullptr;

    ptr = nullptr;
    hr = m_pAudioSessionControl->QueryInterface(
        __uuidof(IAudioSessionControl2),
        &ptr);
    m_pAudioSessionControl2 = { (IAudioSessionControl2*)ptr, false };
    CHECK_HRESULT(hr);

    hr = m_pAudioSessionControl->RegisterAudioSessionNotification(m_pAudioSessionEvents.get());
    CHECK_HRESULT(hr);
    m_bAudioSessionEventsRegistered = true;

    ptr = nullptr;
    hr = m_pAudioSessionControl->QueryInterface(
        __uuidof(ISimpleAudioVolume),
        &ptr);
    m_pSimpleAudioVolume = { (ISimpleAudioVolume*)ptr, false };
    CHECK_HRESULT(hr);

    ptr = nullptr;
    hr = m_pAudioSessionControl->QueryInterface(
        __uuidof(IAudioMeterInformation),
        &ptr);
    m_pAudioMeterInformation = { (IAudioMeterInformation*)ptr, false };
    CHECK_HRESULT(hr);

    hr = m_pAudioSessionControl2->GetProcessId(&processId);
    CHECK_HRESULT(hr);
    m_pid = processId;
    updateProcessId(static_cast<uint32_t>(m_pid));

    hr = m_pAudioSessionControl2->GetSessionInstanceIdentifier(&wstring);
    CHECK_HRESULT(hr);
    if (wstring)
    {
        m_id = win::utf8Encode(wstring);
        CoTaskMemFree(wstring);
        wstring = nullptr;
    }

    m_bSystemsSoundSession = (m_pAudioSessionControl2->IsSystemSoundsSession() == S_OK);
    updateSystemSounds(m_bSystemsSoundSession);

    hr = m_pAudioSessionControl->GetDisplayName(&wstring);
    CHECK_HRESULT(hr);
    if (wstring)
    {
        std::string name = win::utf8Encode(wstring);
        if (name.empty() || m_bSystemsSoundSession)
        {
            name = windowName(m_pid, m_bSystemsSoundSession);
        }
        updateName(name.empty() ? m_id : name);
        CoTaskMemFree(wstring);
        wstring = nullptr;
    }

    hr = m_pAudioSessionControl->GetIconPath(&wstring);
    CHECK_HRESULT(hr);
    if (wstring)
    {
        // todo: proper iconpath
        updateIconPath(win::utf8Encode(wstring));
        CoTaskMemFree(wstring);
        wstring = nullptr;
    }

    hr = m_pAudioSessionControl->GetState(&sessionState);
    CHECK_HRESULT(hr);
    updateState(win::fromAudioSessionState(sessionState));

    hr = m_pSimpleAudioVolume->GetMasterVolume(&sessionVolume);
    CHECK_HRESULT(hr);
    updateVolume(sessionVolume);

    hr = m_pSimpleAudioVolume->GetMute(&bSessionMuted);
    CHECK_HRESULT(hr);
    updateMute(bSessionMuted);

    hr = m_pAudioMeterInformation->GetPeakValue(&peak);
    CHECK_HRESULT(hr);
    updatePeakSample(peak);
    updateControlCapability(ControlCapability::Full);
}

WindowsAudioSession::~WindowsAudioSession()
{
    if (m_bAudioSessionEventsRegistered)
    {
        (void)m_pAudioSessionControl->UnregisterAudioSessionNotification(m_pAudioSessionEvents.get());
    }
}

bool
WindowsAudioSession::changeVolume
(
    float volume
)
{
    LOCK_GUARD(m_mutex);
    if (!m_pSimpleAudioVolume.get())
    {
        logMessage(LogLevel::Info, "WindowsAudioSession",
            std::format("Cannot change volume for session '{}': simple audio volume interface unavailable", m_id));
        return false;
    }

    CoInitializer com{};
    volume = std::clamp(volume, 0.0f, 1.0f);
    HRESULT hr = m_pSimpleAudioVolume->SetMasterVolume(volume, nullptr);
    if (FAILED(hr))
    {
        logMessage(LogLevel::Error, "WindowsAudioSession", std::format("SetMasterVolume failed: hr=0x{:x}", static_cast<unsigned>(hr)));
        return false;
    }
    updateVolume(volume);
    return true;
}

bool
WindowsAudioSession::changeMute
(
    bool bMute
)
{
    LOCK_GUARD(m_mutex);
    if (!m_pSimpleAudioVolume.get())
    {
        logMessage(LogLevel::Info, "WindowsAudioSession",
            std::format("Cannot change mute for session '{}': simple audio volume interface unavailable", m_id));
        return false;
    }

    CoInitializer com{};
    HRESULT hr = m_pSimpleAudioVolume->SetMute(bMute, nullptr);
    if (FAILED(hr))
    {
        logMessage(LogLevel::Error, "WindowsAudioSession", std::format("SetMute failed: hr=0x{:x}", static_cast<unsigned>(hr)));
        return false;
    }
    updateMute(bMute);
    return true;
}

void
WindowsAudioSession::peakSample()
{
    LOCK_GUARD(m_mutex);
    CoInitializer com{};
    float peak;
    HRESULT hr = m_pAudioMeterInformation->GetPeakValue(&peak);
    if (FAILED(hr))
    {
        if (!m_bLoggedPeakFailure)
        {
            m_bLoggedPeakFailure = true;
            logMessage(LogLevel::Info, "WindowsAudioSession",
                std::format("GetPeakValue failed for session '{}': hr=0x{:x}; reporting 0.0 peak",
                    m_id, static_cast<unsigned>(hr)));
        }
        peak = 0.0f;
    }
    else
    {
        m_bLoggedPeakFailure = false;
    }
    updatePeakSample(peak);
}

/* ==== CAudioSessionEvents Class ========================================== */
CAudioSessionEvents::CAudioSessionEvents
(
    WindowsAudioSession &parent
)
  : m_ref(1),
    m_parent(parent)
{
}

ULONG STDMETHODCALLTYPE
CAudioSessionEvents::AddRef()
{
    return InterlockedIncrement(&m_ref);
}

ULONG STDMETHODCALLTYPE
CAudioSessionEvents::Release()
{
    ULONG ulRef = InterlockedDecrement(&m_ref);
    if (0 == ulRef)
    {
        delete this;
    }
    return ulRef;
}

HRESULT STDMETHODCALLTYPE CAudioSessionEvents::QueryInterface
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
CAudioSessionEvents::OnDisplayNameChanged
(
    LPCWSTR NewDisplayName,
    LPCGUID EventContext
)
{
    (void)EventContext;
    try
    {
        std::string name = NewDisplayName ? win::utf8Encode(NewDisplayName) : "";
        if (name.empty() || m_parent.m_bSystemsSoundSession)
        {
            name = windowName(m_parent.m_pid, m_parent.m_bSystemsSoundSession);
        }
        m_parent.updateName(name.empty() ? m_parent.m_id : name);
        return S_OK;
    }
    catch (const std::exception &e)
    {
        logMessage(LogLevel::Info, "WindowsAudioSession",
            std::string("Unexpected exception in CAudioSessionEvents::OnDisplayNameChanged: ") + e.what());
        return E_FAIL;
    }
    catch (...)
    {
        logMessage(LogLevel::Info, "WindowsAudioSession",
            "Unexpected unknown exception in CAudioSessionEvents::OnDisplayNameChanged");
        return E_FAIL;
    }
}

HRESULT STDMETHODCALLTYPE
CAudioSessionEvents::OnIconPathChanged
(
    LPCWSTR NewIconPath,
    LPCGUID EventContext
)
{
    (void)EventContext;
    try
    {
        // todo: re-lookup actual icon path
        m_parent.updateIconPath(NewIconPath ? win::utf8Encode(NewIconPath) : "");
        return S_OK;
    }
    catch (const std::exception &e)
    {
        logMessage(LogLevel::Info, "WindowsAudioSession",
            std::string("Unexpected exception in CAudioSessionEvents::OnIconPathChanged: ") + e.what());
        return E_FAIL;
    }
    catch (...)
    {
        logMessage(LogLevel::Info, "WindowsAudioSession",
            "Unexpected unknown exception in CAudioSessionEvents::OnIconPathChanged");
        return E_FAIL;
    }
}

HRESULT STDMETHODCALLTYPE
CAudioSessionEvents::OnSimpleVolumeChanged
(
    float NewVolume,
    BOOL NewMute,
    LPCGUID EventContext
)
{
    (void)EventContext;
    try
    {
        m_parent.updateVolume(NewVolume);
        m_parent.updateMute(NewMute);
        return S_OK;
    }
    catch (const std::exception &e)
    {
        logMessage(LogLevel::Info, "WindowsAudioSession",
            std::string("Unexpected exception in CAudioSessionEvents::OnSimpleVolumeChanged: ") + e.what());
        return E_FAIL;
    }
    catch (...)
    {
        logMessage(LogLevel::Info, "WindowsAudioSession",
            "Unexpected unknown exception in CAudioSessionEvents::OnSimpleVolumeChanged");
        return E_FAIL;
    }
}

HRESULT STDMETHODCALLTYPE
CAudioSessionEvents::OnChannelVolumeChanged
(
    DWORD ChannelCount,
    float NewChannelVolumeArray[],
    DWORD ChangedChannel,
    LPCGUID EventContext
)
{
    // Ignoring for now. per-channel support not enabled yet.
    (void)ChannelCount;
    (void)NewChannelVolumeArray;
    (void)ChangedChannel;
    (void)EventContext;
    return S_OK;
}

HRESULT STDMETHODCALLTYPE
CAudioSessionEvents::OnGroupingParamChanged
(
    LPCGUID NewGroupingParam,
    LPCGUID EventContext
)
{
    // Going against the grain here and ignoring Microsoft's heavy-handed
    // advice to control groups of sessions based on grouping parameter.
    // There is probably a better way to group sessions together (common
    // image/binary name perhaps) if the AudioDevice observer wants to.
    // https://learn.microsoft.com/en-us/windows/win32/coreaudio/grouping-parameters
    (void)NewGroupingParam;
    (void)EventContext;
    return S_OK;
}

HRESULT STDMETHODCALLTYPE
CAudioSessionEvents::OnStateChanged
(
    AudioSessionState NewState
)
{
    try
    {
        m_parent.updateState(win::fromAudioSessionState(NewState));
        return S_OK;
    }
    catch (const std::exception &e)
    {
        logMessage(LogLevel::Info, "WindowsAudioSession",
            std::string("Unexpected exception in CAudioSessionEvents::OnStateChanged: ") + e.what());
        return E_FAIL;
    }
    catch (...)
    {
        logMessage(LogLevel::Info, "WindowsAudioSession",
            "Unexpected unknown exception in CAudioSessionEvents::OnStateChanged");
        return E_FAIL;
    }
}

HRESULT STDMETHODCALLTYPE
CAudioSessionEvents::OnSessionDisconnected
(
    AudioSessionDisconnectReason DisconnectReason
)
{
    // Ignored: session teardown is driven by AudioSessionStateExpired in
    // CAudioSessionLifetimeObserver::OnStateChanged().
    (void)DisconnectReason;
    return S_OK;
}

} // namespace vmx
