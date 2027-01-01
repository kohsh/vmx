/**
 * @file WindowsFakeAudio.h
 * @brief In-memory COM fakes for WASAPI and MMDevice interfaces used by Windows backend tests.
 *
 * Real Windows behaviour modelled by each fake:
 * - FakeDeviceEnumerator (IMMDeviceEnumerator):
 *   https://learn.microsoft.com/en-us/windows/win32/api/mmdeviceapi/nn-mmdeviceapi-immdeviceenumerator
 *   Holds the set of endpoints and the default render/console endpoint ID.
 *   EnumAudioEndpoints filters by EDataFlow (eRender/eCapture/eAll) and dwStateMask bitmask,
 *   returning a newly allocated IMMDeviceCollection with refcount 1.
 *   GetDefaultAudioEndpoint returns E_NOTFOUND when no matching default endpoint exists.
 *   GetDevice looks up any known endpoint by ID regardless of flow or state (E_NOTFOUND if absent).
 *   RegisterEndpointNotificationCallback stores a non-owning pointer to the client (matching
 *   WASAPI/MMDevice's rule that callers must keep the callback alive until Unregister); temporary
 *   AddRef/Release guards are held only while dispatching fire*() calls.
 * - FakeDeviceCollection (IMMDeviceCollection):
 *   https://learn.microsoft.com/en-us/windows/win32/api/mmdeviceapi/nn-mmdeviceapi-immdevicecollection
 *   Immutable snapshot of IMMDevice pointers (each AddRef'd for the collection's lifetime).
 *   Item() AddRefs the returned IMMDevice and returns E_INVALIDARG if out of bounds.
 * - FakeDevice (IMMDevice + IMMEndpoint):
 *   https://learn.microsoft.com/en-us/windows/win32/api/mmdeviceapi/nn-mmdeviceapi-immdevice
 *   https://learn.microsoft.com/en-us/windows/win32/api/mmdeviceapi/nn-mmdeviceapi-immendpoint
 *   Exposes IMMDevice and IMMEndpoint via QueryInterface on one COM identity.
 *   Activate() returns AddRef'd IAudioSessionManager2, IAudioEndpointVolume, or
 *   IAudioMeterInformation (E_NOINTERFACE for others). OpenPropertyStore() returns an AddRef'd
 *   IPropertyStore. GetId() allocates the UTF-16 string with CoTaskMemAlloc.
 * - FakePropertyStore (IPropertyStore):
 *   https://learn.microsoft.com/en-us/windows/win32/api/propsys/nn-propsys-ipropertystore
 *   Stores PROPERTYKEY values (such as PKEY_Device_DeviceDesc and PKEY_Device_FriendlyName).
 *   GetValue() initializes the PROPVARIANT and allocates VT_LPWSTR strings with CoTaskMemAlloc
 *   so PropVariantClear frees them cleanly; missing keys return S_OK with VT_EMPTY.
 * - FakeAudioEndpointVolume (IAudioEndpointVolume):
 *   https://learn.microsoft.com/en-us/windows/win32/api/endpointvolume/nn-endpointvolume-iaudioendpointvolume
 *   Stores scalar master volume and mute state, and tracks registered
 *   IAudioEndpointVolumeCallback sinks (non-owning, matching WASAPI) so tests can fire OnNotify().
 * - FakeAudioMeterInformation (IAudioMeterInformation):
 *   https://learn.microsoft.com/en-us/windows/win32/api/endpointvolume/nn-endpointvolume-iaudiometerinformation
 *   Returns the configured scalar peak level from GetPeakValue(). Used both as a device meter
 *   (via IMMDevice::Activate) and as a session meter (via IAudioSessionControl::QueryInterface).
 * - FakeAudioSessionManager2 (IAudioSessionManager2):
 *   https://learn.microsoft.com/en-us/windows/win32/api/audiopolicy/nn-audiopolicy-iaudiosessionmanager2
 *   Returns an AddRef'd IAudioSessionEnumerator and tracks registered
 *   IAudioSessionNotification sinks (non-owning, matching WASAPI) so tests can fire OnSessionCreated().
 * - FakeAudioSessionEnumerator (IAudioSessionEnumerator):
 *   https://learn.microsoft.com/en-us/windows/win32/api/audiopolicy/nn-audiopolicy-iaudiosessionenumerator
 *   Holds the device's sessions and returns AddRef'd IAudioSessionControl pointers from GetSession().
 * - FakeAudioSessionControl (IAudioSessionControl / IAudioSessionControl2):
 *   https://learn.microsoft.com/en-us/windows/win32/api/audiopolicy/nn-audiopolicy-iaudiosessioncontrol2
 *   Exposes IAudioSessionControl, IAudioSessionControl2, ISimpleAudioVolume (delegated to its
 *   FakeSimpleAudioVolume), and IAudioMeterInformation (delegated to its FakeAudioMeterInformation)
 *   via QueryInterface. Allocates GetDisplayName / GetIconPath / GetSessionInstanceIdentifier
 *   strings with CoTaskMemAlloc. IsSystemSoundsSession() returns S_OK for system sounds and
 *   S_FALSE otherwise. Stores multiple non-owning IAudioSessionEvents listeners (matching WASAPI,
 *   so CAudioSessionLifetimeObserver does not form a COM reference cycle) and lets tests fire any
 *   session callback.
 * - FakeSimpleAudioVolume (ISimpleAudioVolume):
 *   https://learn.microsoft.com/en-us/windows/win32/api/audioclient/nn-audioclient-isimpleaudiovolume
 *   Stores per-session scalar master volume and mute state.
 */

