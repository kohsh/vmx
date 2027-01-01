/* ==== Application Includes =============================================== */
#include "WindowsFakeAudio.h"

/* ==== Standard Library Includes ========================================== */
#include <algorithm>
#include <cstring>

namespace vmx::test
{

/* ==== ScopedLogCapture =================================================== */
ScopedLogCapture::ScopedLogCapture()
{
    setLogHandler([this](LogLevel level, const std::string &component, const std::string &message)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_entries.push_back({ level, component, message });
    });
}

ScopedLogCapture::~ScopedLogCapture()
{
    setLogHandler(nullptr);
}

std::vector<ScopedLogCapture::Entry>
ScopedLogCapture::entries() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_entries;
}

size_t
ScopedLogCapture::count(LogLevel level, const std::string &component, const std::string &substring) const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    size_t total = 0;
    for (const auto &entry : m_entries)
    {
        if (entry.level == level &&
            entry.component == component &&
            (substring.empty() || entry.message.find(substring) != std::string::npos))
        {
            ++total;
        }
    }
    return total;
}

bool
ScopedLogCapture::contains(LogLevel level, const std::string &component, const std::string &substring) const
{
    return count(level, component, substring) > 0;
}

void
ScopedLogCapture::clear()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_entries.clear();
}

/* ==== FaultInjector ====================================================== */
void
FaultInjector::fail(const std::string &method, HRESULT hr)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_rules[method] = Rule{ hr, 0, -1 };
}

void
FaultInjector::failOnce(const std::string &method, HRESULT hr, int skipCalls)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_rules[method] = Rule{ hr, skipCalls, 1 };
}

void
FaultInjector::clear(const std::string &method)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_rules.erase(method);
}

void
FaultInjector::clearAll()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_rules.clear();
}

HRESULT
FaultInjector::check(const std::string &method)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    ++m_calls[method];
    auto it = m_rules.find(method);
    if (it == m_rules.end())
    {
        return S_OK;
    }
    Rule &rule = it->second;
    if (rule.skipRemaining > 0)
    {
        --rule.skipRemaining;
        return S_OK;
    }
    if (rule.failRemaining == 0)
    {
        return S_OK;
    }
    if (rule.failRemaining > 0)
    {
        --rule.failRemaining;
    }
    return rule.hr;
}

int
FaultInjector::callCount(const std::string &method) const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    auto it = m_calls.find(method);
    return it == m_calls.end() ? 0 : it->second;
}

/* ==== Utility Functions ================================================== */
LPWSTR
allocCoTaskMemString(const std::wstring &value)
{
    const size_t bytes = (value.size() + 1) * sizeof(wchar_t);
    auto *buffer = static_cast<LPWSTR>(CoTaskMemAlloc(bytes));
    if (buffer)
    {
        std::memcpy(buffer, value.c_str(), bytes);
    }
    return buffer;
}

/* ==== RefCountTracker ==================================================== */
LONG
RefCountTracker::addRef()
{
    m_addRefCalls.fetch_add(1, std::memory_order_relaxed);
    return m_ref.fetch_add(1, std::memory_order_acq_rel) + 1;
}

LONG
RefCountTracker::release()
{
    m_releaseCalls.fetch_add(1, std::memory_order_relaxed);
    const LONG updated = m_ref.fetch_sub(1, std::memory_order_acq_rel) - 1;
    if (updated < 0)
    {
        m_earlyRelease.store(true, std::memory_order_release);
    }
    return updated;
}

LONG
RefCountTracker::refCount() const
{
    return m_ref.load(std::memory_order_acquire);
}

LONG
RefCountTracker::addRefCalls() const
{
    return m_addRefCalls.load(std::memory_order_relaxed);
}

LONG
RefCountTracker::releaseCalls() const
{
    return m_releaseCalls.load(std::memory_order_relaxed);
}

bool
RefCountTracker::hadEarlyRelease() const
{
    return m_earlyRelease.load(std::memory_order_acquire);
}

/* ==== FakePropertyStore ================================================== */
bool
FakePropertyStore::KeyLess::operator()(const PROPERTYKEY &a, const PROPERTYKEY &b) const
{
    const int cmp = std::memcmp(&a.fmtid, &b.fmtid, sizeof(GUID));
    if (cmp != 0)
    {
        return cmp < 0;
    }
    return a.pid < b.pid;
}

FakePropertyStore::FakePropertyStore() = default;

HRESULT STDMETHODCALLTYPE
FakePropertyStore::QueryInterface(REFIID riid, void **ppvObject)
{
    if (!ppvObject)
    {
        return E_POINTER;
    }
    if (riid == IID_IUnknown || riid == __uuidof(IPropertyStore))
    {
        AddRef();
        *ppvObject = static_cast<IPropertyStore *>(this);
        return S_OK;
    }
    *ppvObject = nullptr;
    return E_NOINTERFACE;
}

ULONG STDMETHODCALLTYPE
FakePropertyStore::AddRef()
{
    return static_cast<ULONG>(m_refs.addRef());
}

ULONG STDMETHODCALLTYPE
FakePropertyStore::Release()
{
    const LONG ref = m_refs.release();
    if (ref == 0)
    {
        delete this;
    }
    return static_cast<ULONG>(ref);
}

HRESULT STDMETHODCALLTYPE
FakePropertyStore::GetCount(DWORD *cProps)
{
    if (const HRESULT hr = m_faults.check("GetCount"); FAILED(hr))
    {
        return hr;
    }
    if (!cProps)
    {
        return E_POINTER;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    *cProps = static_cast<DWORD>(m_values.size());
    return S_OK;
}

HRESULT STDMETHODCALLTYPE
FakePropertyStore::GetAt(DWORD iProp, PROPERTYKEY *pkey)
{
    if (const HRESULT hr = m_faults.check("GetAt"); FAILED(hr))
    {
        return hr;
    }
    if (!pkey)
    {
        return E_POINTER;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    if (iProp >= m_values.size())
    {
        return E_INVALIDARG;
    }
    auto it = m_values.begin();
    std::advance(it, iProp);
    *pkey = it->first;
    return S_OK;
}

HRESULT STDMETHODCALLTYPE
FakePropertyStore::GetValue(REFPROPERTYKEY key, PROPVARIANT *pv)
{
    if (const HRESULT hr = m_faults.check("GetValue"); FAILED(hr))
    {
        return hr;
    }
    if (!pv)
    {
        return E_POINTER;
    }
    PropVariantInit(pv);
    std::lock_guard<std::mutex> lock(m_mutex);
    auto it = m_values.find(key);
    if (it == m_values.end())
    {
        return S_OK;
    }
    pv->vt = it->second.vt;
    if (it->second.vt == VT_LPWSTR)
    {
        pv->pwszVal = allocCoTaskMemString(it->second.strVal);
        if (!pv->pwszVal)
        {
            pv->vt = VT_EMPTY;
            return E_OUTOFMEMORY;
        }
    }
    else if (it->second.vt == VT_UI4)
    {
        pv->ulVal = it->second.ulVal;
    }
    return S_OK;
}

HRESULT STDMETHODCALLTYPE
FakePropertyStore::SetValue(REFPROPERTYKEY key, REFPROPVARIANT propvar)
{
    if (const HRESULT hr = m_faults.check("SetValue"); FAILED(hr))
    {
        return hr;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    StoredValue val;
    val.vt = propvar.vt;
    if (propvar.vt == VT_LPWSTR && propvar.pwszVal)
    {
        val.strVal = propvar.pwszVal;
    }
    else if (propvar.vt == VT_UI4)
    {
        val.ulVal = propvar.ulVal;
    }
    m_values[key] = std::move(val);
    return S_OK;
}

HRESULT STDMETHODCALLTYPE
FakePropertyStore::Commit()
{
    return m_faults.check("Commit");
}

void
FakePropertyStore::setString(const PROPERTYKEY &key, const std::wstring &value)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_values[key] = StoredValue{ VT_LPWSTR, value, 0 };
}

void
FakePropertyStore::setEmpty(const PROPERTYKEY &key)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_values[key] = StoredValue{ VT_EMPTY, L"", 0 };
}

void
FakePropertyStore::setUInt32(const PROPERTYKEY &key, uint32_t value)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_values[key] = StoredValue{ VT_UI4, L"", value };
}

