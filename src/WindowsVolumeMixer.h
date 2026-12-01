#pragma once

/* ==== Application Includes =============================================== */
#include "PeriodicWorkThread.h"
#include "WindowsAudioDevice.h"
#include "WindowsUtils.h"
#include <vmx/VolumeMixer.h>

/* ==== Standard Library Includes ========================================== */
#include <chrono>
#include <map>
#include <memory>
#include <mutex>
#include <string>

namespace vmx
{

class CMMNotificationClient;

class WindowsVolumeMixer : public VolumeMixer
{
public: /* Methods */
    WindowsVolumeMixer();

public: /* Virtual Methods */
    virtual ~WindowsVolumeMixer();
    virtual void setPeakSamplingPeriod(std::chrono::milliseconds period) override;

private: /* Methods */
    std::string queryDefaultRenderDeviceId();
    void tryAddRenderDevice(LPCWSTR pwstrDeviceId);
    void peakSample();

private: /* Members */
    CoInitializer m_coInitializer{};
    std::mutex m_mutex;
    SmartComPtr<IMMDeviceEnumerator> m_pMMDeviceEnumerator = { nullptr, false };
    SmartComPtr<IMMDeviceCollection> m_pMMDeviceCollection = { nullptr, false };
    SmartComPtr<IMMNotificationClient> m_pMMNotificationClient = { nullptr, false };
    bool m_bNotificationClientRegistered = false;
    std::map<std::string /*audioDeviceId*/, std::shared_ptr<WindowsAudioDevice>> m_audioDevicesMirror;
    PeriodicWorkThread m_peakSamplingThread;

public: /* Friends */
    friend class CMMNotificationClient;
};

class CMMNotificationClient : public IMMNotificationClient
{
public: /* Methods */
    CMMNotificationClient(WindowsVolumeMixer &parent);
    virtual ULONG STDMETHODCALLTYPE AddRef() override;
    virtual ULONG STDMETHODCALLTYPE Release() override;
    virtual HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, VOID **ppvInterface) override;
    virtual HRESULT STDMETHODCALLTYPE OnDefaultDeviceChanged(EDataFlow flow, ERole role, LPCWSTR pwstrDeviceId) override;
    virtual HRESULT STDMETHODCALLTYPE OnDeviceAdded(LPCWSTR pwstrDeviceId) override;
    virtual HRESULT STDMETHODCALLTYPE OnDeviceRemoved(LPCWSTR pwstrDeviceId) override;
    virtual HRESULT STDMETHODCALLTYPE OnDeviceStateChanged(LPCWSTR pwstrDeviceId, DWORD dwNewState) override;
    virtual HRESULT STDMETHODCALLTYPE OnPropertyValueChanged(LPCWSTR pwstrDeviceId, const PROPERTYKEY key) override;

private: /* Members */
    LONG m_ref;
    WindowsVolumeMixer &m_parent;
};

} // namespace vmx