#pragma once

/* ==== VMX Includes ======================================================= */
#include "WindowsUtils.h"
#include <vmx/Log.h>

/* ==== Standard Library Includes ========================================== */
#include <atomic>
#include <chrono>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace vmx::test
{

/* ==== Ownership & Utility Helpers ======================================== */

/**
 * @brief Lightweight COM smart pointer for tests, adopting a refcount-1 object from makeFake().
 */
template <class T>
class ComRef
{
public:
    ComRef() = default;

    explicit ComRef(T *ptr, bool addRef = false)
      : m_ptr(ptr)
    {
        if (addRef && m_ptr)
        {
            m_ptr->AddRef();
        }
    }

    ~ComRef()
    {
        reset();
    }

    ComRef(const ComRef &other)
      : m_ptr(other.m_ptr)
    {
        if (m_ptr)
        {
            m_ptr->AddRef();
        }
    }

    ComRef &operator=(const ComRef &other)
    {
        if (this != &other)
        {
            if (other.m_ptr)
            {
                other.m_ptr->AddRef();
            }
            reset();
            m_ptr = other.m_ptr;
        }
        return *this;
    }

    ComRef(ComRef &&other) noexcept
      : m_ptr(other.m_ptr)
    {
        other.m_ptr = nullptr;
    }

    ComRef &operator=(ComRef &&other) noexcept
    {
        if (this != &other)
        {
            reset();
            m_ptr = other.m_ptr;
            other.m_ptr = nullptr;
        }
        return *this;
    }

    void reset()
    {
        if (m_ptr)
        {
            m_ptr->Release();
            m_ptr = nullptr;
        }
    }

    T *get() const { return m_ptr; }
    T *operator->() const { return m_ptr; }
    T &operator*() const { return *m_ptr; }
    explicit operator bool() const { return m_ptr != nullptr; }

private:
    T *m_ptr = nullptr;
};

template <class T, class... Args>
ComRef<T> makeFake(Args &&...args)
{
    return ComRef<T>(new T(std::forward<Args>(args)...), false);
}

/**
 * @brief Polls @p predicate until it returns true or @p timeout expires.
 */
template <class Pred>
bool waitUntil(Pred &&predicate, std::chrono::milliseconds timeout = std::chrono::milliseconds(10000))
{
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (!predicate())
    {
        if (std::chrono::steady_clock::now() >= deadline)
        {
            return false;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    return true;
}

/**
 * @brief Captures VMX log messages for the lifetime of the scope and restores nullptr on exit.
 */
class ScopedLogCapture
{
public:
    struct Entry
    {
        LogLevel level;
        std::string component;
        std::string message;
    };

    ScopedLogCapture();
    ~ScopedLogCapture();

    ScopedLogCapture(const ScopedLogCapture &) = delete;
    ScopedLogCapture &operator=(const ScopedLogCapture &) = delete;

    std::vector<Entry> entries() const;
    size_t count(LogLevel level, const std::string &component, const std::string &substring = "") const;
    bool contains(LogLevel level, const std::string &component, const std::string &substring = "") const;
    void clear();

private:
    mutable std::mutex m_mutex;
    std::vector<Entry> m_entries;
};

/**
 * @brief Thread-safe per-method HRESULT fault injector and call counter for COM fakes.
 */
class FaultInjector
{
public:
    void fail(const std::string &method, HRESULT hr);
    void failOnce(const std::string &method, HRESULT hr, int skipCalls = 0);
    void clear(const std::string &method);
    void clearAll();

    HRESULT check(const std::string &method);
    int callCount(const std::string &method) const;

private:
    struct Rule
    {
        HRESULT hr = S_OK;
        int skipRemaining = 0;
        int failRemaining = -1; // -1 = fail forever
    };

    mutable std::mutex m_mutex;
    std::map<std::string, Rule> m_rules;
    std::map<std::string, int> m_calls;
};

/**
 * @brief Allocates a NUL-terminated copy of @p value using CoTaskMemAlloc.
 */
LPWSTR allocCoTaskMemString(const std::wstring &value);

/**
 * @brief Tracks COM AddRef/Release counts so tests can detect leaks or early releases.
 */
class RefCountTracker
{
public:
    LONG addRef();
    LONG release();
    LONG refCount() const;
    LONG addRefCalls() const;
    LONG releaseCalls() const;
    bool hadEarlyRelease() const;

private:
    std::atomic<LONG> m_ref{1};
    std::atomic<LONG> m_addRefCalls{0};
    std::atomic<LONG> m_releaseCalls{0};
    std::atomic<bool> m_earlyRelease{false};
};

/* ==== Fake COM Classes =================================================== */

class FakePropertyStore : public IPropertyStore
{
public:
    FakePropertyStore();
    virtual ~FakePropertyStore() = default;

    // IUnknown
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppvObject) override;
    ULONG STDMETHODCALLTYPE AddRef() override;
    ULONG STDMETHODCALLTYPE Release() override;

    // IPropertyStore
    HRESULT STDMETHODCALLTYPE GetCount(DWORD *cProps) override;
    HRESULT STDMETHODCALLTYPE GetAt(DWORD iProp, PROPERTYKEY *pkey) override;
    HRESULT STDMETHODCALLTYPE GetValue(REFPROPERTYKEY key, PROPVARIANT *pv) override;
    HRESULT STDMETHODCALLTYPE SetValue(REFPROPERTYKEY key, REFPROPVARIANT propvar) override;
    HRESULT STDMETHODCALLTYPE Commit() override;

    // Test controls
    void setString(const PROPERTYKEY &key, const std::wstring &value);
    void setEmpty(const PROPERTYKEY &key);
    void setUInt32(const PROPERTYKEY &key, uint32_t value);
    void setDeviceDesc(const std::wstring &value);
    void setFriendlyName(const std::wstring &value);
    FaultInjector &faults() { return m_faults; }
    LONG refCount() const { return m_refs.refCount(); }
    bool hadEarlyRelease() const { return m_refs.hadEarlyRelease(); }

private:
    struct KeyLess
    {
        bool operator()(const PROPERTYKEY &a, const PROPERTYKEY &b) const;
    };

    struct StoredValue
    {
        VARTYPE vt = VT_EMPTY;
        std::wstring strVal;
        uint32_t ulVal = 0;
    };

    RefCountTracker m_refs;
    FaultInjector m_faults;
    mutable std::mutex m_mutex;
    std::map<PROPERTYKEY, StoredValue, KeyLess> m_values;
};

class FakeAudioMeterInformation : public IAudioMeterInformation
{
public:
    explicit FakeAudioMeterInformation(float initialPeak = 0.0f);
    virtual ~FakeAudioMeterInformation() = default;

    // IUnknown
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppvObject) override;
    ULONG STDMETHODCALLTYPE AddRef() override;
    ULONG STDMETHODCALLTYPE Release() override;

    // IAudioMeterInformation
    HRESULT STDMETHODCALLTYPE GetPeakValue(float *pfPeak) override;
    HRESULT STDMETHODCALLTYPE GetMeteringChannelCount(UINT *pnChannelCount) override;
    HRESULT STDMETHODCALLTYPE GetChannelsPeakValues(UINT32 u32ChannelCount, float *afPeakValues) override;
    HRESULT STDMETHODCALLTYPE QueryHardwareSupport(DWORD *pdwHardwareSupportMask) override;

    // Test controls
    void setPeak(float peak);
    float peak() const;
    FaultInjector &faults() { return m_faults; }
    LONG refCount() const { return m_refs.refCount(); }
    bool hadEarlyRelease() const { return m_refs.hadEarlyRelease(); }

private:
    RefCountTracker m_refs;
    FaultInjector m_faults;
    std::atomic<float> m_peak{0.0f};
};

class FakeSimpleAudioVolume : public ISimpleAudioVolume
{
public:
    FakeSimpleAudioVolume(float initialVolume = 1.0f, bool initialMuted = false);
    virtual ~FakeSimpleAudioVolume() = default;

    // IUnknown
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppvObject) override;
    ULONG STDMETHODCALLTYPE AddRef() override;
    ULONG STDMETHODCALLTYPE Release() override;

    // ISimpleAudioVolume
    HRESULT STDMETHODCALLTYPE SetMasterVolume(float fLevel, LPCGUID EventContext) override;
    HRESULT STDMETHODCALLTYPE GetMasterVolume(float *pfLevel) override;
    HRESULT STDMETHODCALLTYPE SetMute(const BOOL bMute, LPCGUID EventContext) override;
    HRESULT STDMETHODCALLTYPE GetMute(BOOL *pbMute) override;

    // Test controls
    void setVolume(float volume);
    float volume() const;
    void setMuted(bool muted);
    bool muted() const;
    FaultInjector &faults() { return m_faults; }
    LONG refCount() const { return m_refs.refCount(); }
    bool hadEarlyRelease() const { return m_refs.hadEarlyRelease(); }

private:
    RefCountTracker m_refs;
    FaultInjector m_faults;
    mutable std::mutex m_mutex;
    float m_volume = 1.0f;
    bool m_muted = false;
};