void
FakePropertyStore::setDeviceDesc(const std::wstring &value)
{
    setString(PKEY_Device_DeviceDesc, value);
}

void
FakePropertyStore::setFriendlyName(const std::wstring &value)
{
    setString(PKEY_Device_FriendlyName, value);
}

/* ==== FakeAudioMeterInformation ========================================== */
FakeAudioMeterInformation::FakeAudioMeterInformation(float initialPeak)
  : m_peak(initialPeak)
{
}

HRESULT STDMETHODCALLTYPE
FakeAudioMeterInformation::QueryInterface(REFIID riid, void **ppvObject)
{
    if (!ppvObject)
    {
        return E_POINTER;
    }
    if (riid == IID_IUnknown || riid == __uuidof(IAudioMeterInformation))
    {
        AddRef();
        *ppvObject = static_cast<IAudioMeterInformation *>(this);
        return S_OK;
    }
    *ppvObject = nullptr;
    return E_NOINTERFACE;
}

ULONG STDMETHODCALLTYPE
FakeAudioMeterInformation::AddRef()
{
    return static_cast<ULONG>(m_refs.addRef());
}

ULONG STDMETHODCALLTYPE
FakeAudioMeterInformation::Release()
{
    const LONG ref = m_refs.release();
    if (ref == 0)
    {
        delete this;
    }
    return static_cast<ULONG>(ref);
}

HRESULT STDMETHODCALLTYPE
FakeAudioMeterInformation::GetPeakValue(float *pfPeak)
{
    if (const HRESULT hr = m_faults.check("GetPeakValue"); FAILED(hr))
    {
        return hr;
    }
    if (!pfPeak)
    {
        return E_POINTER;
    }
    *pfPeak = m_peak.load(std::memory_order_acquire);
    return S_OK;
}

HRESULT STDMETHODCALLTYPE
FakeAudioMeterInformation::GetMeteringChannelCount(UINT *pnChannelCount)
{
    if (!pnChannelCount)
    {
        return E_POINTER;
    }
    *pnChannelCount = 2;
    return S_OK;
}

HRESULT STDMETHODCALLTYPE
FakeAudioMeterInformation::GetChannelsPeakValues(UINT32 u32ChannelCount, float *afPeakValues)
{
    if (!afPeakValues)
    {
        return E_POINTER;
    }
    const float peak = m_peak.load(std::memory_order_acquire);
    for (UINT32 i = 0; i < u32ChannelCount; ++i)
    {
        afPeakValues[i] = peak;
    }
    return S_OK;
}

HRESULT STDMETHODCALLTYPE
FakeAudioMeterInformation::QueryHardwareSupport(DWORD *pdwHardwareSupportMask)
{
    if (!pdwHardwareSupportMask)
    {
        return E_POINTER;
    }
    *pdwHardwareSupportMask = 0;
    return S_OK;
}

void
FakeAudioMeterInformation::setPeak(float peak)
{
    m_peak.store(peak, std::memory_order_release);
}

float
FakeAudioMeterInformation::peak() const
{
    return m_peak.load(std::memory_order_acquire);
}

/* ==== FakeSimpleAudioVolume ============================================== */
FakeSimpleAudioVolume::FakeSimpleAudioVolume(float initialVolume, bool initialMuted)
  : m_volume(initialVolume),
    m_muted(initialMuted)
{
}

HRESULT STDMETHODCALLTYPE
FakeSimpleAudioVolume::QueryInterface(REFIID riid, void **ppvObject)
{
    if (!ppvObject)
    {
        return E_POINTER;
    }
    if (riid == IID_IUnknown || riid == __uuidof(ISimpleAudioVolume))
    {
        AddRef();
        *ppvObject = static_cast<ISimpleAudioVolume *>(this);
        return S_OK;
    }
    *ppvObject = nullptr;
    return E_NOINTERFACE;
}

ULONG STDMETHODCALLTYPE
FakeSimpleAudioVolume::AddRef()
{
    return static_cast<ULONG>(m_refs.addRef());
}

ULONG STDMETHODCALLTYPE
FakeSimpleAudioVolume::Release()
{
    const LONG ref = m_refs.release();
    if (ref == 0)
    {
        delete this;
    }
    return static_cast<ULONG>(ref);
}

HRESULT STDMETHODCALLTYPE
FakeSimpleAudioVolume::SetMasterVolume(float fLevel, LPCGUID EventContext)
{
    (void)EventContext;
    if (const HRESULT hr = m_faults.check("SetMasterVolume"); FAILED(hr))
    {
        return hr;
    }
    if (fLevel < 0.0f || fLevel > 1.0f)
    {
        return E_INVALIDARG;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    m_volume = fLevel;
    return S_OK;
}

HRESULT STDMETHODCALLTYPE
FakeSimpleAudioVolume::GetMasterVolume(float *pfLevel)
{
    if (const HRESULT hr = m_faults.check("GetMasterVolume"); FAILED(hr))
    {
        return hr;
    }
    if (!pfLevel)
    {
        return E_POINTER;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    *pfLevel = m_volume;
    return S_OK;
}

HRESULT STDMETHODCALLTYPE
FakeSimpleAudioVolume::SetMute(const BOOL bMute, LPCGUID EventContext)
{
    (void)EventContext;
    if (const HRESULT hr = m_faults.check("SetMute"); FAILED(hr))
    {
        return hr;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    m_muted = (bMute != FALSE);
    return S_OK;
}

HRESULT STDMETHODCALLTYPE
FakeSimpleAudioVolume::GetMute(BOOL *pbMute)
{
    if (const HRESULT hr = m_faults.check("GetMute"); FAILED(hr))
    {
        return hr;
    }
    if (!pbMute)
    {
        return E_POINTER;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    *pbMute = m_muted ? TRUE : FALSE;
    return S_OK;
}

void
FakeSimpleAudioVolume::setVolume(float volume)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_volume = volume;
}

float
FakeSimpleAudioVolume::volume() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_volume;
}

void
FakeSimpleAudioVolume::setMuted(bool muted)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_muted = muted;
}

bool
FakeSimpleAudioVolume::muted() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_muted;
}

/* ==== FakeAudioSessionControl ============================================ */
FakeAudioSessionControl::FakeAudioSessionControl(
    std::wstring instanceId,
    std::wstring displayName,
    DWORD processId,
    bool systemSounds)
  : m_instanceId(std::move(instanceId)),
    m_displayName(std::move(displayName)),
    m_processId(processId),
    m_systemSounds(systemSounds),
    m_simpleVolume(makeFake<FakeSimpleAudioVolume>()),
    m_meter(makeFake<FakeAudioMeterInformation>())
{
}

FakeAudioSessionControl::~FakeAudioSessionControl()
{
    m_listeners.clear();
}

