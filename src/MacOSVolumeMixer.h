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

class MacOSVolumeMixer : public VolumeMixer
{
public: /* Methods */
    MacOSVolumeMixer();

public: /* Virtual Methods */
    virtual ~MacOSVolumeMixer();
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