class FakeAudioSessionControl : public IAudioSessionControl2
{
public:
    FakeAudioSessionControl(
        std::wstring instanceId = L"session-1",
        std::wstring displayName = L"Test App",
        DWORD processId = 0,
        bool systemSounds = false);
    virtual ~FakeAudioSessionControl();

    // IUnknown
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppvObject) override;
    ULONG STDMETHODCALLTYPE AddRef() override;
    ULONG STDMETHODCALLTYPE Release() override;

    // IAudioSessionControl
    HRESULT STDMETHODCALLTYPE GetState(AudioSessionState *pRetVal) override;
    HRESULT STDMETHODCALLTYPE GetDisplayName(LPWSTR *pRetVal) override;
    HRESULT STDMETHODCALLTYPE SetDisplayName(LPCWSTR Value, LPCGUID EventContext) override;
    HRESULT STDMETHODCALLTYPE GetIconPath(LPWSTR *pRetVal) override;
    HRESULT STDMETHODCALLTYPE SetIconPath(LPCWSTR Value, LPCGUID EventContext) override;
    HRESULT STDMETHODCALLTYPE GetGroupingParam(GUID *pRetVal) override;
    HRESULT STDMETHODCALLTYPE SetGroupingParam(LPCGUID Override, LPCGUID EventContext) override;
    HRESULT STDMETHODCALLTYPE RegisterAudioSessionNotification(IAudioSessionEvents *NewNotifications) override;
    HRESULT STDMETHODCALLTYPE UnregisterAudioSessionNotification(IAudioSessionEvents *NewNotifications) override;

    // IAudioSessionControl2
    HRESULT STDMETHODCALLTYPE GetSessionIdentifier(LPWSTR *pRetVal) override;
    HRESULT STDMETHODCALLTYPE GetSessionInstanceIdentifier(LPWSTR *pRetVal) override;
    HRESULT STDMETHODCALLTYPE GetProcessId(DWORD *pRetVal) override;
    HRESULT STDMETHODCALLTYPE IsSystemSoundsSession() override;
    HRESULT STDMETHODCALLTYPE SetDuckingPreference(BOOL optOut) override;

    // Test configuration & sub-objects
    void setState(AudioSessionState state);
    void setDisplayName(std::wstring name);
    void setIconPath(std::wstring path);
    void setProcessId(DWORD pid);
    void setSystemSounds(bool systemSounds);
    void setReturnNullDisplayName(bool value);
    void setReturnNullIconPath(bool value);
    void setReturnNullInstanceId(bool value);

    FakeSimpleAudioVolume *simpleVolume() { return m_simpleVolume.get(); }
    FakeAudioMeterInformation *meter() { return m_meter.get(); }
    FaultInjector &faults() { return m_faults; }

    // Registered listener inspection & event firing
    size_t listenerCount() const;
    std::vector<ComRef<IAudioSessionEvents>> listeners() const;
    std::vector<HRESULT> fireDisplayNameChanged(LPCWSTR newName);
    std::vector<HRESULT> fireIconPathChanged(LPCWSTR newIconPath);
    std::vector<HRESULT> fireSimpleVolumeChanged(float newVolume, BOOL newMute);
    std::vector<HRESULT> fireChannelVolumeChanged(DWORD channelCount, float channels[], DWORD changedChannel);
    std::vector<HRESULT> fireGroupingParamChanged(LPCGUID groupingParam);
    std::vector<HRESULT> fireStateChanged(AudioSessionState newState);
    std::vector<HRESULT> fireSessionDisconnected(AudioSessionDisconnectReason reason);

    // Reference count & callback assertions
    LONG refCount() const { return m_refs.refCount(); }
    bool hadEarlyRelease() const { return m_refs.hadEarlyRelease(); }
    bool allRefCountsAtBaseline() const;
    bool allCallbacksUnregistered() const;