HRESULT STDMETHODCALLTYPE
FakeAudioSessionControl::QueryInterface(REFIID riid, void **ppvObject)
{
    if (!ppvObject)
    {
        return E_POINTER;
    }
    *ppvObject = nullptr;
    if (riid == IID_IUnknown || riid == __uuidof(IAudioSessionControl))
    {
        AddRef();
        *ppvObject = static_cast<IAudioSessionControl *>(this);
        return S_OK;
    }
    if (riid == __uuidof(IAudioSessionControl2))
    {
        if (const HRESULT hr = m_faults.check("QueryInterface_IAudioSessionControl2"); FAILED(hr))
        {
            return hr;
        }
        AddRef();
        *ppvObject = static_cast<IAudioSessionControl2 *>(this);
        return S_OK;
    }
    if (riid == __uuidof(ISimpleAudioVolume))
    {
        if (const HRESULT hr = m_faults.check("QueryInterface_ISimpleAudioVolume"); FAILED(hr))
        {
            return hr;
        }
        m_simpleVolume->AddRef();
        *ppvObject = static_cast<ISimpleAudioVolume *>(m_simpleVolume.get());
        return S_OK;
    }
    if (riid == __uuidof(IAudioMeterInformation))
    {
        if (const HRESULT hr = m_faults.check("QueryInterface_IAudioMeterInformation"); FAILED(hr))
        {
            return hr;
        }
        m_meter->AddRef();
        *ppvObject = static_cast<IAudioMeterInformation *>(m_meter.get());
        return S_OK;
    }
    return E_NOINTERFACE;
}

ULONG STDMETHODCALLTYPE
FakeAudioSessionControl::AddRef()
{
    return static_cast<ULONG>(m_refs.addRef());
}

ULONG STDMETHODCALLTYPE
FakeAudioSessionControl::Release()
{
    const LONG ref = m_refs.release();
    if (ref == 0)
    {
        delete this;
    }
    return static_cast<ULONG>(ref);
}

HRESULT STDMETHODCALLTYPE
FakeAudioSessionControl::GetState(AudioSessionState *pRetVal)
{
    if (const HRESULT hr = m_faults.check("GetState"); FAILED(hr))
    {
        return hr;
    }
    if (!pRetVal)
    {
        return E_POINTER;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    *pRetVal = m_state;
    return S_OK;
}

HRESULT STDMETHODCALLTYPE
FakeAudioSessionControl::GetDisplayName(LPWSTR *pRetVal)
{
    if (const HRESULT hr = m_faults.check("GetDisplayName"); FAILED(hr))
    {
        return hr;
    }
    if (!pRetVal)
    {
        return E_POINTER;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_returnNullDisplayName)
    {
        *pRetVal = nullptr;
        return S_OK;
    }
    *pRetVal = allocCoTaskMemString(m_displayName);
    return *pRetVal ? S_OK : E_OUTOFMEMORY;
}

HRESULT STDMETHODCALLTYPE
FakeAudioSessionControl::SetDisplayName(LPCWSTR Value, LPCGUID EventContext)
{
    (void)EventContext;
    if (const HRESULT hr = m_faults.check("SetDisplayName"); FAILED(hr))
    {
        return hr;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    m_displayName = Value ? Value : L"";
    return S_OK;
}

HRESULT STDMETHODCALLTYPE
FakeAudioSessionControl::GetIconPath(LPWSTR *pRetVal)
{
    if (const HRESULT hr = m_faults.check("GetIconPath"); FAILED(hr))
    {
        return hr;
    }
    if (!pRetVal)
    {
        return E_POINTER;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_returnNullIconPath)
    {
        *pRetVal = nullptr;
        return S_OK;
    }
    *pRetVal = allocCoTaskMemString(m_iconPath);
    return *pRetVal ? S_OK : E_OUTOFMEMORY;
}

HRESULT STDMETHODCALLTYPE
FakeAudioSessionControl::SetIconPath(LPCWSTR Value, LPCGUID EventContext)
{
    (void)EventContext;
    if (const HRESULT hr = m_faults.check("SetIconPath"); FAILED(hr))
    {
        return hr;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    m_iconPath = Value ? Value : L"";
    return S_OK;
}

HRESULT STDMETHODCALLTYPE
FakeAudioSessionControl::GetGroupingParam(GUID *pRetVal)
{
    if (!pRetVal)
    {
        return E_POINTER;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    *pRetVal = m_groupingParam;
    return S_OK;
}

HRESULT STDMETHODCALLTYPE
FakeAudioSessionControl::SetGroupingParam(LPCGUID Override, LPCGUID EventContext)
{
    (void)EventContext;
    if (!Override)
    {
        return E_POINTER;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    m_groupingParam = *Override;
    return S_OK;
}

HRESULT STDMETHODCALLTYPE
FakeAudioSessionControl::RegisterAudioSessionNotification(IAudioSessionEvents *NewNotifications)
{
    if (const HRESULT hr = m_faults.check("RegisterAudioSessionNotification"); FAILED(hr))
    {
        return hr;
    }
    if (!NewNotifications)
    {
        return E_POINTER;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    m_listeners.push_back(NewNotifications);
    return S_OK;
}

HRESULT STDMETHODCALLTYPE
FakeAudioSessionControl::UnregisterAudioSessionNotification(IAudioSessionEvents *NewNotifications)
{
    if (const HRESULT hr = m_faults.check("UnregisterAudioSessionNotification"); FAILED(hr))
    {
        return hr;
    }
    if (!NewNotifications)
    {
        return E_POINTER;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    auto it = std::find(m_listeners.begin(), m_listeners.end(), NewNotifications);
    if (it == m_listeners.end())
    {
        return E_NOTFOUND;
    }
    m_listeners.erase(it);
    return S_OK;
}

HRESULT STDMETHODCALLTYPE
FakeAudioSessionControl::GetSessionIdentifier(LPWSTR *pRetVal)
{
    if (const HRESULT hr = m_faults.check("GetSessionIdentifier"); FAILED(hr))
    {
        return hr;
    }
    if (!pRetVal)
    {
        return E_POINTER;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    *pRetVal = allocCoTaskMemString(m_instanceId);
    return *pRetVal ? S_OK : E_OUTOFMEMORY;
}

HRESULT STDMETHODCALLTYPE
FakeAudioSessionControl::GetSessionInstanceIdentifier(LPWSTR *pRetVal)
{
    if (const HRESULT hr = m_faults.check("GetSessionInstanceIdentifier"); FAILED(hr))
    {
        return hr;
    }
    if (!pRetVal)
    {
        return E_POINTER;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_returnNullInstanceId)
    {
        *pRetVal = nullptr;
        return S_OK;
    }
    *pRetVal = allocCoTaskMemString(m_instanceId);
    return *pRetVal ? S_OK : E_OUTOFMEMORY;
}

HRESULT STDMETHODCALLTYPE
FakeAudioSessionControl::GetProcessId(DWORD *pRetVal)
{
    if (const HRESULT hr = m_faults.check("GetProcessId"); FAILED(hr))
    {
        return hr;
    }
    if (!pRetVal)
    {
        return E_POINTER;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    *pRetVal = m_processId;
    return S_OK;
}

HRESULT STDMETHODCALLTYPE
FakeAudioSessionControl::IsSystemSoundsSession()
{
    if (const HRESULT hr = m_faults.check("IsSystemSoundsSession"); FAILED(hr))
    {
        return hr;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_systemSounds ? S_OK : S_FALSE;
}

HRESULT STDMETHODCALLTYPE
FakeAudioSessionControl::SetDuckingPreference(BOOL optOut)
{
    (void)optOut;
    return S_OK;
}

void
FakeAudioSessionControl::setState(AudioSessionState state)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_state = state;
}

void
FakeAudioSessionControl::setDisplayName(std::wstring name)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_displayName = std::move(name);
}

void
FakeAudioSessionControl::setIconPath(std::wstring path)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_iconPath = std::move(path);
}

void
FakeAudioSessionControl::setProcessId(DWORD pid)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_processId = pid;
}

void
FakeAudioSessionControl::setSystemSounds(bool systemSounds)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_systemSounds = systemSounds;
}

void
FakeAudioSessionControl::setReturnNullDisplayName(bool value)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_returnNullDisplayName = value;
}

void
FakeAudioSessionControl::setReturnNullIconPath(bool value)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_returnNullIconPath = value;
}

void
FakeAudioSessionControl::setReturnNullInstanceId(bool value)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_returnNullInstanceId = value;
}

size_t
FakeAudioSessionControl::listenerCount() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_listeners.size();
}

std::vector<ComRef<IAudioSessionEvents>>
FakeAudioSessionControl::listeners() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    std::vector<ComRef<IAudioSessionEvents>> snapshot;
    snapshot.reserve(m_listeners.size());
    for (auto *listener : m_listeners)
    {
        snapshot.emplace_back(listener, true);
    }
    return snapshot;
}

