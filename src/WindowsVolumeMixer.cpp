/* ==== Application Includes =============================================== */
#include "WindowsVolumeMixer.h"

/* ==== Standard Library Includes ========================================== */
#include <memory>
#include <string>
#include <vector>

namespace vmx
{

/* ==== WindowsVolumeMixer Class =========================================== */
WindowsVolumeMixer::WindowsVolumeMixer()
  : m_pMMNotificationClient{ new CMMNotificationClient(*this), false },
    m_peakSamplingThread([this](){ peakSample(); }, std::chrono::milliseconds(0))
{
    HRESULT hr;
    UINT    deviceCount;
    void*   ptr = nullptr;
    LPWSTR  wstring = nullptr;
    std::string defaultDeviceID;

    ptr = nullptr;
    hr = CoCreateInstance(
        __uuidof(MMDeviceEnumerator),
        nullptr,
        CLSCTX_ALL,
        __uuidof(IMMDeviceEnumerator),
        &ptr);
    m_pMMDeviceEnumerator = { (IMMDeviceEnumerator*)ptr, false };
    CHECK_HRESULT(hr);

    ptr = nullptr;
    hr = m_pMMDeviceEnumerator->EnumAudioEndpoints(
        eRender,
        DEVICE_STATE_ACTIVE,
        (IMMDeviceCollection**)&ptr);
    m_pMMDeviceCollection = { (IMMDeviceCollection*)ptr, false };
    CHECK_HRESULT(hr);

    hr = m_pMMDeviceCollection->GetCount(&deviceCount);
    CHECK_HRESULT(hr);

    IMMDevice *pDefaultDeviceRaw = nullptr;
    hr = m_pMMDeviceEnumerator->GetDefaultAudioEndpoint(eRender, eConsole, &pDefaultDeviceRaw);
    SmartComPtr<IMMDevice> pDefaultMMDevice(pDefaultDeviceRaw, false);
    if (hr != E_NOTFOUND)
    {
        CHECK_HRESULT(hr);
        if (pDefaultMMDevice.get())
        {
            hr = pDefaultMMDevice->GetId(&wstring);
            CHECK_HRESULT(hr);
            if (wstring)
            {
                defaultDeviceID = win::utf8Encode(wstring);
                CoTaskMemFree(wstring);
                wstring = nullptr;
            }
        }
    }

    for (UINT i = 0; i < deviceCount; i++)
    {
        bool        bDefaultDevice = false;
        IMMDevice  *pMMDevice = nullptr;

        hr = m_pMMDeviceCollection->Item(i, &pMMDevice);
        SmartComPtr<IMMDevice> cleanup(pMMDevice, false);
        CHECK_HRESULT(hr);

        hr = pMMDevice->GetId(&wstring);
        CHECK_HRESULT(hr);
        if (wstring)
        {
            bDefaultDevice = (!defaultDeviceID.empty() && win::utf8Encode(wstring) == defaultDeviceID);
            CoTaskMemFree(wstring);
            wstring = nullptr;
        }

        auto pWindowsAudioDevice = std::make_shared<WindowsAudioDevice>(pMMDevice, bDefaultDevice);
        addDevice(pWindowsAudioDevice->getId(), pWindowsAudioDevice);
        m_audioDevicesMirror[pWindowsAudioDevice->getId()] = pWindowsAudioDevice;
    }

    hr = m_pMMDeviceEnumerator->RegisterEndpointNotificationCallback(m_pMMNotificationClient.get());
    CHECK_HRESULT(hr);
    m_bNotificationClientRegistered = true;
}

WindowsVolumeMixer::~WindowsVolumeMixer()
{
    m_peakSamplingThread.stop();

    if (m_bNotificationClientRegistered)
    {
        (void)m_pMMDeviceEnumerator->UnregisterEndpointNotificationCallback(m_pMMNotificationClient.get());
        m_bNotificationClientRegistered = false;
    }
}

void
WindowsVolumeMixer::setPeakSamplingPeriod
(
    std::chrono::milliseconds period
)
{
    m_peakSamplingThread.changePeriod(period);
}

void
WindowsVolumeMixer::peakSample()
{
    std::vector<std::shared_ptr<WindowsAudioDevice>> devicesSnapshot;
    {
        LOCK_GUARD(m_mutex);
        devicesSnapshot.reserve(m_audioDevicesMirror.size());
        for (const auto &entry : m_audioDevicesMirror)
        {
            devicesSnapshot.push_back(entry.second);
        }
    }

    for (const auto &device : devicesSnapshot)
    {
        try
        {
            device->peakSample();
        }
        catch (...)
        {
        }
    }
}

/* ==== CMMNotificationClient Class ======================================== */
CMMNotificationClient::CMMNotificationClient(WindowsVolumeMixer &parent)
  : m_ref(1),
    m_parent(parent)
{
}

ULONG STDMETHODCALLTYPE
CMMNotificationClient::AddRef()
{
    return InterlockedIncrement(&m_ref);
}

ULONG STDMETHODCALLTYPE
CMMNotificationClient::Release()
{
    ULONG ulRef = InterlockedDecrement(&m_ref);
    if (0 == ulRef)
    {
        delete this;
    }
    return ulRef;
}

HRESULT STDMETHODCALLTYPE
CMMNotificationClient::QueryInterface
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
    else if (__uuidof(IMMNotificationClient) == riid)
    {
        AddRef();
        *ppvInterface = (IMMNotificationClient*)this;
    }
    else
    {
        *ppvInterface = NULL;
        return E_NOINTERFACE;
    }
    return S_OK;
}