private:
    RefCountTracker m_refs;
    FaultInjector m_faults;
    mutable std::mutex m_mutex;

    std::wstring m_instanceId;
    std::wstring m_displayName;
    std::wstring m_iconPath;
    DWORD m_processId = 0;
    bool m_systemSounds = false;
    AudioSessionState m_state = AudioSessionStateActive;
    GUID m_groupingParam = GUID_NULL;
    bool m_returnNullDisplayName = false;
    bool m_returnNullIconPath = false;
    bool m_returnNullInstanceId = false;

    ComRef<FakeSimpleAudioVolume> m_simpleVolume;
    ComRef<FakeAudioMeterInformation> m_meter;
    std::vector<IAudioSessionEvents *> m_listeners;
};

class FakeAudioSessionEnumerator : public IAudioSessionEnumerator
{
public:
    FakeAudioSessionEnumerator() = default;
    virtual ~FakeAudioSessionEnumerator() = default;

    // IUnknown
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppvObject) override;
    ULONG STDMETHODCALLTYPE AddRef() override;
    ULONG STDMETHODCALLTYPE Release() override;

    // IAudioSessionEnumerator
    HRESULT STDMETHODCALLTYPE GetCount(int *SessionCount) override;
    HRESULT STDMETHODCALLTYPE GetSession(int SessionCount, IAudioSessionControl **Session) override;

    // Test controls
    void addSession(const ComRef<FakeAudioSessionControl> &session);
    void clearSessions();
    FaultInjector &faults() { return m_faults; }
    LONG refCount() const { return m_refs.refCount(); }
    bool hadEarlyRelease() const { return m_refs.hadEarlyRelease(); }