std::vector<HRESULT>
FakeAudioSessionControl::fireDisplayNameChanged(LPCWSTR newName)
{
    std::vector<HRESULT> results;
    for (auto &listener : listeners())
    {
        results.push_back(listener->OnDisplayNameChanged(newName, nullptr));
    }
    return results;
}

std::vector<HRESULT>
FakeAudioSessionControl::fireIconPathChanged(LPCWSTR newIconPath)
{
    std::vector<HRESULT> results;
    for (auto &listener : listeners())
    {
        results.push_back(listener->OnIconPathChanged(newIconPath, nullptr));
    }
    return results;
}

std::vector<HRESULT>
FakeAudioSessionControl::fireSimpleVolumeChanged(float newVolume, BOOL newMute)
{
    std::vector<HRESULT> results;
    for (auto &listener : listeners())
    {
        results.push_back(listener->OnSimpleVolumeChanged(newVolume, newMute, nullptr));
    }
    return results;
}

std::vector<HRESULT>
FakeAudioSessionControl::fireChannelVolumeChanged(DWORD channelCount, float channels[], DWORD changedChannel)
{
    std::vector<HRESULT> results;
    for (auto &listener : listeners())
    {
        results.push_back(listener->OnChannelVolumeChanged(channelCount, channels, changedChannel, nullptr));
    }
    return results;
}

std::vector<HRESULT>
FakeAudioSessionControl::fireGroupingParamChanged(LPCGUID groupingParam)
{
    std::vector<HRESULT> results;
    for (auto &listener : listeners())
    {
        results.push_back(listener->OnGroupingParamChanged(groupingParam, nullptr));
    }
    return results;
}

std::vector<HRESULT>
FakeAudioSessionControl::fireStateChanged(AudioSessionState newState)
{
    setState(newState);
    std::vector<HRESULT> results;
    for (auto &listener : listeners())
    {
        results.push_back(listener->OnStateChanged(newState));
    }
    return results;
}

std::vector<HRESULT>
FakeAudioSessionControl::fireSessionDisconnected(AudioSessionDisconnectReason reason)
{
    std::vector<HRESULT> results;
    for (auto &listener : listeners())
    {
        results.push_back(listener->OnSessionDisconnected(reason));
    }
    return results;
}

bool
FakeAudioSessionControl::allRefCountsAtBaseline() const
{
    return !hadEarlyRelease() &&
           !m_simpleVolume->hadEarlyRelease() &&
           !m_meter->hadEarlyRelease() &&
           m_simpleVolume->refCount() == 1 &&
           m_meter->refCount() == 1;
}

bool
FakeAudioSessionControl::allCallbacksUnregistered() const
{
    return listenerCount() == 0;
}

/* ==== FakeAudioSessionEnumerator ========================================= */
HRESULT STDMETHODCALLTYPE
FakeAudioSessionEnumerator::QueryInterface(REFIID riid, void **ppvObject)
{
    if (!ppvObject)
    {
        return E_POINTER;
    }
    if (riid == IID_IUnknown || riid == __uuidof(IAudioSessionEnumerator))
    {
        AddRef();
        *ppvObject = static_cast<IAudioSessionEnumerator *>(this);
        return S_OK;
    }
    *ppvObject = nullptr;
    return E_NOINTERFACE;
}

ULONG STDMETHODCALLTYPE
FakeAudioSessionEnumerator::AddRef()
{
    return static_cast<ULONG>(m_refs.addRef());
}

ULONG STDMETHODCALLTYPE
FakeAudioSessionEnumerator::Release()
{
    const LONG ref = m_refs.release();
    if (ref == 0)
    {
        delete this;
    }
    return static_cast<ULONG>(ref);
}

HRESULT STDMETHODCALLTYPE
FakeAudioSessionEnumerator::GetCount(int *SessionCount)
{
    if (const HRESULT hr = m_faults.check("GetCount"); FAILED(hr))
    {
        return hr;
    }
    if (!SessionCount)
    {
        return E_POINTER;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    *SessionCount = static_cast<int>(m_sessions.size());
    return S_OK;
}

HRESULT STDMETHODCALLTYPE
FakeAudioSessionEnumerator::GetSession(int SessionCount, IAudioSessionControl **Session)
{
    if (const HRESULT hr = m_faults.check("GetSession"); FAILED(hr))
    {
        return hr;
    }
    if (!Session)
    {
        return E_POINTER;
    }
    *Session = nullptr;
    std::lock_guard<std::mutex> lock(m_mutex);
    if (SessionCount < 0 || static_cast<size_t>(SessionCount) >= m_sessions.size())
    {
        return E_INVALIDARG;
    }
    FakeAudioSessionControl *entry = m_sessions[static_cast<size_t>(SessionCount)].get();
    entry->AddRef();
    *Session = entry;
    return S_OK;
}

void
FakeAudioSessionEnumerator::addSession(const ComRef<FakeAudioSessionControl> &session)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_sessions.push_back(session);
}

void
FakeAudioSessionEnumerator::clearSessions()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_sessions.clear();
}

/* ==== FakeAudioSessionManager2 =========================================== */
FakeAudioSessionManager2::FakeAudioSessionManager2()
  : m_enumerator(makeFake<FakeAudioSessionEnumerator>())
{
}

FakeAudioSessionManager2::~FakeAudioSessionManager2()
{
    m_notifications.clear();
}

HRESULT STDMETHODCALLTYPE
FakeAudioSessionManager2::QueryInterface(REFIID riid, void **ppvObject)
{
    if (!ppvObject)
    {
        return E_POINTER;
    }
    if (riid == IID_IUnknown || riid == __uuidof(IAudioSessionManager) || riid == __uuidof(IAudioSessionManager2))
    {
        AddRef();
        *ppvObject = static_cast<IAudioSessionManager2 *>(this);
        return S_OK;
    }
    *ppvObject = nullptr;
    return E_NOINTERFACE;
}

ULONG STDMETHODCALLTYPE
FakeAudioSessionManager2::AddRef()
{
    return static_cast<ULONG>(m_refs.addRef());
}

ULONG STDMETHODCALLTYPE
FakeAudioSessionManager2::Release()
{
    const LONG ref = m_refs.release();
    if (ref == 0)
    {
        delete this;
    }
    return static_cast<ULONG>(ref);
}

