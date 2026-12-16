/* ==== Application Includes =============================================== */
#include "WindowsVolumeMixer.h"
#include <vmx/Log.h>

/* ==== Standard Library Includes ========================================== */
#include <exception>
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
    else
    {
        logMessage(LogLevel::Info, "WindowsVolumeMixer", "No default audio render endpoint found during initialization");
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

std::string
WindowsVolumeMixer::queryDefaultRenderDeviceId()
{
    if (!m_pMMDeviceEnumerator.get())
    {
        return "";
    }

    IMMDevice *pDefaultDeviceRaw = nullptr;
    HRESULT hr = m_pMMDeviceEnumerator->GetDefaultAudioEndpoint(eRender, eConsole, &pDefaultDeviceRaw);
    SmartComPtr<IMMDevice> pDefaultMMDevice(pDefaultDeviceRaw, false);
    if (FAILED(hr) || !pDefaultMMDevice.get())
    {
        if (hr != E_NOTFOUND)
        {
            logMessage(LogLevel::Info, "WindowsVolumeMixer",
                std::format("GetDefaultAudioEndpoint failed: hr=0x{:x}", static_cast<unsigned>(hr)));
        }
        return "";
    }

    LPWSTR wstring = nullptr;
    hr = pDefaultMMDevice->GetId(&wstring);
    if (FAILED(hr) || !wstring)
    {
        logMessage(LogLevel::Info, "WindowsVolumeMixer",
            std::format("Default endpoint GetId failed: hr=0x{:x}", static_cast<unsigned>(hr)));
        return "";
    }

    std::string defaultDeviceId = win::utf8Encode(wstring);
    CoTaskMemFree(wstring);
    return defaultDeviceId;
}

void
WindowsVolumeMixer::tryAddRenderDevice(LPCWSTR pwstrDeviceId)
{
    if (!pwstrDeviceId || !m_pMMDeviceEnumerator.get())
    {
        return;
    }

    CoInitializer com{};
    const std::string deviceId = win::utf8Encode(pwstrDeviceId);
    if (deviceId.empty())
    {
        return;
    }

    {
        LOCK_GUARD(m_mutex);
        if (m_audioDevicesMirror.contains(deviceId))
        {
            return;
        }
    }

    IMMDevice *pMMDeviceRaw = nullptr;
    HRESULT hr = m_pMMDeviceEnumerator->GetDevice(pwstrDeviceId, &pMMDeviceRaw);
    SmartComPtr<IMMDevice> pMMDevice(pMMDeviceRaw, false);
    if (FAILED(hr) || !pMMDevice.get())
    {
        logMessage(LogLevel::Info, "WindowsVolumeMixer",
            std::format("Failed to open hot-plugged device '{}': hr=0x{:x}", deviceId, static_cast<unsigned>(hr)));
        return;
    }

    void *endpointPtr = nullptr;
    hr = pMMDevice->QueryInterface(__uuidof(IMMEndpoint), &endpointPtr);
    SmartComPtr<IMMEndpoint> pEndpoint(static_cast<IMMEndpoint*>(endpointPtr), false);
    if (FAILED(hr) || !pEndpoint.get())
    {
        logMessage(LogLevel::Info, "WindowsVolumeMixer",
            std::format("Failed to query IMMEndpoint for device '{}': hr=0x{:x}", deviceId, static_cast<unsigned>(hr)));
        return;
    }

    EDataFlow dataFlow = eCapture;
    hr = pEndpoint->GetDataFlow(&dataFlow);
    if (FAILED(hr))
    {
        logMessage(LogLevel::Info, "WindowsVolumeMixer",
            std::format("Failed to query data flow for device '{}': hr=0x{:x}", deviceId, static_cast<unsigned>(hr)));
        return;
    }
    if (dataFlow != eRender)
    {
        return;
    }

    DWORD deviceState = 0;
    hr = pMMDevice->GetState(&deviceState);
    if (FAILED(hr))
    {
        logMessage(LogLevel::Info, "WindowsVolumeMixer",
            std::format("Failed to query state for device '{}': hr=0x{:x}", deviceId, static_cast<unsigned>(hr)));
        return;
    }
    if (deviceState != DEVICE_STATE_ACTIVE)
    {
        return;
    }

    const std::string defaultDeviceId = queryDefaultRenderDeviceId();
    const bool bDefaultDevice = (!defaultDeviceId.empty() && deviceId == defaultDeviceId);

    auto pWindowsAudioDevice = std::make_shared<WindowsAudioDevice>(pMMDevice.get(), bDefaultDevice);

    std::shared_ptr<WindowsAudioDevice> duplicateDevice;
    {
        LOCK_GUARD(m_mutex);
        const auto result = m_audioDevicesMirror.emplace(pWindowsAudioDevice->getId(), pWindowsAudioDevice);
        if (result.second)
        {
            addDevice(pWindowsAudioDevice->getId(), pWindowsAudioDevice);
        }
        else
        {
            duplicateDevice = std::move(pWindowsAudioDevice);
        }
    }
    duplicateDevice.reset();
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
        catch (const std::exception &e)
        {
            logMessage(LogLevel::Debug, "WindowsVolumeMixer", std::string("Device peakSample failed: ") + e.what());
        }
        catch (...)
        {
            logMessage(LogLevel::Debug, "WindowsVolumeMixer", "Device peakSample failed with unknown exception");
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
    catch (const std::exception &e)
    {
        logMessage(LogLevel::Info, "WindowsVolumeMixer",
            std::string("Unexpected exception in OnDefaultDeviceChanged: ") + e.what());
        return E_FAIL;
    }
    catch (...)
    {
        logMessage(LogLevel::Info, "WindowsVolumeMixer",
            "Unexpected unknown exception in OnDefaultDeviceChanged");
        return E_FAIL;
    }
}

HRESULT STDMETHODCALLTYPE
CMMNotificationClient::OnDeviceAdded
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
        m_parent.tryAddRenderDevice(pwstrDeviceId);
        return S_OK;
    }
    catch (const std::exception &e)
    {
        logMessage(LogLevel::Info, "WindowsVolumeMixer",
            std::string("Unexpected exception in OnDeviceAdded: ") + e.what());
        return E_FAIL;
    }
    catch (...)
    {
        logMessage(LogLevel::Info, "WindowsVolumeMixer",
            "Unexpected unknown exception in OnDeviceAdded");
        return E_FAIL;
    }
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
        std::shared_ptr<WindowsAudioDevice> removedDevice;
        {
            LOCK_GUARD(m_parent.m_mutex);
            std::string deviceId = win::utf8Encode(pwstrDeviceId);

            auto it = m_parent.m_audioDevicesMirror.find(deviceId);
            if (it != m_parent.m_audioDevicesMirror.end())
            {
                removedDevice = std::move(it->second);
                m_parent.m_audioDevicesMirror.erase(it);
            }
            m_parent.removeDevice(deviceId);
        }
        removedDevice.reset();

        return S_OK;
    }
    catch (const std::exception &e)
    {
        logMessage(LogLevel::Info, "WindowsVolumeMixer",
            std::string("Unexpected exception in OnDeviceRemoved: ") + e.what());
        return E_FAIL;
    }
    catch (...)
    {
        logMessage(LogLevel::Info, "WindowsVolumeMixer",
            "Unexpected unknown exception in OnDeviceRemoved");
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
        const std::string deviceId = win::utf8Encode(pwstrDeviceId);

        if (dwNewState == DEVICE_STATE_ACTIVE)
        {
            bool bAlreadyTracked = false;
            {
                LOCK_GUARD(m_parent.m_mutex);
                auto it = m_parent.m_audioDevicesMirror.find(deviceId);
                if (it != m_parent.m_audioDevicesMirror.end())
                {
                    it->second->updateState(win::fromDeviceState(dwNewState));
                    bAlreadyTracked = true;
                }
            }

            if (!bAlreadyTracked)
            {
                m_parent.tryAddRenderDevice(pwstrDeviceId);
            }
        }
        else
        {
            std::shared_ptr<WindowsAudioDevice> removedDevice;
            {
                LOCK_GUARD(m_parent.m_mutex);
                auto it = m_parent.m_audioDevicesMirror.find(deviceId);
                if (it != m_parent.m_audioDevicesMirror.end())
                {
                    it->second->updateState(win::fromDeviceState(dwNewState));
                    removedDevice = std::move(it->second);
                    m_parent.m_audioDevicesMirror.erase(it);
                    m_parent.removeDevice(deviceId);
                }
            }
            removedDevice.reset();
        }

        return S_OK;
    }
    catch (const std::exception &e)
    {
        logMessage(LogLevel::Info, "WindowsVolumeMixer",
            std::string("Unexpected exception in OnDeviceStateChanged: ") + e.what());
        return E_FAIL;
    }
    catch (...)
    {
        logMessage(LogLevel::Info, "WindowsVolumeMixer",
            "Unexpected unknown exception in OnDeviceStateChanged");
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
    if (!pwstrDeviceId)
    {
        return S_OK;
    }

    if (!IsEqualGUID(key.fmtid, PKEY_Device_DeviceDesc.fmtid) ||
        key.pid != PKEY_Device_DeviceDesc.pid)
    {
        return S_OK;
    }

    try
    {
        LOCK_GUARD(m_parent.m_mutex);
        std::string deviceId = win::utf8Encode(pwstrDeviceId);

        auto it = m_parent.m_audioDevicesMirror.find(deviceId);
        if (it != m_parent.m_audioDevicesMirror.end())
        {
            CoInitializer com{};
            ScopedPropVariant varString;
            HRESULT hr = it->second->m_pPropertyStore->GetValue(PKEY_Device_DeviceDesc, varString.ptr());
            if (FAILED(hr))
            {
                logMessage(LogLevel::Info, "WindowsVolumeMixer",
                    std::format("Failed to read updated name for device '{}': hr=0x{:x}", deviceId, static_cast<unsigned>(hr)));
                return hr;
            }
            if (varString.get().vt == VT_LPWSTR && varString.get().pwszVal != nullptr)
            {
                std::string name = win::utf8Encode(varString.get().pwszVal);
                it->second->updateName(name);
            }
        }
        return S_OK;
    }
    catch (const std::exception &e)
    {
        logMessage(LogLevel::Info, "WindowsVolumeMixer",
            std::string("Unexpected exception in OnPropertyValueChanged: ") + e.what());
        return E_FAIL;
    }
    catch (...)
    {
        logMessage(LogLevel::Info, "WindowsVolumeMixer",
            "Unexpected unknown exception in OnPropertyValueChanged");
        return E_FAIL;
    }
}

/* ==== Factory Functions ================================================== */
std::unique_ptr<VolumeMixer>
createVolumeMixer(const VolumeMixerOptions & /*options*/)
{
    // Windows remembers each app's volume itself, so volumeMemoryFile needs nothing here.
    return std::make_unique<WindowsVolumeMixer>();
}

} // namespace vmx