private:
    RefCountTracker m_refs;
    FaultInjector m_faults;
    mutable std::mutex m_mutex;
    std::vector<ComRef<FakeAudioSessionControl>> m_sessions;
};

class FakeAudioSessionManager2 : public IAudioSessionManager2
{
public:
    FakeAudioSessionManager2();
    virtual ~FakeAudioSessionManager2();

    // IUnknown
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppvObject) override;
    ULONG STDMETHODCALLTYPE AddRef() override;
    ULONG STDMETHODCALLTYPE Release() override;

    // IAudioSessionManager
    HRESULT STDMETHODCALLTYPE GetAudioSessionControl(LPCGUID AudioSessionGuid, DWORD StreamFlags, IAudioSessionControl **SessionControl) override;
    HRESULT STDMETHODCALLTYPE GetSimpleAudioVolume(LPCGUID AudioSessionGuid, DWORD StreamFlags, ISimpleAudioVolume **AudioVolume) override;

    // IAudioSessionManager2
    HRESULT STDMETHODCALLTYPE GetSessionEnumerator(IAudioSessionEnumerator **SessionEnum) override;
    HRESULT STDMETHODCALLTYPE RegisterSessionNotification(IAudioSessionNotification *SessionNotification) override;
    HRESULT STDMETHODCALLTYPE UnregisterSessionNotification(IAudioSessionNotification *SessionNotification) override;
    HRESULT STDMETHODCALLTYPE RegisterDuckNotification(LPCWSTR sessionID, IAudioVolumeDuckNotification *duckNotification) override;
    HRESULT STDMETHODCALLTYPE UnregisterDuckNotification(IAudioVolumeDuckNotification *duckNotification) override;

    // Test controls
    FakeAudioSessionEnumerator *sessionEnumerator() { return m_enumerator.get(); }
    FaultInjector &faults() { return m_faults; }
    size_t notificationCount() const;
    std::vector<ComRef<IAudioSessionNotification>> notifications() const;
    std::vector<HRESULT> fireSessionCreated(IAudioSessionControl *newSession);
    LONG refCount() const { return m_refs.refCount(); }
    bool hadEarlyRelease() const { return m_refs.hadEarlyRelease(); }