HRESULT STDMETHODCALLTYPE
FakeAudioSessionManager2::GetAudioSessionControl(LPCGUID AudioSessionGuid, DWORD StreamFlags, IAudioSessionControl **SessionControl)
{
    (void)AudioSessionGuid;
    (void)StreamFlags;
    if (SessionControl)
    {
        *SessionControl = nullptr;
    }
    return E_NOTIMPL;
}

HRESULT STDMETHODCALLTYPE
FakeAudioSessionManager2::GetSimpleAudioVolume(LPCGUID AudioSessionGuid, DWORD StreamFlags, ISimpleAudioVolume **AudioVolume)
{
    (void)AudioSessionGuid;
    (void)StreamFlags;
    if (AudioVolume)
    {
        *AudioVolume = nullptr;
    }
    return E_NOTIMPL;
}

HRESULT STDMETHODCALLTYPE
FakeAudioSessionManager2::GetSessionEnumerator(IAudioSessionEnumerator **SessionEnum)
{
    if (const HRESULT hr = m_faults.check("GetSessionEnumerator"); FAILED(hr))
    {
        return hr;
    }
    if (!SessionEnum)
    {
        return E_POINTER;
    }
    m_enumerator->AddRef();
    *SessionEnum = m_enumerator.get();
    return S_OK;
}

HRESULT STDMETHODCALLTYPE
FakeAudioSessionManager2::RegisterSessionNotification(IAudioSessionNotification *SessionNotification)
{
    if (const HRESULT hr = m_faults.check("RegisterSessionNotification"); FAILED(hr))
    {
        return hr;
    }
    if (!SessionNotification)
    {
        return E_POINTER;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    m_notifications.push_back(SessionNotification);
    return S_OK;
}

HRESULT STDMETHODCALLTYPE
FakeAudioSessionManager2::UnregisterSessionNotification(IAudioSessionNotification *SessionNotification)
{
    if (const HRESULT hr = m_faults.check("UnregisterSessionNotification"); FAILED(hr))
    {
        return hr;
    }
    if (!SessionNotification)
    {
        return E_POINTER;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    auto it = std::find(m_notifications.begin(), m_notifications.end(), SessionNotification);
    if (it == m_notifications.end())
    {
        return E_NOTFOUND;
    }
    m_notifications.erase(it);
    return S_OK;
}

HRESULT STDMETHODCALLTYPE
FakeAudioSessionManager2::RegisterDuckNotification(LPCWSTR sessionID, IAudioVolumeDuckNotification *duckNotification)
{
    (void)sessionID;
    (void)duckNotification;
    return E_NOTIMPL;
}

HRESULT STDMETHODCALLTYPE
FakeAudioSessionManager2::UnregisterDuckNotification(IAudioVolumeDuckNotification *duckNotification)
{
    (void)duckNotification;
    return E_NOTIMPL;
}

size_t
FakeAudioSessionManager2::notificationCount() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_notifications.size();
}

std::vector<ComRef<IAudioSessionNotification>>
FakeAudioSessionManager2::notifications() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    std::vector<ComRef<IAudioSessionNotification>> snapshot;
    snapshot.reserve(m_notifications.size());
    for (auto *notification : m_notifications)
    {
        snapshot.emplace_back(notification, true);
    }
    return snapshot;
}

std::vector<HRESULT>
FakeAudioSessionManager2::fireSessionCreated(IAudioSessionControl *newSession)
{
    std::vector<HRESULT> results;
    for (auto &notification : notifications())
    {
        results.push_back(notification->OnSessionCreated(newSession));
    }
    return results;
}

/* ==== FakeAudioEndpointVolume ============================================ */
FakeAudioEndpointVolume::FakeAudioEndpointVolume(float initialVolume, bool initialMuted)
  : m_volume(initialVolume),
    m_muted(initialMuted)
{
}

FakeAudioEndpointVolume::~FakeAudioEndpointVolume()
{
    m_callbacks.clear();
}

HRESULT STDMETHODCALLTYPE
FakeAudioEndpointVolume::QueryInterface(REFIID riid, void **ppvObject)
{
    if (!ppvObject)
    {
        return E_POINTER;
    }
    if (riid == IID_IUnknown || riid == __uuidof(IAudioEndpointVolume))
    {
        AddRef();
        *ppvObject = static_cast<IAudioEndpointVolume *>(this);
        return S_OK;
    }
    *ppvObject = nullptr;
    return E_NOINTERFACE;
}

ULONG STDMETHODCALLTYPE
FakeAudioEndpointVolume::AddRef()
{
    return static_cast<ULONG>(m_refs.addRef());
}

ULONG STDMETHODCALLTYPE
FakeAudioEndpointVolume::Release()
{
    const LONG ref = m_refs.release();
    if (ref == 0)
    {
        delete this;
    }
    return static_cast<ULONG>(ref);
}

