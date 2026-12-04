/**
 * @file WindowsVolumeMixer.h
 * @brief Windows WASAPI / MMDevice API implementation of VolumeMixer.
 * @ingroup internal_windows
 */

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

/**
 * @brief WASAPI / Core Audio backend implementing `VolumeMixer` on Windows.
 * @ingroup internal_windows
 *
 * Enumerates active audio render endpoints via `IMMDeviceEnumerator`, registers a
 * `CMMNotificationClient` for hot-plug/default/property events, and drives endpoint and
 * session peak polling via `PeriodicWorkThread`.
 */
class WindowsVolumeMixer : public VolumeMixer
{
public: /* Methods */
    /** @brief Initializes COM, enumerates active render endpoints, and registers endpoint notifications. */
    WindowsVolumeMixer();

public: /* Virtual Methods */
    /** @brief Stops peak polling, unregisters endpoint notifications, and releases COM interfaces. */
    virtual ~WindowsVolumeMixer();

    /** @brief Updates the polling period of the internal `PeriodicWorkThread` driving peak metering. */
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

/**
 * @brief COM `IMMNotificationClient` adapter forwarding Windows endpoint events to `WindowsVolumeMixer`.
 * @ingroup internal_windows
 */
class CMMNotificationClient : public IMMNotificationClient
{
public: /* Methods */
    /** @brief Constructs a notification client bound to @p parent. */
    CMMNotificationClient(WindowsVolumeMixer &parent);

    /**
     * @name COM IUnknown & IMMNotificationClient Overrides
     * @{
     */
    virtual ULONG STDMETHODCALLTYPE AddRef() override;
    virtual ULONG STDMETHODCALLTYPE Release() override;
    virtual HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, VOID **ppvInterface) override;
    virtual HRESULT STDMETHODCALLTYPE OnDefaultDeviceChanged(EDataFlow flow, ERole role, LPCWSTR pwstrDeviceId) override;
    virtual HRESULT STDMETHODCALLTYPE OnDeviceAdded(LPCWSTR pwstrDeviceId) override;
    virtual HRESULT STDMETHODCALLTYPE OnDeviceRemoved(LPCWSTR pwstrDeviceId) override;
    virtual HRESULT STDMETHODCALLTYPE OnDeviceStateChanged(LPCWSTR pwstrDeviceId, DWORD dwNewState) override;
    virtual HRESULT STDMETHODCALLTYPE OnPropertyValueChanged(LPCWSTR pwstrDeviceId, const PROPERTYKEY key) override;
    /** @} */

private: /* Members */
    LONG m_ref;
    WindowsVolumeMixer &m_parent;
};

} // namespace vmx