private:
    RefCountTracker m_refs;
    FaultInjector m_faults;
    mutable std::mutex m_mutex;
    ComRef<FakeAudioSessionEnumerator> m_enumerator;
    std::vector<IAudioSessionNotification *> m_notifications;
};

class FakeAudioEndpointVolume : public IAudioEndpointVolume
{
public:
    FakeAudioEndpointVolume(float initialVolume = 0.75f, bool initialMuted = false);
    virtual ~FakeAudioEndpointVolume();

    // IUnknown
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppvObject) override;
    ULONG STDMETHODCALLTYPE AddRef() override;
    ULONG STDMETHODCALLTYPE Release() override;

    // IAudioEndpointVolume
    HRESULT STDMETHODCALLTYPE RegisterControlChangeNotify(IAudioEndpointVolumeCallback *pNotify) override;
    HRESULT STDMETHODCALLTYPE UnregisterControlChangeNotify(IAudioEndpointVolumeCallback *pNotify) override;
    HRESULT STDMETHODCALLTYPE GetChannelCount(UINT *pnChannelCount) override;
    HRESULT STDMETHODCALLTYPE SetMasterVolumeLevel(float fLevelDB, LPCGUID pguidEventContext) override;
    HRESULT STDMETHODCALLTYPE SetMasterVolumeLevelScalar(float fLevel, LPCGUID pguidEventContext) override;
    HRESULT STDMETHODCALLTYPE GetMasterVolumeLevel(float *pfLevelDB) override;
    HRESULT STDMETHODCALLTYPE GetMasterVolumeLevelScalar(float *pfLevel) override;
    HRESULT STDMETHODCALLTYPE SetChannelVolumeLevel(UINT nChannel, float fLevelDB, LPCGUID pguidEventContext) override;
    HRESULT STDMETHODCALLTYPE SetChannelVolumeLevelScalar(UINT nChannel, float fLevel, LPCGUID pguidEventContext) override;
    HRESULT STDMETHODCALLTYPE GetChannelVolumeLevel(UINT nChannel, float *pfLevelDB) override;
    HRESULT STDMETHODCALLTYPE GetChannelVolumeLevelScalar(UINT nChannel, float *pfLevel) override;
    HRESULT STDMETHODCALLTYPE SetMute(BOOL bMute, LPCGUID pguidEventContext) override;
    HRESULT STDMETHODCALLTYPE GetMute(BOOL *pbMute) override;
    HRESULT STDMETHODCALLTYPE GetVolumeStepInfo(UINT *pnStep, UINT *pnStepCount) override;
    HRESULT STDMETHODCALLTYPE VolumeStepUp(LPCGUID pguidEventContext) override;
    HRESULT STDMETHODCALLTYPE VolumeStepDown(LPCGUID pguidEventContext) override;
    HRESULT STDMETHODCALLTYPE QueryHardwareSupport(DWORD *pdwHardwareSupportMask) override;
    HRESULT STDMETHODCALLTYPE GetVolumeRange(float *pflVolumeMindB, float *pflVolumeMaxdB, float *pflVolumeIncrementdB) override;

    // Test controls
    void setVolume(float volume);
    float volume() const;
    void setMuted(bool muted);
    bool muted() const;
    FaultInjector &faults() { return m_faults; }
    size_t callbackCount() const;
    std::vector<ComRef<IAudioEndpointVolumeCallback>> callbacks() const;
    std::vector<HRESULT> fireVolumeChanged(float volume, bool muted);
    std::vector<HRESULT> fireRawNotify(PAUDIO_VOLUME_NOTIFICATION_DATA data);
    LONG refCount() const { return m_refs.refCount(); }
    bool hadEarlyRelease() const { return m_refs.hadEarlyRelease(); }