HRESULT STDMETHODCALLTYPE
FakeAudioEndpointVolume::RegisterControlChangeNotify(IAudioEndpointVolumeCallback *pNotify)
{
    if (const HRESULT hr = m_faults.check("RegisterControlChangeNotify"); FAILED(hr))
    {
        return hr;
    }
    if (!pNotify)
    {
        return E_POINTER;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    m_callbacks.push_back(pNotify);
    return S_OK;
}

HRESULT STDMETHODCALLTYPE
FakeAudioEndpointVolume::UnregisterControlChangeNotify(IAudioEndpointVolumeCallback *pNotify)
{
    if (const HRESULT hr = m_faults.check("UnregisterControlChangeNotify"); FAILED(hr))
    {
        return hr;
    }
    if (!pNotify)
    {
        return E_POINTER;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    auto it = std::find(m_callbacks.begin(), m_callbacks.end(), pNotify);
    if (it == m_callbacks.end())
    {
        return E_NOTFOUND;
    }
    m_callbacks.erase(it);
    return S_OK;
}

HRESULT STDMETHODCALLTYPE
FakeAudioEndpointVolume::GetChannelCount(UINT *pnChannelCount)
{
    if (!pnChannelCount)
    {
        return E_POINTER;
    }
    *pnChannelCount = 2;
    return S_OK;
}

HRESULT STDMETHODCALLTYPE
FakeAudioEndpointVolume::SetMasterVolumeLevel(float fLevelDB, LPCGUID pguidEventContext)
{
    (void)fLevelDB;
    (void)pguidEventContext;
    return E_NOTIMPL;
}

HRESULT STDMETHODCALLTYPE
FakeAudioEndpointVolume::SetMasterVolumeLevelScalar(float fLevel, LPCGUID pguidEventContext)
{
    (void)pguidEventContext;
    if (const HRESULT hr = m_faults.check("SetMasterVolumeLevelScalar"); FAILED(hr))
    {
        return hr;
    }
    if (fLevel < 0.0f || fLevel > 1.0f)
    {
        return E_INVALIDARG;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    m_volume = fLevel;
    return S_OK;
}

HRESULT STDMETHODCALLTYPE
FakeAudioEndpointVolume::GetMasterVolumeLevel(float *pfLevelDB)
{
    (void)pfLevelDB;
    return E_NOTIMPL;
}

HRESULT STDMETHODCALLTYPE
FakeAudioEndpointVolume::GetMasterVolumeLevelScalar(float *pfLevel)
{
    if (const HRESULT hr = m_faults.check("GetMasterVolumeLevelScalar"); FAILED(hr))
    {
        return hr;
    }
    if (!pfLevel)
    {
        return E_POINTER;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    *pfLevel = m_volume;
    return S_OK;
}

HRESULT STDMETHODCALLTYPE
FakeAudioEndpointVolume::SetChannelVolumeLevel(UINT nChannel, float fLevelDB, LPCGUID pguidEventContext)
{
    (void)nChannel;
    (void)fLevelDB;
    (void)pguidEventContext;
    return E_NOTIMPL;
}

HRESULT STDMETHODCALLTYPE
FakeAudioEndpointVolume::SetChannelVolumeLevelScalar(UINT nChannel, float fLevel, LPCGUID pguidEventContext)
{
    (void)nChannel;
    (void)fLevel;
    (void)pguidEventContext;
    return E_NOTIMPL;
}

HRESULT STDMETHODCALLTYPE
FakeAudioEndpointVolume::GetChannelVolumeLevel(UINT nChannel, float *pfLevelDB)
{
    (void)nChannel;
    (void)pfLevelDB;
    return E_NOTIMPL;
}

HRESULT STDMETHODCALLTYPE
FakeAudioEndpointVolume::GetChannelVolumeLevelScalar(UINT nChannel, float *pfLevel)
{
    (void)nChannel;
    (void)pfLevel;
    return E_NOTIMPL;
}

HRESULT STDMETHODCALLTYPE
FakeAudioEndpointVolume::SetMute(BOOL bMute, LPCGUID pguidEventContext)
{
    (void)pguidEventContext;
    if (const HRESULT hr = m_faults.check("SetMute"); FAILED(hr))
    {
        return hr;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    m_muted = (bMute != FALSE);
    return S_OK;
}

HRESULT STDMETHODCALLTYPE
FakeAudioEndpointVolume::GetMute(BOOL *pbMute)
{
    if (const HRESULT hr = m_faults.check("GetMute"); FAILED(hr))
    {
        return hr;
    }
    if (!pbMute)
    {
        return E_POINTER;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    *pbMute = m_muted ? TRUE : FALSE;
    return S_OK;
}

HRESULT STDMETHODCALLTYPE
FakeAudioEndpointVolume::GetVolumeStepInfo(UINT *pnStep, UINT *pnStepCount)
{
    (void)pnStep;
    (void)pnStepCount;
    return E_NOTIMPL;
}

HRESULT STDMETHODCALLTYPE
FakeAudioEndpointVolume::VolumeStepUp(LPCGUID pguidEventContext)
{
    (void)pguidEventContext;
    return E_NOTIMPL;
}

HRESULT STDMETHODCALLTYPE
FakeAudioEndpointVolume::VolumeStepDown(LPCGUID pguidEventContext)
{
    (void)pguidEventContext;
    return E_NOTIMPL;
}

HRESULT STDMETHODCALLTYPE
FakeAudioEndpointVolume::QueryHardwareSupport(DWORD *pdwHardwareSupportMask)
{
    if (!pdwHardwareSupportMask)
    {
        return E_POINTER;
    }
    *pdwHardwareSupportMask = 0;
    return S_OK;
}

HRESULT STDMETHODCALLTYPE
FakeAudioEndpointVolume::GetVolumeRange(float *pflVolumeMindB, float *pflVolumeMaxdB, float *pflVolumeIncrementdB)
{
    (void)pflVolumeMindB;
    (void)pflVolumeMaxdB;
    (void)pflVolumeIncrementdB;
    return E_NOTIMPL;
}

void
FakeAudioEndpointVolume::setVolume(float volume)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_volume = volume;
}

float
FakeAudioEndpointVolume::volume() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_volume;
}

void
FakeAudioEndpointVolume::setMuted(bool muted)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_muted = muted;
}

bool
FakeAudioEndpointVolume::muted() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_muted;
}

size_t
FakeAudioEndpointVolume::callbackCount() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_callbacks.size();
}

std::vector<ComRef<IAudioEndpointVolumeCallback>>
FakeAudioEndpointVolume::callbacks() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    std::vector<ComRef<IAudioEndpointVolumeCallback>> snapshot;
    snapshot.reserve(m_callbacks.size());
    for (auto *callback : m_callbacks)
    {
        snapshot.emplace_back(callback, true);
    }
    return snapshot;
}

std::vector<HRESULT>
FakeAudioEndpointVolume::fireVolumeChanged(float volume, bool muted)
{
    setVolume(volume);
    setMuted(muted);

    AUDIO_VOLUME_NOTIFICATION_DATA data{};
    data.guidEventContext = GUID_NULL;
    data.bMuted = muted ? TRUE : FALSE;
    data.fMasterVolume = volume;
    data.nChannels = 1;
    data.afChannelVolumes[0] = volume;

    return fireRawNotify(&data);
}

std::vector<HRESULT>
FakeAudioEndpointVolume::fireRawNotify(PAUDIO_VOLUME_NOTIFICATION_DATA data)
{
    std::vector<HRESULT> results;
    for (auto &callback : callbacks())
    {
        results.push_back(callback->OnNotify(data));
    }
    return results;
}

/* ==== FakeDevice ========================================================= */
FakeDevice::FakeDevice(
    std::wstring id,
    std::wstring description,
    EDataFlow dataFlow,
    DWORD state)
  : m_id(std::move(id)),
    m_dataFlow(dataFlow),
    m_state(state),
    m_propertyStore(makeFake<FakePropertyStore>()),
    m_endpointVolume(makeFake<FakeAudioEndpointVolume>()),
    m_meter(makeFake<FakeAudioMeterInformation>()),
    m_sessionManager(makeFake<FakeAudioSessionManager2>())
{
    m_propertyStore->setDeviceDesc(description);
    m_propertyStore->setFriendlyName(description);
}

HRESULT STDMETHODCALLTYPE
FakeDevice::QueryInterface(REFIID riid, void **ppvObject)
{
    if (!ppvObject)
    {
        return E_POINTER;
    }
    *ppvObject = nullptr;
    if (riid == IID_IUnknown || riid == __uuidof(IMMDevice))
    {
        AddRef();
        *ppvObject = static_cast<IMMDevice *>(this);
        return S_OK;
    }
    if (riid == __uuidof(IMMEndpoint))
    {
        if (const HRESULT hr = m_faults.check("QueryInterface_IMMEndpoint"); FAILED(hr))
        {
            return hr;
        }
        AddRef();
        *ppvObject = static_cast<IMMEndpoint *>(this);
        return S_OK;
    }
    return E_NOINTERFACE;
}

ULONG STDMETHODCALLTYPE
FakeDevice::AddRef()
{
    return static_cast<ULONG>(m_refs.addRef());
}

ULONG STDMETHODCALLTYPE
FakeDevice::Release()
{
    const LONG ref = m_refs.release();
    if (ref == 0)
    {
        delete this;
    }
    return static_cast<ULONG>(ref);
}

HRESULT STDMETHODCALLTYPE
FakeDevice::Activate(REFIID iid, DWORD dwClsCtx, PROPVARIANT *pActivationParams, void **ppInterface)
{
    (void)dwClsCtx;
    (void)pActivationParams;
    if (!ppInterface)
    {
        return E_POINTER;
    }
    *ppInterface = nullptr;

    if (iid == __uuidof(IAudioSessionManager2))
    {
        if (const HRESULT hr = m_faults.check("Activate_IAudioSessionManager2"); FAILED(hr))
        {
            return hr;
        }
        m_sessionManager->AddRef();
        *ppInterface = static_cast<IAudioSessionManager2 *>(m_sessionManager.get());
        return S_OK;
    }
    if (iid == __uuidof(IAudioEndpointVolume))
    {
        if (const HRESULT hr = m_faults.check("Activate_IAudioEndpointVolume"); FAILED(hr))
        {
            return hr;
        }
        m_endpointVolume->AddRef();
        *ppInterface = static_cast<IAudioEndpointVolume *>(m_endpointVolume.get());
        return S_OK;
    }
    if (iid == __uuidof(IAudioMeterInformation))
    {
        if (const HRESULT hr = m_faults.check("Activate_IAudioMeterInformation"); FAILED(hr))
        {
            return hr;
        }
        m_meter->AddRef();
        *ppInterface = static_cast<IAudioMeterInformation *>(m_meter.get());
        return S_OK;
    }
    return E_NOINTERFACE;
}

