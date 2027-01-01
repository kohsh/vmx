/**
 * @file WindowsVolumeMixer.h
 * @brief Windows WASAPI / MMDevice API implementation of VolumeMixer.
 * @ingroup internal_windows
 */

#pragma once

/* ==== Application Includes =============================================== */
#include "PeriodicWorkThread.h"
#include "SerialWorker.h"
#include "WindowsAudioDevice.h"
#include "WindowsUtils.h"
#include <vmx/VolumeMixer.h>

/* ==== Standard Library Includes ========================================== */
#include <chrono>
#include <functional>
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
 * Key architectural adaptations over MMDevice / WASAPI:
 * - **Active-render-only filtering**: Enumerates `eRender` endpoints in `DEVICE_STATE_ACTIVE`
 *   and funnels hot-plug `OnDeviceAdded` / `OnDeviceStateChanged(ACTIVE)` events through
 *   `tryAddRenderDevice()`, rejecting capture and inactive endpoints and removing devices
 *   that leave `DEVICE_STATE_ACTIVE` (after publishing the state change).
 * - **Single default role mapping**: Maps `AudioDevice::isDefault()` strictly to `eRender` +
 *   `eConsole`, tolerating `E_NOTFOUND` cleanly on headless systems with no active outputs.
 * - **Out-of-lock construction & destruction**: Builds new `WindowsAudioDevice` instances and
 *   destroys removed/duplicate devices outside `m_mutex` to prevent COM lock inversions.
 * - **Nothing on the notification thread**: `CMMNotificationClient` only copies each event and
 *   queues it on `m_deviceEvents`, whose thread does the work. Windows' notification thread
 *   must not block: releasing a removed endpoint's audio objects there waits for the callback
 *   itself to end (`UnregisterMediaCallback` waits for the notification in progress), which
 *   deadlocked the callback and, through the enumerator's lock, the next
 *   `UnregisterEndpointNotificationCallback`.
 *
 * @see @ref windows_architecture
 */
class WindowsVolumeMixer : public VolumeMixer
{
public: /* Methods */
    /** @brief Initializes COM, enumerates active render endpoints, and registers endpoint notifications. */
    WindowsVolumeMixer();

    /**
     * @brief Works as `WindowsVolumeMixer()`, on @p pEnumerator instead of the system's.
     *
     * The seam the tests use: everything the mixer reaches (devices, sessions, volumes, meters,
     * notifications) comes from the enumerator, so a fake one drives the whole backend. The
     * mixer holds its own reference to @p pEnumerator.
     */
    explicit WindowsVolumeMixer(IMMDeviceEnumerator *pEnumerator);

public: /* Virtual Methods */
    /** @brief Stops peak polling, unregisters endpoint notifications, and releases COM interfaces. */
    virtual ~WindowsVolumeMixer();

protected: /* Virtual Methods */
    /** @brief Updates the polling period of the internal `PeriodicWorkThread` driving peak metering. */
    virtual void setPeakSamplingPeriod(std::chrono::milliseconds period) override;

private: /* Methods */
    /** @brief Common constructor: @p makeEnumerator runs after COM is initialized. */
    explicit WindowsVolumeMixer(const std::function<SmartComPtr<IMMDeviceEnumerator>()> &makeEnumerator);

    std::string queryDefaultRenderDeviceId();
    void tryAddRenderDevice(LPCWSTR pwstrDeviceId);
    void peakSample();

    /**
     * @name Endpoint events, on `m_deviceEvents`' thread
     * @{
     */
    void handleDefaultDeviceChanged(const std::wstring &deviceId);
    void handleDeviceRemoved(const std::wstring &deviceId);
    void handleDeviceStateChanged(const std::wstring &deviceId, DWORD newState);
    void handleDeviceNameChanged(const std::wstring &deviceId);
    /** @} */

private: /* Members */
    CoInitializer m_coInitializer{};
    std::mutex m_mutex;
    SmartComPtr<IMMDeviceEnumerator> m_pMMDeviceEnumerator = { nullptr, false };
    SmartComPtr<IMMDeviceCollection> m_pMMDeviceCollection = { nullptr, false };
    SmartComPtr<IMMNotificationClient> m_pMMNotificationClient = { nullptr, false };
    bool m_bNotificationClientRegistered = false;
    std::map<std::string /*audioDeviceId*/, std::shared_ptr<WindowsAudioDevice>> m_audioDevicesMirror;
    PeriodicWorkThread m_peakSamplingThread;
    // Last: stopped first, before what its tasks use.
    SerialWorker m_deviceEvents;

public: /* Friends */
    friend class CMMNotificationClient;
    friend struct WindowsVolumeMixerTestAccess;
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

private: /* Methods */
    HRESULT post(std::function<void()> task);

private: /* Members */
    LONG m_ref;
    WindowsVolumeMixer &m_parent;
};

} // namespace vmx