private:
    RefCountTracker m_refs;
    FaultInjector m_faults;
    mutable std::mutex m_mutex;
    float m_volume = 0.75f;
    bool m_muted = false;
    std::vector<IAudioEndpointVolumeCallback *> m_callbacks;
};

class FakeDevice : public IMMDevice, public IMMEndpoint
{
public:
    FakeDevice(
        std::wstring id = L"{0.0.0.00000000}.{device-1}",
        std::wstring description = L"Speakers",
        EDataFlow dataFlow = eRender,
        DWORD state = DEVICE_STATE_ACTIVE);
    virtual ~FakeDevice() = default;

    // IUnknown (shared between IMMDevice and IMMEndpoint)
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppvObject) override;
    ULONG STDMETHODCALLTYPE AddRef() override;
    ULONG STDMETHODCALLTYPE Release() override;

    // IMMDevice
    HRESULT STDMETHODCALLTYPE Activate(REFIID iid, DWORD dwClsCtx, PROPVARIANT *pActivationParams, void **ppInterface) override;
    HRESULT STDMETHODCALLTYPE OpenPropertyStore(DWORD stgmAccess, IPropertyStore **ppProperties) override;
    HRESULT STDMETHODCALLTYPE GetId(LPWSTR *ppstrId) override;
    HRESULT STDMETHODCALLTYPE GetState(DWORD *pdwState) override;

    // IMMEndpoint
    HRESULT STDMETHODCALLTYPE GetDataFlow(EDataFlow *pDataFlow) override;

    // Test configuration & sub-objects
    std::wstring id() const;
    EDataFlow dataFlow() const;
    DWORD state() const;
    void setDataFlow(EDataFlow flow);
    void setState(DWORD state);
    void setReturnNullId(bool value);

    FakePropertyStore *propertyStore() { return m_propertyStore.get(); }
    FakeAudioEndpointVolume *endpointVolume() { return m_endpointVolume.get(); }
    FakeAudioMeterInformation *meter() { return m_meter.get(); }
    FakeAudioSessionManager2 *sessionManager() { return m_sessionManager.get(); }
    void addSession(const ComRef<FakeAudioSessionControl> &session);
    FaultInjector &faults() { return m_faults; }

    LONG refCount() const { return m_refs.refCount(); }
    bool hadEarlyRelease() const { return m_refs.hadEarlyRelease(); }
    bool allRefCountsAtBaseline() const;
    bool allCallbacksUnregistered() const;

private:
    RefCountTracker m_refs;
    FaultInjector m_faults;
    mutable std::mutex m_mutex;

    std::wstring m_id;
    EDataFlow m_dataFlow = eRender;
    DWORD m_state = DEVICE_STATE_ACTIVE;
    bool m_returnNullId = false;

    ComRef<FakePropertyStore> m_propertyStore;
    ComRef<FakeAudioEndpointVolume> m_endpointVolume;
    ComRef<FakeAudioMeterInformation> m_meter;
    ComRef<FakeAudioSessionManager2> m_sessionManager;
    std::vector<ComRef<FakeAudioSessionControl>> m_trackedSessions;
};