HRESULT STDMETHODCALLTYPE
FakeDevice::OpenPropertyStore(DWORD stgmAccess, IPropertyStore **ppProperties)
{
    (void)stgmAccess;
    if (const HRESULT hr = m_faults.check("OpenPropertyStore"); FAILED(hr))
    {
        return hr;
    }
    if (!ppProperties)
    {
        return E_POINTER;
    }
    m_propertyStore->AddRef();
    *ppProperties = m_propertyStore.get();
    return S_OK;
}

HRESULT STDMETHODCALLTYPE
FakeDevice::GetId(LPWSTR *ppstrId)
{
    if (const HRESULT hr = m_faults.check("GetId"); FAILED(hr))
    {
        return hr;
    }
    if (!ppstrId)
    {
        return E_POINTER;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_returnNullId)
    {
        *ppstrId = nullptr;
        return S_OK;
    }
    *ppstrId = allocCoTaskMemString(m_id);
    return *ppstrId ? S_OK : E_OUTOFMEMORY;
}

HRESULT STDMETHODCALLTYPE
FakeDevice::GetState(DWORD *pdwState)
{
    if (const HRESULT hr = m_faults.check("GetState"); FAILED(hr))
    {
        return hr;
    }
    if (!pdwState)
    {
        return E_POINTER;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    *pdwState = m_state;
    return S_OK;
}

HRESULT STDMETHODCALLTYPE
FakeDevice::GetDataFlow(EDataFlow *pDataFlow)
{
    if (const HRESULT hr = m_faults.check("GetDataFlow"); FAILED(hr))
    {
        return hr;
    }
    if (!pDataFlow)
    {
        return E_POINTER;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    *pDataFlow = m_dataFlow;
    return S_OK;
}

std::wstring
FakeDevice::id() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_id;
}

EDataFlow
FakeDevice::dataFlow() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_dataFlow;
}

DWORD
FakeDevice::state() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_state;
}

void
FakeDevice::setDataFlow(EDataFlow flow)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_dataFlow = flow;
}

void
FakeDevice::setState(DWORD state)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_state = state;
}

void
FakeDevice::setReturnNullId(bool value)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_returnNullId = value;
}

void
FakeDevice::addSession(const ComRef<FakeAudioSessionControl> &session)
{
    m_sessionManager->sessionEnumerator()->addSession(session);
    std::lock_guard<std::mutex> lock(m_mutex);
    m_trackedSessions.push_back(session);
}

bool
FakeDevice::allRefCountsAtBaseline() const
{
    if (hadEarlyRelease() ||
        m_propertyStore->hadEarlyRelease() ||
        m_endpointVolume->hadEarlyRelease() ||
        m_meter->hadEarlyRelease() ||
        m_sessionManager->hadEarlyRelease() ||
        m_sessionManager->sessionEnumerator()->hadEarlyRelease())
    {
        return false;
    }
    if (m_propertyStore->refCount() != 1 ||
        m_endpointVolume->refCount() != 1 ||
        m_meter->refCount() != 1 ||
        m_sessionManager->refCount() != 1 ||
        m_sessionManager->sessionEnumerator()->refCount() != 1)
    {
        return false;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    for (const auto &session : m_trackedSessions)
    {
        if (!session->allRefCountsAtBaseline())
        {
            return false;
        }
    }
    return true;
}

bool
FakeDevice::allCallbacksUnregistered() const
{
    if (m_endpointVolume->callbackCount() != 0 ||
        m_sessionManager->notificationCount() != 0)
    {
        return false;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    for (const auto &session : m_trackedSessions)
    {
        if (!session->allCallbacksUnregistered())
        {
            return false;
        }
    }
    return true;
}

/* ==== FakeDeviceCollection =============================================== */
FakeDeviceCollection::FakeDeviceCollection(
    std::vector<ComRef<FakeDevice>> devices,
    std::atomic<int> *liveCounter,
    HRESULT getCountError,
    HRESULT itemError)
  : m_devices(std::move(devices)),
    m_liveCounter(liveCounter),
    m_getCountError(getCountError),
    m_itemError(itemError)
{
    if (m_liveCounter)
    {
        m_liveCounter->fetch_add(1, std::memory_order_relaxed);
    }
}

FakeDeviceCollection::~FakeDeviceCollection()
{
    if (m_liveCounter)
    {
        m_liveCounter->fetch_sub(1, std::memory_order_relaxed);
    }
}

HRESULT STDMETHODCALLTYPE
FakeDeviceCollection::QueryInterface(REFIID riid, void **ppvObject)
{
    if (!ppvObject)
    {
        return E_POINTER;
    }
    if (riid == IID_IUnknown || riid == __uuidof(IMMDeviceCollection))
    {
        AddRef();
        *ppvObject = static_cast<IMMDeviceCollection *>(this);
        return S_OK;
    }
    *ppvObject = nullptr;
    return E_NOINTERFACE;
}

ULONG STDMETHODCALLTYPE
FakeDeviceCollection::AddRef()
{
    return static_cast<ULONG>(m_refs.addRef());
}

ULONG STDMETHODCALLTYPE
FakeDeviceCollection::Release()
{
    const LONG ref = m_refs.release();
    if (ref == 0)
    {
        delete this;
    }
    return static_cast<ULONG>(ref);
}

HRESULT STDMETHODCALLTYPE
FakeDeviceCollection::GetCount(UINT *pcDevices)
{
    if (FAILED(m_getCountError))
    {
        return m_getCountError;
    }
    if (!pcDevices)
    {
        return E_POINTER;
    }
    *pcDevices = static_cast<UINT>(m_devices.size());
    return S_OK;
}

HRESULT STDMETHODCALLTYPE
FakeDeviceCollection::Item(UINT nDevice, IMMDevice **ppDevice)
{
    if (FAILED(m_itemError))
    {
        return m_itemError;
    }
    if (!ppDevice)
    {
        return E_POINTER;
    }
    *ppDevice = nullptr;
    if (nDevice >= m_devices.size())
    {
        return E_INVALIDARG;
    }
    FakeDevice *device = m_devices[nDevice].get();
    device->AddRef();
    *ppDevice = static_cast<IMMDevice *>(device);
    return S_OK;
}

/* ==== FakeDeviceEnumerator =============================================== */
FakeDeviceEnumerator::~FakeDeviceEnumerator()
{
    m_clients.clear();
}

HRESULT STDMETHODCALLTYPE
FakeDeviceEnumerator::QueryInterface(REFIID riid, void **ppvObject)
{
    if (!ppvObject)
    {
        return E_POINTER;
    }
    if (riid == IID_IUnknown || riid == __uuidof(IMMDeviceEnumerator))
    {
        AddRef();
        *ppvObject = static_cast<IMMDeviceEnumerator *>(this);
        return S_OK;
    }
    *ppvObject = nullptr;
    return E_NOINTERFACE;
}

ULONG STDMETHODCALLTYPE
FakeDeviceEnumerator::AddRef()
{
    return static_cast<ULONG>(m_refs.addRef());
}

ULONG STDMETHODCALLTYPE
FakeDeviceEnumerator::Release()
{
    const LONG ref = m_refs.release();
    if (ref == 0)
    {
        delete this;
    }
    return static_cast<ULONG>(ref);
}

HRESULT STDMETHODCALLTYPE
FakeDeviceEnumerator::EnumAudioEndpoints(EDataFlow dataFlow, DWORD dwStateMask, IMMDeviceCollection **ppDevices)
{
    if (const HRESULT hr = m_faults.check("EnumAudioEndpoints"); FAILED(hr))
    {
        return hr;
    }
    if (!ppDevices)
    {
        return E_POINTER;
    }

    std::vector<ComRef<FakeDevice>> matched;
    HRESULT getCountError = S_OK;
    HRESULT itemError = S_OK;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        getCountError = m_collectionGetCountError;
        itemError = m_collectionItemError;
        for (const auto &device : m_devices)
        {
            const bool flowMatch = (dataFlow == eAll) || (device->dataFlow() == dataFlow);
            const bool stateMatch = (device->state() & dwStateMask) != 0;
            if (flowMatch && stateMatch)
            {
                matched.push_back(device);
            }
        }
    }

    *ppDevices = new FakeDeviceCollection(std::move(matched), &m_liveCollections, getCountError, itemError);
    return S_OK;
}

HRESULT STDMETHODCALLTYPE
FakeDeviceEnumerator::GetDefaultAudioEndpoint(EDataFlow dataFlow, ERole role, IMMDevice **ppEndpoint)
{
    if (const HRESULT hr = m_faults.check("GetDefaultAudioEndpoint"); FAILED(hr))
    {
        return hr;
    }
    if (!ppEndpoint)
    {
        return E_POINTER;
    }
    *ppEndpoint = nullptr;

    if (dataFlow != eRender || role != eConsole)
    {
        return E_NOTFOUND;
    }

    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_defaultRenderConsoleId.empty())
    {
        return E_NOTFOUND;
    }
    for (const auto &device : m_devices)
    {
        if (device->id() == m_defaultRenderConsoleId)
        {
            device->AddRef();
            *ppEndpoint = static_cast<IMMDevice *>(device.get());
            return S_OK;
        }
    }
    return E_NOTFOUND;
}