HRESULT STDMETHODCALLTYPE
CMMNotificationClient::OnDefaultDeviceChanged
(
    EDataFlow flow,
    ERole role,
    LPCWSTR pwstrDeviceId
)
{
    try
    {
        if ((flow == eRender) &&
            (role == eConsole))
        {
            LOCK_GUARD(m_parent.m_mutex);
            std::string deviceId = pwstrDeviceId ? win::utf8Encode(pwstrDeviceId) : "";
            for (auto &entry : m_parent.m_audioDevicesMirror)
            {
                entry.second->updateDefault(!deviceId.empty() && deviceId == entry.first);
            }
        }

        return S_OK;
    }
    catch (...)
    {
        return E_FAIL;
    }
}

HRESULT STDMETHODCALLTYPE
CMMNotificationClient::OnDeviceAdded
(
    LPCWSTR pwstrDeviceId
)
{
    (void)pwstrDeviceId;
    return S_OK;
}

HRESULT STDMETHODCALLTYPE
CMMNotificationClient::OnDeviceRemoved
(
    LPCWSTR pwstrDeviceId
)
{
    if (!pwstrDeviceId)
    {
        return S_OK;
    }

    try
    {
        LOCK_GUARD(m_parent.m_mutex);
        std::string deviceId = win::utf8Encode(pwstrDeviceId);

        if (m_parent.m_audioDevicesMirror.contains(deviceId))
        {
            m_parent.m_audioDevicesMirror.erase(deviceId);
        }
        m_parent.removeDevice(deviceId);

        return S_OK;
    }
    catch (...)
    {
        return E_FAIL;
    }
}

HRESULT STDMETHODCALLTYPE
CMMNotificationClient::OnDeviceStateChanged
(
    LPCWSTR pwstrDeviceId,
    DWORD dwNewState
)
{
    if (!pwstrDeviceId)
    {
        return S_OK;
    }

    try
    {
        LOCK_GUARD(m_parent.m_mutex);
        std::string deviceId = win::utf8Encode(pwstrDeviceId);

        if (m_parent.m_audioDevicesMirror.contains(deviceId))
        {
            m_parent.m_audioDevicesMirror[deviceId]->updateState(win::fromDeviceState(dwNewState));
        }

        return S_OK;
    }
    catch (...)
    {
        return E_FAIL;
    }
}

HRESULT STDMETHODCALLTYPE
CMMNotificationClient::OnPropertyValueChanged
(
    LPCWSTR pwstrDeviceId,
    const PROPERTYKEY key
)
{
    (void)key;

    if (!pwstrDeviceId)
    {
        return S_OK;
    }

    try
    {
        LOCK_GUARD(m_parent.m_mutex);
        std::string deviceId = win::utf8Encode(pwstrDeviceId);

        if (m_parent.m_audioDevicesMirror.contains(deviceId))
        {
            CoInitializer com{};
            ScopedPropVariant varString;
            HRESULT hr = m_parent.m_audioDevicesMirror[deviceId]->m_pPropertyStore->GetValue(PKEY_Device_DeviceDesc, varString.ptr());
            if (FAILED(hr))
            {
                return hr;
            }
            if (varString.get().vt == VT_LPWSTR && varString.get().pwszVal != nullptr)
            {
                std::string name = win::utf8Encode(varString.get().pwszVal);
                m_parent.m_audioDevicesMirror[deviceId]->updateName(name);
            }
        }
        return S_OK;
    }
    catch (...)
    {
        return E_FAIL;
    }
}

/* ==== Factory Functions ================================================== */
std::unique_ptr<VolumeMixer>
createVolumeMixer()
{
    return std::make_unique<WindowsVolumeMixer>();
}

} // namespace vmx