class FakeDeviceCollection : public IMMDeviceCollection
{
public:
    FakeDeviceCollection(
        std::vector<ComRef<FakeDevice>> devices,
        std::atomic<int> *liveCounter = nullptr,
        HRESULT getCountError = S_OK,
        HRESULT itemError = S_OK);
    virtual ~FakeDeviceCollection();

    // IUnknown
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppvObject) override;
    ULONG STDMETHODCALLTYPE AddRef() override;
    ULONG STDMETHODCALLTYPE Release() override;

    // IMMDeviceCollection
    HRESULT STDMETHODCALLTYPE GetCount(UINT *pcDevices) override;
    HRESULT STDMETHODCALLTYPE Item(UINT nDevice, IMMDevice **ppDevice) override;

    LONG refCount() const { return m_refs.refCount(); }
    bool hadEarlyRelease() const { return m_refs.hadEarlyRelease(); }

private:
    RefCountTracker m_refs;
    std::vector<ComRef<FakeDevice>> m_devices;
    std::atomic<int> *m_liveCounter = nullptr;
    HRESULT m_getCountError = S_OK;
    HRESULT m_itemError = S_OK;
};

class FakeDeviceEnumerator : public IMMDeviceEnumerator
{
public:
    FakeDeviceEnumerator() = default;
    virtual ~FakeDeviceEnumerator();

    // IUnknown
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppvObject) override;
    ULONG STDMETHODCALLTYPE AddRef() override;
    ULONG STDMETHODCALLTYPE Release() override;

    // IMMDeviceEnumerator
    HRESULT STDMETHODCALLTYPE EnumAudioEndpoints(EDataFlow dataFlow, DWORD dwStateMask, IMMDeviceCollection **ppDevices) override;
    HRESULT STDMETHODCALLTYPE GetDefaultAudioEndpoint(EDataFlow dataFlow, ERole role, IMMDevice **ppEndpoint) override;
    HRESULT STDMETHODCALLTYPE GetDevice(LPCWSTR pwstrId, IMMDevice **ppDevice) override;
    HRESULT STDMETHODCALLTYPE RegisterEndpointNotificationCallback(IMMNotificationClient *pClient) override;
    HRESULT STDMETHODCALLTYPE UnregisterEndpointNotificationCallback(IMMNotificationClient *pClient) override;

    // Test configuration
    void addDevice(const ComRef<FakeDevice> &device, bool makeDefault = false);
    void removeDevice(const std::wstring &id);
    void setDefaultRenderDevice(const std::wstring &id);
    void clearDefaultRenderDevice();
    void setCollectionErrors(HRESULT getCountError, HRESULT itemError);
    FaultInjector &faults() { return m_faults; }

    // Notification inspection & event firing
    size_t clientCount() const;
    std::vector<ComRef<IMMNotificationClient>> clients() const;
    std::vector<HRESULT> fireDefaultDeviceChanged(EDataFlow flow, ERole role, LPCWSTR deviceId);
    std::vector<HRESULT> fireDeviceAdded(LPCWSTR deviceId);
    std::vector<HRESULT> fireDeviceRemoved(LPCWSTR deviceId);
    std::vector<HRESULT> fireDeviceStateChanged(LPCWSTR deviceId, DWORD newState);
    std::vector<HRESULT> firePropertyValueChanged(LPCWSTR deviceId, const PROPERTYKEY &key);

    // Reference count & leak verification
    LONG refCount() const { return m_refs.refCount(); }
    bool hadEarlyRelease() const { return m_refs.hadEarlyRelease(); }
    int liveCollectionCount() const { return m_liveCollections.load(); }
    bool allRefCountsAtBaseline() const;
    bool allCallbacksUnregistered() const;

private:
    RefCountTracker m_refs;
    FaultInjector m_faults;
    mutable std::mutex m_mutex;

    std::vector<ComRef<FakeDevice>> m_devices;
    std::wstring m_defaultRenderConsoleId;
    HRESULT m_collectionGetCountError = S_OK;
    HRESULT m_collectionItemError = S_OK;
    std::atomic<int> m_liveCollections{0};
    std::vector<IMMNotificationClient *> m_clients;
};

} // namespace vmx::test
