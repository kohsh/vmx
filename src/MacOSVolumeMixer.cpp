/* ==== Application Includes =============================================== */
#include "MacOSVolumeMixer.h"
#include "MacOSProcessTap.h"

/* ==== Standard Library Includes ========================================== */
#include <map>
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

/* ==== MacOSVolumeMixer Class ============================================= */
MacOSVolumeMixer::MacOSVolumeMixer()
  : m_sessionStateCache(std::make_shared<MacOSSessionStateCache>()),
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
    (void)AudioObjectSetPropertyData(
        kAudioObjectSystemObject,
        &runLoopAddress,
        0,
        nullptr,
        sizeof(runLoop),
        &runLoop
    );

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
        catch (...)
        {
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
        catch (...)
        {
        }
    });

    refreshDevices();
    refreshProcesses();

    const AudioObjectPropertyAddress systemAddresses[] = {
        { kAudioHardwarePropertyDevices,             kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain },
        { kAudioHardwarePropertyDefaultOutputDevice, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain },
        { kAudioHardwarePropertyProcessObjectList,   kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain },
    };

    for (const auto &address : systemAddresses)
    {
        if (AudioObjectHasProperty(kAudioObjectSystemObject, &address))
        {
            if (AudioObjectAddPropertyListenerBlock(kAudioObjectSystemObject, &address, m_listenerQueue, m_systemListenerBlock) == noErr)
            {
                m_registeredSystemListeners.push_back(address);
            }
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
        (void)AudioObjectRemovePropertyListenerBlock(kAudioObjectSystemObject, &address, m_listenerQueue, m_systemListenerBlock);
    }
    m_registeredSystemListeners.clear();

    std::set<AudioObjectID> processIdsToUnregister;
    {
        LOCK_GUARD(m_mutex);
        std::swap(processIdsToUnregister, m_trackedProcessObjects);
    }

    const AudioObjectPropertyAddress procDevicesAddress = {
        kAudioProcessPropertyDevices,
        kAudioObjectPropertyScopeOutput,
        kAudioObjectPropertyElementMain
    };
    for (AudioObjectID procId : processIdsToUnregister)
    {
        (void)AudioObjectRemovePropertyListenerBlock(procId, &procDevicesAddress, m_listenerQueue, m_processListenerBlock);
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
        kAudioObjectSystemObject,
        kAudioHardwarePropertyDevices,
        kAudioObjectPropertyScopeGlobal
    );

    const AudioDeviceID defaultDeviceId = macos::getPropertyData<AudioDeviceID>(
        kAudioObjectSystemObject,
        kAudioHardwarePropertyDefaultOutputDevice,
        kAudioObjectPropertyScopeGlobal
    ).value_or(kAudioObjectUnknown);

    std::set<AudioDeviceID> currentOutputIds;
    for (AudioDeviceID deviceId : allDeviceIds)
    {
        // Skip our own private tap aggregate devices
        if (auto uid = macos::getStringProperty(deviceId, kAudioDevicePropertyDeviceUID, kAudioObjectPropertyScopeGlobal))
        {
            if (uid->starts_with(MacOSProcessTap::kAggregateUidPrefix))
            {
                continue;
            }
        }

        if (macos::getOutputChannelCount(deviceId) > 0)
        {
            currentOutputIds.insert(deviceId);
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
            std::make_shared<MacOSAudioDevice>(deviceId, deviceId == defaultDeviceId, m_sessionStateCache)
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
    if (!macos::hasProperty(kAudioObjectSystemObject, kAudioHardwarePropertyProcessObjectList, kAudioObjectPropertyScopeGlobal))
    {
        return;
    }

    const auto processObjectIds = macos::getPropertyArray<AudioObjectID>(
        kAudioObjectSystemObject,
        kAudioHardwarePropertyProcessObjectList,
        kAudioObjectPropertyScopeGlobal
    );

    const pid_t selfPid = getpid();
    std::set<AudioObjectID> currentProcessSet;
    std::map<AudioDeviceID, std::set<AudioObjectID>> deviceToProcesses;

    for (AudioObjectID procId : processObjectIds)
    {
        // Never tap our own process (which outputs tapped audio via our private
        // aggregate devices), otherwise we would create a feedback loop.
        if (auto pid = macos::getPropertyData<pid_t>(procId, kAudioProcessPropertyPID, kAudioObjectPropertyScopeGlobal))
        {
            if (*pid == selfPid)
            {
                continue;
            }
        }

        currentProcessSet.insert(procId);

        const auto outputDevices = macos::getPropertyArray<AudioDeviceID>(
            procId,
            kAudioProcessPropertyDevices,
            kAudioObjectPropertyScopeOutput
        );

        for (AudioDeviceID devId : outputDevices)
        {
            deviceToProcesses[devId].insert(procId);
        }
    }

    std::vector<AudioObjectID> removedProcesses;
    std::vector<AudioObjectID> addedProcesses;
    std::vector<std::pair<AudioDeviceID, std::shared_ptr<MacOSAudioDevice>>> devicesSnapshot;
    {
        LOCK_GUARD(m_mutex);

        for (auto it = m_trackedProcessObjects.begin(); it != m_trackedProcessObjects.end();)
        {
            if (!currentProcessSet.contains(*it))
            {
                removedProcesses.push_back(*it);
                it = m_trackedProcessObjects.erase(it);
            }
            else
            {
                ++it;
            }
        }

        for (AudioObjectID procId : currentProcessSet)
        {
            if (!m_trackedProcessObjects.contains(procId))
            {
                addedProcesses.push_back(procId);
                m_trackedProcessObjects.insert(procId);
            }
        }

        devicesSnapshot.reserve(m_devicesByAudioId.size());
        for (const auto &entry : m_devicesByAudioId)
        {
            devicesSnapshot.emplace_back(entry.first, entry.second);
        }
    }

    // Sync device sessions (which may create/destroy process taps) outside m_mutex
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
    }

    // Add/remove process listeners outside m_mutex
    const AudioObjectPropertyAddress procDevicesAddress = {
        kAudioProcessPropertyDevices,
        kAudioObjectPropertyScopeOutput,
        kAudioObjectPropertyElementMain
    };

    for (AudioObjectID procId : removedProcesses)
    {
        (void)AudioObjectRemovePropertyListenerBlock(procId, &procDevicesAddress, m_listenerQueue, m_processListenerBlock);
    }

    for (AudioObjectID procId : addedProcesses)
    {
        if (AudioObjectHasProperty(procId, &procDevicesAddress))
        {
            (void)AudioObjectAddPropertyListenerBlock(procId, &procDevicesAddress, m_listenerQueue, m_processListenerBlock);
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

    if (bProcessesChanged)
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

/* ==== Factory Functions ================================================== */
std::unique_ptr<VolumeMixer>
createVolumeMixer()
{
    return std::make_unique<MacOSVolumeMixer>();
}

} // namespace vmx
