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
 * Detaches `kAudioHardwarePropertyRunLoop` so CoreAudio delivers notifications on a dedicated
 * serial Grand Central Dispatch queue without requiring callers to run a `CFRunLoop`.
 * Tracks output device topology, default output changes, and per-process audio attachments
 * via `ProcessDeviceTracker`, while excluding internal `MacOSProcessTap` aggregate devices.
 */
class MacOSVolumeMixer : public VolumeMixer
{
public: /* Methods */
    /** @brief Initializes CoreAudio listeners, discovers output devices/processes, and starts paused peak sampling. */
    MacOSVolumeMixer();

public: /* Virtual Methods */
    /** @brief Stops peak sampling, unregisters HAL listeners, drains the GCD queue, and releases devices. */
    virtual ~MacOSVolumeMixer();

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
    std::map<AudioDeviceID, std::shared_ptr<MacOSAudioDevice>> m_devicesByAudioId;
    PeriodicWorkThread m_peakSamplingThread;
};

} // namespace vmx
