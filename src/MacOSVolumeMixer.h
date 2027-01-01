/**
 * @file MacOSVolumeMixer.h
 * @brief macOS CoreAudio HAL implementation of VolumeMixer.
 * @ingroup internal_macos
 */

#pragma once

/* ==== Application Includes =============================================== */
#include "MacOSAudioDevice.h"
#include "MacOSCoreAudioUtils.h"
#include "PeriodicWorkThread.h"
#include "ProcessDeviceTracker.h"
#include <vmx/VolumeMixer.h>

/* ==== Standard Library Includes ========================================== */
#include <atomic>
#include <chrono>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <vector>

/* ==== Operating System Includes ========================================== */
#include <CoreAudio/CoreAudio.h>
#include <dispatch/dispatch.h>

namespace vmx
{

/**
 * @brief CoreAudio HAL backend implementing `VolumeMixer` on macOS.
 * @ingroup internal_macos
 *
 * Key architectural adaptations over CoreAudio HAL:
 * - **Headless event delivery**: Sets `kAudioHardwarePropertyRunLoop` to `nullptr` on
 *   `kAudioObjectSystemObject` so notifications arrive on a dedicated serial GCD queue
 *   (`com.vmx.macos.mixer`) without requiring callers to pump a `CFRunLoop`.
 * - **Feedback-loop & ghost-device prevention**: Filters out private `MacOSProcessTap`
 *   aggregate devices (`MacOSProcessTap::kAggregateUidPrefix`), restricts enumeration to
 *   output devices (`getOutputChannelCount() > 0`), and excludes the host PID (`getpid()`)
 *   from `kAudioHardwarePropertyProcessObjectList`.
 * - **Pause retention, pinning & persistence**: Delegates process-to-device binding resolution to
 *   `ProcessDeviceTracker` (retaining paused apps and pinning `systemsoundserverd` to the system
 *   output device), excludes transient built-in system processes from the session list while
 *   forwarding active ones to `MacOSAudioDevice::syncPeakOnlyTaps()`, and shares a
 *   `SessionStateCache` (plus optional `VolumeMemory`) across all devices and sessions.
 * - **Out-of-lock lifecycle**: Creates and destroys `MacOSAudioDevice` instances outside
 *   `m_mutex`, and drains the serial GCD queue synchronously during teardown after setting
 *   the atomic `m_bDestroyed` guard.
 *
 * @see @ref macos_architecture
 */
class MacOSVolumeMixer : public VolumeMixer
{
public: /* Methods */
    /**
     * @brief Initializes CoreAudio listeners, discovers output devices/processes, and starts paused peak sampling.
     * @param options With a `volumeMemoryFile`, sessions start at their app's remembered volume.
     * @param api     CoreAudio functions to call; must outlive this object.
     */
    explicit MacOSVolumeMixer(
        const VolumeMixerOptions &options = {},
        const MacOSCoreAudioApi &api = MacOSCoreAudioApi::system()
    );

public: /* Virtual Methods */
    /** @brief Stops peak sampling, unregisters HAL listeners, drains the GCD queue, and releases devices. */
    virtual ~MacOSVolumeMixer();

    /** @brief The volume memory's last file problem, or empty. */
    virtual std::string volumeMemoryError() const override;

protected: /* Virtual Methods */
    /** @brief Updates the polling period of the internal `PeriodicWorkThread` driving peak metering. */
    virtual void setPeakSamplingPeriod(std::chrono::milliseconds period) override;

private: /* Methods */
    void refreshDevices();
    void refreshDefaultDevice();
    void refreshProcesses();
    void peakSample();
    void onSystemPropertyChanged(UInt32 numberAddresses, const AudioObjectPropertyAddress *addresses);
    void onProcessPropertyChanged(UInt32 numberAddresses, const AudioObjectPropertyAddress *addresses);

private: /* Members */
    const MacOSCoreAudioApi &m_api;
    std::mutex m_mutex;
    std::atomic<bool> m_bDestroyed{false};
    std::atomic<bool> m_bLoggedProcessListUnavailable{false};
    std::atomic<bool> m_bLoggedNoOutputDevices{false};
    std::atomic<bool> m_bLoggedNoDefaultDevice{false};
    dispatch_queue_t m_listenerQueue = nullptr;
    AudioObjectPropertyListenerBlock m_systemListenerBlock = nullptr;
    AudioObjectPropertyListenerBlock m_processListenerBlock = nullptr;
    std::vector<AudioObjectPropertyAddress> m_registeredSystemListeners;
    std::set<AudioObjectID> m_trackedProcessObjects;
    ProcessDeviceTracker<AudioObjectID, AudioDeviceID> m_processDeviceTracker;
    std::shared_ptr<MacOSSessionStateCache> m_sessionStateCache;
    std::shared_ptr<VolumeMemory> m_pVolumeMemory; ///< Null when volume memory is off.
    std::map<AudioDeviceID, std::shared_ptr<MacOSAudioDevice>> m_devicesByAudioId;
    PeriodicWorkThread m_peakSamplingThread;
};

} // namespace vmx
