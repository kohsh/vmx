/* ==== Application Includes =============================================== */
#include "MacOSVolumeMixer.h"
#include "MacOSProcessPolicy.h"
#include "MacOSProcessTap.h"
#include "SystemSounds.h"
#include <vmx/Log.h>

/* ==== Standard Library Includes ========================================== */
#include <exception>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

/* ==== Operating System Includes ========================================== */
#include <Block.h>
#include <unistd.h>

/* ==== Macros ============================================================= */
#define LOCK_GUARD(mutex_var) const std::lock_guard<decltype(mutex_var)> lock(mutex_var)

namespace vmx
{

namespace
{

constexpr AudioObjectPropertyAddress kTrackedProcessAddresses[] = {
    { kAudioProcessPropertyDevices,         kAudioObjectPropertyScopeOutput, kAudioObjectPropertyElementMain },
    { kAudioProcessPropertyIsRunningOutput, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain },
};

bool isProcessRunningOutput(const MacOSCoreAudioApi &api, AudioObjectID procId)
{
    if (auto runningOut = macos::getPropertyData<UInt32>(
            api, procId, kAudioProcessPropertyIsRunningOutput, kAudioObjectPropertyScopeGlobal))
    {
        return *runningOut != 0;
    }
    if (auto running = macos::getPropertyData<UInt32>(
            api, procId, kAudioProcessPropertyIsRunning, kAudioObjectPropertyScopeGlobal))
    {
        return *running != 0;
    }
    return true;
}

} // namespace

/* ==== MacOSVolumeMixer Class ============================================= */
MacOSVolumeMixer::MacOSVolumeMixer(const VolumeMixerOptions &options, const MacOSCoreAudioApi &api)
  : m_api(api),
    m_sessionStateCache(std::make_shared<MacOSSessionStateCache>()),
    m_pVolumeMemory(options.volumeMemoryFile.empty()
        ? nullptr
        : std::make_shared<VolumeMemory>(options.volumeMemoryFile)),
    m_peakSamplingThread([this]() { peakSample(); }, std::chrono::milliseconds(0))
{
    // Instruct CoreAudio HAL to deliver property notifications on its own
    // background thread rather than requiring callers to pump a CFRunLoop.
    CFRunLoopRef runLoop = nullptr;
    const AudioObjectPropertyAddress runLoopAddress = {
        kAudioHardwarePropertyRunLoop,
        kAudioObjectPropertyScopeGlobal,
        kAudioObjectPropertyElementMain
    };
    const OSStatus runLoopStatus = m_api.AudioObjectSetPropertyData(
        kAudioObjectSystemObject,
        &runLoopAddress,
        0,
        nullptr,
        sizeof(runLoop),
        &runLoop
    );
    if (runLoopStatus != noErr)
    {
        logMessage(LogLevel::Info, "MacOSVolumeMixer",
            "Failed to detach CoreAudio HAL run loop (OSStatus " + std::to_string(runLoopStatus) +
            "); property notifications may require an active CFRunLoop");
    }

    m_listenerQueue = dispatch_queue_create("com.vmx.macos.mixer", DISPATCH_QUEUE_SERIAL);
    m_systemListenerBlock = Block_copy(^(UInt32 numberAddresses, const AudioObjectPropertyAddress *addresses)
    {
        if (m_bDestroyed.load(std::memory_order_acquire))
        {
            return;
        }
        try
        {
            onSystemPropertyChanged(numberAddresses, addresses);
        }
        catch (const std::exception &e)
        {
            logMessage(LogLevel::Info, "MacOSVolumeMixer",
                std::string("Unexpected exception in system property listener: ") + e.what());
        }
        catch (...)
        {
            logMessage(LogLevel::Info, "MacOSVolumeMixer",
                "Unexpected unknown exception in system property listener");
        }
    });
    m_processListenerBlock = Block_copy(^(UInt32 numberAddresses, const AudioObjectPropertyAddress *addresses)
    {
        if (m_bDestroyed.load(std::memory_order_acquire))
        {
            return;
        }
        try
        {
            onProcessPropertyChanged(numberAddresses, addresses);
        }
        catch (const std::exception &e)
        {
            logMessage(LogLevel::Info, "MacOSVolumeMixer",
                std::string("Unexpected exception in process property listener: ") + e.what());
        }
        catch (...)
        {
            logMessage(LogLevel::Info, "MacOSVolumeMixer",
                "Unexpected unknown exception in process property listener");
        }
    });

    refreshDevices();
    refreshProcesses();

    const AudioObjectPropertyAddress systemAddresses[] = {
        { kAudioHardwarePropertyDevices,             kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain },
        { kAudioHardwarePropertyDefaultOutputDevice, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain },
        { kAudioHardwarePropertyDefaultSystemOutputDevice, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain },
        { kAudioHardwarePropertyProcessObjectList,   kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain },
    };

    for (const auto &address : systemAddresses)
    {
        if (m_api.AudioObjectHasProperty(kAudioObjectSystemObject, &address))
        {
            const OSStatus status = m_api.AudioObjectAddPropertyListenerBlock(
                kAudioObjectSystemObject, &address, m_listenerQueue, m_systemListenerBlock);
            if (status == noErr)
            {
                m_registeredSystemListeners.push_back(address);
            }
            else
            {
                logMessage(LogLevel::Info, "MacOSVolumeMixer",
                    "Failed to register CoreAudio system listener (selector " +
                    std::to_string(address.mSelector) + "): OSStatus " + std::to_string(status));
            }
        }
        else if (address.mSelector != kAudioHardwarePropertyProcessObjectList)
        {
            logMessage(LogLevel::Info, "MacOSVolumeMixer",
                "CoreAudio system property (selector " + std::to_string(address.mSelector) +
                ") is unavailable; live updates for it will be disabled");
        }
    }
}

MacOSVolumeMixer::~MacOSVolumeMixer()
{
    m_bDestroyed.store(true, std::memory_order_release);
    m_peakSamplingThread.stop();

    // Unregister CoreAudio listeners without holding m_mutex to avoid deadlocks
    // with in-flight HAL notification callbacks.
    for (const auto &address : m_registeredSystemListeners)
    {
        (void)m_api.AudioObjectRemovePropertyListenerBlock(kAudioObjectSystemObject, &address, m_listenerQueue, m_systemListenerBlock);
    }
    m_registeredSystemListeners.clear();

    std::set<AudioObjectID> processIdsToUnregister;
    {
        LOCK_GUARD(m_mutex);
        std::swap(processIdsToUnregister, m_trackedProcessObjects);
    }

    for (AudioObjectID procId : processIdsToUnregister)
    {
        for (const auto &address : kTrackedProcessAddresses)
        {
            (void)m_api.AudioObjectRemovePropertyListenerBlock(procId, &address, m_listenerQueue, m_processListenerBlock);
        }
    }

    if (m_listenerQueue != nullptr)
    {
        dispatch_sync(m_listenerQueue, ^{});
        dispatch_release(m_listenerQueue);
        m_listenerQueue = nullptr;
    }

    if (m_systemListenerBlock != nullptr)
    {
        Block_release(m_systemListenerBlock);
        m_systemListenerBlock = nullptr;
    }

    if (m_processListenerBlock != nullptr)
    {
        Block_release(m_processListenerBlock);
        m_processListenerBlock = nullptr;
    }

    std::map<AudioDeviceID, std::shared_ptr<MacOSAudioDevice>> devicesToDestroy;
    {
        LOCK_GUARD(m_mutex);
        std::swap(devicesToDestroy, m_devicesByAudioId);
    }
    devicesToDestroy.clear();
}

void
MacOSVolumeMixer::setPeakSamplingPeriod(std::chrono::milliseconds period)
{
    m_peakSamplingThread.changePeriod(period);
}

void
MacOSVolumeMixer::peakSample()
{
    std::vector<std::shared_ptr<MacOSAudioDevice>> devicesSnapshot;
    {
        LOCK_GUARD(m_mutex);
        devicesSnapshot.reserve(m_devicesByAudioId.size());
        for (const auto &entry : m_devicesByAudioId)
        {
            devicesSnapshot.push_back(entry.second);
        }
    }

    for (const auto &device : devicesSnapshot)
    {
        device->peakSample();
    }
}

void
MacOSVolumeMixer::refreshDevices()
{
    const auto allDeviceIds = macos::getPropertyArray<AudioDeviceID>(
        m_api,
        kAudioObjectSystemObject,
        kAudioHardwarePropertyDevices,
        kAudioObjectPropertyScopeGlobal
    );

    const AudioDeviceID defaultDeviceId = macos::getPropertyData<AudioDeviceID>(
        m_api,
        kAudioObjectSystemObject,
        kAudioHardwarePropertyDefaultOutputDevice,
        kAudioObjectPropertyScopeGlobal
    ).value_or(kAudioObjectUnknown);

    std::set<AudioDeviceID> currentOutputIds;
    for (AudioDeviceID deviceId : allDeviceIds)
    {
        // Skip our own private tap aggregate devices
        if (auto uid = macos::getStringProperty(m_api, deviceId, kAudioDevicePropertyDeviceUID, kAudioObjectPropertyScopeGlobal))
        {
            if (uid->starts_with(MacOSProcessTap::kAggregateUidPrefix))
            {
                continue;
            }
        }

        if (macos::getOutputChannelCount(m_api, deviceId) > 0)
        {
            currentOutputIds.insert(deviceId);
        }
    }

    if (currentOutputIds.empty())
    {
        if (!m_bLoggedNoOutputDevices.exchange(true, std::memory_order_relaxed))
        {
            logMessage(LogLevel::Info, "MacOSVolumeMixer", "No active CoreAudio output devices found");
        }
    }
    else
    {
        m_bLoggedNoOutputDevices.store(false, std::memory_order_relaxed);
        if (defaultDeviceId == kAudioObjectUnknown)
        {
            if (!m_bLoggedNoDefaultDevice.exchange(true, std::memory_order_relaxed))
            {
                logMessage(LogLevel::Info, "MacOSVolumeMixer", "No default CoreAudio output device is currently set");
            }
        }
        else
        {
            m_bLoggedNoDefaultDevice.store(false, std::memory_order_relaxed);
        }
    }

    std::vector<std::shared_ptr<MacOSAudioDevice>> removedDevices;
    std::vector<std::string> removedDeviceUids;
    std::vector<AudioDeviceID> devicesToCreate;

    {
        LOCK_GUARD(m_mutex);

        // Remove unplugged/removed output devices
        for (auto it = m_devicesByAudioId.begin(); it != m_devicesByAudioId.end();)
        {
            if (!currentOutputIds.contains(it->first))
            {
                removedDeviceUids.push_back(it->second->getUid());
                removedDevices.push_back(std::move(it->second));
                it = m_devicesByAudioId.erase(it);
            }
            else
            {
                it->second->setDefaultDevice(it->first == defaultDeviceId);
                ++it;
            }
        }

        // Identify newly discovered output devices
        for (AudioDeviceID deviceId : currentOutputIds)
        {
            if (!m_devicesByAudioId.contains(deviceId))
            {
                devicesToCreate.push_back(deviceId);
            }
        }
    }

    for (const auto &uid : removedDeviceUids)
    {
        removeDevice(uid);
    }
    // Destroy removed devices (and their sessions/taps) outside m_mutex
    removedDevices.clear();

    // Create newly discovered devices outside m_mutex
    std::vector<std::pair<AudioDeviceID, std::shared_ptr<MacOSAudioDevice>>> createdDevices;
    createdDevices.reserve(devicesToCreate.size());
    for (AudioDeviceID deviceId : devicesToCreate)
    {
        createdDevices.emplace_back(
            deviceId,
            std::make_shared<MacOSAudioDevice>(deviceId, deviceId == defaultDeviceId, m_sessionStateCache, m_pVolumeMemory, m_api)
        );
    }

    std::vector<std::shared_ptr<MacOSAudioDevice>> duplicateDevices;
    if (!createdDevices.empty())
    {
        LOCK_GUARD(m_mutex);
        for (auto &entry : createdDevices)
        {
            auto [it, inserted] = m_devicesByAudioId.emplace(entry.first, entry.second);
            if (inserted)
            {
                addDevice(entry.second->getUid(), entry.second);
            }
            else
            {
                duplicateDevices.push_back(std::move(entry.second));
            }
        }
    }
    duplicateDevices.clear();
}

void
MacOSVolumeMixer::refreshDefaultDevice()
{
    const AudioDeviceID defaultDeviceId = macos::getPropertyData<AudioDeviceID>(
        m_api,
        kAudioObjectSystemObject,
        kAudioHardwarePropertyDefaultOutputDevice,
        kAudioObjectPropertyScopeGlobal
    ).value_or(kAudioObjectUnknown);

    LOCK_GUARD(m_mutex);
    for (auto &entry : m_devicesByAudioId)
    {
        entry.second->setDefaultDevice(entry.first == defaultDeviceId);
    }
}

void
MacOSVolumeMixer::refreshProcesses()
{
    if (!macos::hasProperty(m_api, kAudioObjectSystemObject, kAudioHardwarePropertyProcessObjectList, kAudioObjectPropertyScopeGlobal))
    {
        if (!m_bLoggedProcessListUnavailable.exchange(true, std::memory_order_relaxed))
        {
            logMessage(LogLevel::Info, "MacOSVolumeMixer",
                "CoreAudio process object list property is unavailable; per-app audio session discovery and control are disabled");
        }
        return;
    }

    const auto processObjectIds = macos::getPropertyArray<AudioObjectID>(
        m_api,
        kAudioObjectSystemObject,
        kAudioHardwarePropertyProcessObjectList,
        kAudioObjectPropertyScopeGlobal
    );

    const std::optional<AudioDeviceID> defaultDeviceId = macos::getPropertyData<AudioDeviceID>(
        m_api,
        kAudioObjectSystemObject,
        kAudioHardwarePropertyDefaultOutputDevice,
        kAudioObjectPropertyScopeGlobal
    );

    // Sound effects and alerts play on the "system output" device (Sound settings:
    // "Play sound effects through"), which is usually the default output device.
    std::optional<AudioDeviceID> systemOutputDeviceId = macos::getPropertyData<AudioDeviceID>(
        m_api,
        kAudioObjectSystemObject,
        kAudioHardwarePropertyDefaultSystemOutputDevice,
        kAudioObjectPropertyScopeGlobal
    );
    if (!systemOutputDeviceId.has_value() || *systemOutputDeviceId == kAudioObjectUnknown)
    {
        systemOutputDeviceId = defaultDeviceId;
    }

    const pid_t selfPid = getpid();
    std::set<AudioObjectID> allTrackedProcesses;
    std::set<AudioObjectID> visibleProcessSet;
    // The system sounds daemon is always present, like Windows' System Sounds session:
    // pinned to the system output device while it plays nothing.
    std::map<AudioObjectID, AudioDeviceID> pinnedProcesses;
    std::map<AudioObjectID, std::set<AudioDeviceID>> currentProcessDevices;
    // Transient built-in macOS daemons (e.g. PowerChime, NotificationCenter, Siri) never
    // appear in the session list; while actively outputting audio they get hidden peak-only taps.
    std::map<AudioObjectID, std::set<AudioDeviceID>> transientActiveDevices;

    for (AudioObjectID procId : processObjectIds)
    {
        // Never tap our own process (which outputs tapped audio via our private
        // aggregate devices), otherwise we would create a feedback loop.
        pid_t procPid = 0;
        std::string executablePath;
        if (auto pid = macos::getPropertyData<pid_t>(m_api, procId, kAudioProcessPropertyPID, kAudioObjectPropertyScopeGlobal))
        {
            if (*pid == selfPid)
            {
                continue;
            }
            procPid = *pid;
            executablePath = macos::getProcessExecutablePath(procPid);
        }

        allTrackedProcesses.insert(procId);

        const std::string bundleId = macos::getStringProperty(
            m_api, procId, kAudioProcessPropertyBundleID, kAudioObjectPropertyScopeGlobal).value_or("");

        std::string responsibleAppPath;
        if (isMacOSWebKitHelperProcess(executablePath, bundleId))
        {
            responsibleAppPath = macos::getResponsibleExecutablePath(procPid);
        }

        const auto outputDevices = macos::getPropertyArray<AudioDeviceID>(
            m_api,
            procId,
            kAudioProcessPropertyDevices,
            kAudioObjectPropertyScopeOutput
        );

        if (isMacOSTransientSystemProcess(executablePath, bundleId, responsibleAppPath))
        {
            if (!outputDevices.empty() && isProcessRunningOutput(m_api, procId))
            {
                auto &procDevices = transientActiveDevices[procId];
                for (AudioDeviceID devId : outputDevices)
                {
                    procDevices.insert(devId);
                }
            }
            continue;
        }

        visibleProcessSet.insert(procId);

        if (systemOutputDeviceId.has_value() && *systemOutputDeviceId != kAudioObjectUnknown)
        {
            if (isMacOSSystemSoundsProcess(executablePath, bundleId))
            {
                pinnedProcesses[procId] = *systemOutputDeviceId;
            }
        }

        auto &procDevices = currentProcessDevices[procId];
        for (AudioDeviceID devId : outputDevices)
        {
            procDevices.insert(devId);
        }
    }

    std::vector<AudioObjectID> removedProcesses;
    std::vector<AudioObjectID> addedProcesses;
    std::vector<std::pair<AudioDeviceID, std::shared_ptr<MacOSAudioDevice>>> devicesSnapshot;
    std::map<AudioDeviceID, std::set<AudioObjectID>> deviceToProcesses;
    std::map<AudioDeviceID, std::set<AudioObjectID>> deviceToPeakOnlyProcesses;
    {
        LOCK_GUARD(m_mutex);

        for (auto it = m_trackedProcessObjects.begin(); it != m_trackedProcessObjects.end();)
        {
            if (!allTrackedProcesses.contains(*it))
            {
                removedProcesses.push_back(*it);
                it = m_trackedProcessObjects.erase(it);
            }
            else
            {
                ++it;
            }
        }

        for (AudioObjectID procId : allTrackedProcesses)
        {
            if (!m_trackedProcessObjects.contains(procId))
            {
                addedProcesses.push_back(procId);
                m_trackedProcessObjects.insert(procId);
            }
        }

        std::set<AudioDeviceID> knownDeviceIds;
        devicesSnapshot.reserve(m_devicesByAudioId.size());
        for (const auto &entry : m_devicesByAudioId)
        {
            knownDeviceIds.insert(entry.first);
            devicesSnapshot.emplace_back(entry.first, entry.second);
        }

        const std::optional<AudioDeviceID> validDefaultDevice =
            (defaultDeviceId.has_value() && *defaultDeviceId != kAudioObjectUnknown)
                ? defaultDeviceId
                : std::nullopt;
        deviceToProcesses = m_processDeviceTracker.resolve(
            visibleProcessSet,
            currentProcessDevices,
            knownDeviceIds,
            validDefaultDevice,
            pinnedProcesses
        );

        for (const auto &[procId, devIds] : transientActiveDevices)
        {
            for (AudioDeviceID devId : devIds)
            {
                if (knownDeviceIds.contains(devId))
                {
                    deviceToPeakOnlyProcesses[devId].insert(procId);
                }
            }
        }
    }

    // Sync device sessions and hidden transient peak taps (which may create/destroy
    // process taps) outside m_mutex.
    for (auto &entry : devicesSnapshot)
    {
        auto procIt = deviceToProcesses.find(entry.first);
        if (procIt != deviceToProcesses.end())
        {
            entry.second->syncSessions(procIt->second);
        }
        else
        {
            entry.second->syncSessions({});
        }

        auto peakIt = deviceToPeakOnlyProcesses.find(entry.first);
        if (peakIt != deviceToPeakOnlyProcesses.end())
        {
            entry.second->syncPeakOnlyTaps(peakIt->second);
        }
        else
        {
            entry.second->syncPeakOnlyTaps({});
        }
    }

    // Add/remove process listeners outside m_mutex
    for (AudioObjectID procId : removedProcesses)
    {
        for (const auto &address : kTrackedProcessAddresses)
        {
            (void)m_api.AudioObjectRemovePropertyListenerBlock(procId, &address, m_listenerQueue, m_processListenerBlock);
        }
    }

    for (AudioObjectID procId : addedProcesses)
    {
        for (const auto &address : kTrackedProcessAddresses)
        {
            if (m_api.AudioObjectHasProperty(procId, &address))
            {
                const OSStatus status = m_api.AudioObjectAddPropertyListenerBlock(
                    procId, &address, m_listenerQueue, m_processListenerBlock);
                if (status != noErr)
                {
                    logMessage(LogLevel::Info, "MacOSVolumeMixer",
                        "Failed to register process listener (selector " +
                        std::to_string(address.mSelector) + ") for process object " +
                        std::to_string(procId) + ": OSStatus " + std::to_string(status));
                }
            }
        }
    }
}

void
MacOSVolumeMixer::onSystemPropertyChanged(
    UInt32 numberAddresses,
    const AudioObjectPropertyAddress *addresses
)
{
    if (addresses == nullptr)
    {
        return;
    }

    bool bDevicesChanged = false;
    bool bDefaultChanged = false;
    bool bProcessesChanged = false;

    for (UInt32 i = 0; i < numberAddresses; ++i)
    {
        switch (addresses[i].mSelector)
        {
            case kAudioHardwarePropertyDevices:
                bDevicesChanged = true;
                bProcessesChanged = true;
                break;
            case kAudioHardwarePropertyDefaultOutputDevice:
                bDefaultChanged = true;
                break;
            case kAudioHardwarePropertyDefaultSystemOutputDevice:
                // Moves the system sounds session to the new sound effects device.
                bProcessesChanged = true;
                break;
            case kAudioHardwarePropertyProcessObjectList:
                bProcessesChanged = true;
                break;
            default:
                break;
        }
    }

    if (bDevicesChanged)
    {
        refreshDevices();
    }
    else if (bDefaultChanged)
    {
        refreshDefaultDevice();
    }

    if (bProcessesChanged || bDefaultChanged)
    {
        refreshProcesses();
    }
}

void
MacOSVolumeMixer::onProcessPropertyChanged(
    UInt32 numberAddresses,
    const AudioObjectPropertyAddress *addresses
)
{
    (void)numberAddresses;
    (void)addresses;
    refreshProcesses();
}

std::string
MacOSVolumeMixer::volumeMemoryError() const
{
    return m_pVolumeMemory ? m_pVolumeMemory->lastError() : std::string();
}

/* ==== Factory Functions ================================================== */
std::unique_ptr<VolumeMixer>
createVolumeMixer(const VolumeMixerOptions &options)
{
    return std::make_unique<MacOSVolumeMixer>(options);
}

} // namespace vmx