HRESULT STDMETHODCALLTYPE
FakeDeviceEnumerator::GetDevice(LPCWSTR pwstrId, IMMDevice **ppDevice)
{
    if (const HRESULT hr = m_faults.check("GetDevice"); FAILED(hr))
    {
        return hr;
    }
    if (!ppDevice)
    {
        return E_POINTER;
    }
    *ppDevice = nullptr;
    if (!pwstrId)
    {
        return E_POINTER;
    }

    std::lock_guard<std::mutex> lock(m_mutex);
    for (const auto &device : m_devices)
    {
        if (device->id() == pwstrId)
        {
            device->AddRef();
            *ppDevice = static_cast<IMMDevice *>(device.get());
            return S_OK;
        }
    }
    return E_NOTFOUND;
}

HRESULT STDMETHODCALLTYPE
FakeDeviceEnumerator::RegisterEndpointNotificationCallback(IMMNotificationClient *pClient)
{
    if (const HRESULT hr = m_faults.check("RegisterEndpointNotificationCallback"); FAILED(hr))
    {
        return hr;
    }
    if (!pClient)
    {
        return E_POINTER;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    m_clients.push_back(pClient);
    return S_OK;
}

HRESULT STDMETHODCALLTYPE
FakeDeviceEnumerator::UnregisterEndpointNotificationCallback(IMMNotificationClient *pClient)
{
    if (const HRESULT hr = m_faults.check("UnregisterEndpointNotificationCallback"); FAILED(hr))
    {
        return hr;
    }
    if (!pClient)
    {
        return E_POINTER;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    auto it = std::find(m_clients.begin(), m_clients.end(), pClient);
    if (it == m_clients.end())
    {
        return E_NOTFOUND;
    }
    m_clients.erase(it);
    return S_OK;
}

void
FakeDeviceEnumerator::addDevice(const ComRef<FakeDevice> &device, bool makeDefault)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_devices.push_back(device);
    if (makeDefault)
    {
        m_defaultRenderConsoleId = device->id();
    }
}

void
FakeDeviceEnumerator::removeDevice(const std::wstring &id)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    std::erase_if(m_devices, [&](const ComRef<FakeDevice> &device) { return device->id() == id; });
    if (m_defaultRenderConsoleId == id)
    {
        m_defaultRenderConsoleId.clear();
    }
}

void
FakeDeviceEnumerator::setDefaultRenderDevice(const std::wstring &id)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_defaultRenderConsoleId = id;
}

void
FakeDeviceEnumerator::clearDefaultRenderDevice()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_defaultRenderConsoleId.clear();
}

void
FakeDeviceEnumerator::setCollectionErrors(HRESULT getCountError, HRESULT itemError)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_collectionGetCountError = getCountError;
    m_collectionItemError = itemError;
}

size_t
FakeDeviceEnumerator::clientCount() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_clients.size();
}

std::vector<ComRef<IMMNotificationClient>>
FakeDeviceEnumerator::clients() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    std::vector<ComRef<IMMNotificationClient>> snapshot;
    snapshot.reserve(m_clients.size());
    for (auto *client : m_clients)
    {
        snapshot.emplace_back(client, true);
    }
    return snapshot;
}

std::vector<HRESULT>
FakeDeviceEnumerator::fireDefaultDeviceChanged(EDataFlow flow, ERole role, LPCWSTR deviceId)
{
    std::vector<HRESULT> results;
    for (auto &client : clients())
    {
        results.push_back(client->OnDefaultDeviceChanged(flow, role, deviceId));
    }
    return results;
}

std::vector<HRESULT>
FakeDeviceEnumerator::fireDeviceAdded(LPCWSTR deviceId)
{
    std::vector<HRESULT> results;
    for (auto &client : clients())
    {
        results.push_back(client->OnDeviceAdded(deviceId));
    }
    return results;
}

std::vector<HRESULT>
FakeDeviceEnumerator::fireDeviceRemoved(LPCWSTR deviceId)
{
    std::vector<HRESULT> results;
    for (auto &client : clients())
    {
        results.push_back(client->OnDeviceRemoved(deviceId));
    }
    return results;
}

std::vector<HRESULT>
FakeDeviceEnumerator::fireDeviceStateChanged(LPCWSTR deviceId, DWORD newState)
{
    std::vector<HRESULT> results;
    for (auto &client : clients())
    {
        results.push_back(client->OnDeviceStateChanged(deviceId, newState));
    }
    return results;
}

std::vector<HRESULT>
FakeDeviceEnumerator::firePropertyValueChanged(LPCWSTR deviceId, const PROPERTYKEY &key)
{
    std::vector<HRESULT> results;
    for (auto &client : clients())
    {
        results.push_back(client->OnPropertyValueChanged(deviceId, key));
    }
    return results;
}

bool
FakeDeviceEnumerator::allRefCountsAtBaseline() const
{
    if (hadEarlyRelease() ||
        refCount() != 1 ||
        liveCollectionCount() != 0)
    {
        return false;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    for (const auto &device : m_devices)
    {
        if (!device->allRefCountsAtBaseline() || device->refCount() < 1)
        {
            return false;
        }
    }
    return true;
}

bool
FakeDeviceEnumerator::allCallbacksUnregistered() const
{
    if (clientCount() != 0)
    {
        return false;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    for (const auto &device : m_devices)
    {
        if (!device->allCallbacksUnregistered())
        {
            return false;
        }
    }
    return true;
}

} // namespace vmx::test
