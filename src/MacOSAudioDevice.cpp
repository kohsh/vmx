/* ==== Application Includes =============================================== */
#include "MacOSAudioDevice.h"
#include <vmx/Log.h>

/* ==== Standard Library Includes ========================================== */
#include <algorithm>
#include <cmath>
#include <exception>
#include <utility>
#include <vector>

/* ==== Operating System Includes ========================================== */
#include <Block.h>

/* ==== Macros ============================================================= */
#define LOCK_GUARD(mutex_var) const std::lock_guard<decltype(mutex_var)> lock(mutex_var)

namespace vmx
{

/* ==== MacOSAudioDevice Class ============================================= */
MacOSAudioDevice::MacOSAudioDevice(
    AudioDeviceID deviceId,
    bool bDefaultDevice,
    std::shared_ptr<MacOSSessionStateCache> sessionStateCache,
    std::shared_ptr<VolumeMemory> volumeMemory,
    const MacOSCoreAudioApi &api
)
  : m_api(api),
    m_deviceId(deviceId),
    m_outputChannelCount(macos::getOutputChannelCount(m_api, deviceId)),
    m_sessionStateCache(std::move(sessionStateCache)),
    m_volumeMemory(std::move(volumeMemory))
{
    if (auto uid = macos::getStringProperty(m_api, m_deviceId, kAudioDevicePropertyDeviceUID, kAudioObjectPropertyScopeGlobal))
    {
        m_uid = *uid;
    }
    else
    {
        m_uid = std::to_string(m_deviceId);
        logMessage(LogLevel::Info, "MacOSAudioDevice",
            "Could not read UID for CoreAudio device " + m_uid + "; falling back to numeric device ID");
    }

    refreshName();
    refreshIconPath();
    refreshState();
    updateDefault(bDefaultDevice);
    refreshVolume();
    refreshMute();
    updatePeakSample(0.0f);

    m_listenerQueue = dispatch_queue_create("com.vmx.macos.device", DISPATCH_QUEUE_SERIAL);
    m_propertyListenerBlock = Block_copy(^(UInt32 numberAddresses, const AudioObjectPropertyAddress *addresses)
    {
        if (m_bDestroyed.load(std::memory_order_acquire))
        {
            return;
        }
        try
        {
            onPropertyChanged(numberAddresses, addresses);
        }
        catch (const std::exception &e)
        {
            logMessage(LogLevel::Info, "MacOSAudioDevice",
                "Unexpected exception in property listener for device '" + getName() + "' (" + m_uid + "): " + e.what());
        }
        catch (...)
        {
            logMessage(LogLevel::Info, "MacOSAudioDevice",
                "Unexpected unknown exception in property listener for device '" + getName() + "' (" + m_uid + ")");
        }
    });

    registerListenerIfPresent({ kAudioObjectPropertyName,                               kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain });
    registerListenerIfPresent({ kAudioDevicePropertyDeviceIsAlive,                      kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain });
    registerListenerIfPresent({ kAudioDevicePropertyJackIsConnected,                    kAudioObjectPropertyScopeOutput, kAudioObjectPropertyElementMain });
    registerListenerIfPresent({ kAudioHardwareServiceDeviceProperty_VirtualMainVolume,  kAudioObjectPropertyScopeOutput, kAudioObjectPropertyElementMain });
    registerListenerIfPresent({ kAudioDevicePropertyVolumeScalar,                       kAudioObjectPropertyScopeOutput, kAudioObjectPropertyElementMain });
    registerListenerIfPresent({ kAudioDevicePropertyMute,                               kAudioObjectPropertyScopeOutput, kAudioObjectPropertyElementMain });
    for (AudioObjectPropertyElement ch = 1; ch <= m_outputChannelCount; ++ch)
    {
        registerListenerIfPresent({ kAudioDevicePropertyVolumeScalar, kAudioObjectPropertyScopeOutput, ch });
        registerListenerIfPresent({ kAudioDevicePropertyMute,         kAudioObjectPropertyScopeOutput, ch });
    }
}

MacOSAudioDevice::~MacOSAudioDevice()
{
    m_bDestroyed.store(true, std::memory_order_release);

    for (const auto &address : m_registeredListeners)
    {
        (void)m_api.AudioObjectRemovePropertyListenerBlock(m_deviceId, &address, m_listenerQueue, m_propertyListenerBlock);
    }
    m_registeredListeners.clear();

    if (m_listenerQueue != nullptr)
    {
        dispatch_sync(m_listenerQueue, ^{});
        dispatch_release(m_listenerQueue);
        m_listenerQueue = nullptr;
    }

    if (m_propertyListenerBlock != nullptr)
    {
        Block_release(m_propertyListenerBlock);
        m_propertyListenerBlock = nullptr;
    }
}

void
MacOSAudioDevice::registerListenerIfPresent(const AudioObjectPropertyAddress &address)
{
    if (!m_api.AudioObjectHasProperty(m_deviceId, &address))
    {
        return;
    }

    const OSStatus status = m_api.AudioObjectAddPropertyListenerBlock(
        m_deviceId, &address, m_listenerQueue, m_propertyListenerBlock);
    if (status == noErr)
    {
        m_registeredListeners.push_back(address);
    }
    else
    {
        logMessage(LogLevel::Info, "MacOSAudioDevice",
            "Failed to register property listener (selector " + std::to_string(address.mSelector) +
            ") for device '" + getName() + "' (" + m_uid + "): OSStatus " + std::to_string(status));
    }
}

void
MacOSAudioDevice::setDefaultDevice(bool bDefaultDevice)
{
    updateDefault(bDefaultDevice);
}

void
MacOSAudioDevice::syncSessions(const std::set<AudioObjectID> &activeProcessObjectIds)
{
    std::vector<std::shared_ptr<MacOSAudioSession>> removedSessions;
    std::vector<std::shared_ptr<MacOSAudioSession>> retainedSessions;
    std::vector<std::string> removedSessionIds;
    std::vector<AudioObjectID> toCreate;

    {
        LOCK_GUARD(m_mutex);

        // Identify sessions no longer outputting to this device
        for (auto it = m_sessions.begin(); it != m_sessions.end();)
        {
            if (!activeProcessObjectIds.contains(it->first))
            {
                removedSessionIds.push_back(it->second->getId());
                removedSessions.push_back(std::move(it->second));
                it = m_sessions.erase(it);
            }
            else
            {
                retainedSessions.push_back(it->second);
                ++it;
            }
        }

        // Identify newly observed sessions outputting to this device
        for (AudioObjectID procId : activeProcessObjectIds)
        {
            if (!m_sessions.contains(procId))
            {
                toCreate.push_back(procId);
            }
        }
    }

    for (const auto &session : retainedSessions)
    {
        session->refreshState();
    }

    for (const auto &sessionId : removedSessionIds)
    {
        removeSession(sessionId);
    }
    // Destroy removed sessions (and their process taps) outside m_mutex
    removedSessions.clear();

    // Create new sessions (and their process taps) outside m_mutex
    std::vector<std::pair<AudioObjectID, std::shared_ptr<MacOSAudioSession>>> createdSessions;
    createdSessions.reserve(toCreate.size());
    for (AudioObjectID procId : toCreate)
    {
        createdSessions.emplace_back(
            procId,
            std::make_shared<MacOSAudioSession>(procId, m_deviceId, m_uid, m_sessionStateCache, m_volumeMemory, m_api)
        );
    }

    std::vector<std::shared_ptr<MacOSAudioSession>> duplicateSessions;
    if (!createdSessions.empty())
    {
        LOCK_GUARD(m_mutex);
        for (auto &entry : createdSessions)
        {
            auto [it, inserted] = m_sessions.emplace(entry.first, entry.second);
            if (inserted)
            {
                addSession(entry.second->getId(), entry.second);
            }
            else
            {
                duplicateSessions.push_back(std::move(entry.second));
            }
        }
    }
    duplicateSessions.clear();
}

void
MacOSAudioDevice::syncPeakOnlyTaps(const std::set<AudioObjectID> &activeTransientProcessObjectIds)
{
    std::vector<std::shared_ptr<MacOSProcessTap>> removedTaps;
    std::vector<AudioObjectID> toCreate;

    {
        LOCK_GUARD(m_mutex);

        for (auto it = m_peakOnlyTaps.begin(); it != m_peakOnlyTaps.end();)
        {
            if (!activeTransientProcessObjectIds.contains(it->first))
            {
                removedTaps.push_back(std::move(it->second));
                it = m_peakOnlyTaps.erase(it);
            }
            else
            {
                ++it;
            }
        }

        for (AudioObjectID procId : activeTransientProcessObjectIds)
        {
            if (!m_peakOnlyTaps.contains(procId))
            {
                toCreate.push_back(procId);
            }
        }
    }

    // Destroy removed taps outside m_mutex to avoid lock inversion with CoreAudio HAL
    removedTaps.clear();

    std::vector<std::pair<AudioObjectID, std::shared_ptr<MacOSProcessTap>>> createdTaps;
    createdTaps.reserve(toCreate.size());
    for (AudioObjectID procId : toCreate)
    {
        auto tap = MacOSProcessTap::create(
            procId,
            m_deviceId,
            m_uid,
            1.0f,
            false,
            nullptr,
            /*bMonitorOnly=*/true,
            m_api
        );
        if (tap && tap->isActive())
        {
            createdTaps.emplace_back(procId, std::shared_ptr<MacOSProcessTap>(std::move(tap)));
        }
    }

    std::vector<std::shared_ptr<MacOSProcessTap>> duplicateTaps;
    if (!createdTaps.empty())
    {
        LOCK_GUARD(m_mutex);
        for (auto &entry : createdTaps)
        {
            auto [it, inserted] = m_peakOnlyTaps.emplace(entry.first, entry.second);
            if (!inserted)
            {
                duplicateTaps.push_back(std::move(entry.second));
            }
        }
    }
    duplicateTaps.clear();
}

void
MacOSAudioDevice::peakSample()
{
    std::vector<std::shared_ptr<MacOSAudioSession>> sessionsSnapshot;
    std::vector<std::shared_ptr<MacOSProcessTap>> peakOnlyTapsSnapshot;
    {
        LOCK_GUARD(m_mutex);
        sessionsSnapshot.reserve(m_sessions.size());
        for (const auto &entry : m_sessions)
        {
            sessionsSnapshot.push_back(entry.second);
        }
        peakOnlyTapsSnapshot.reserve(m_peakOnlyTaps.size());
        for (const auto &entry : m_peakOnlyTaps)
        {
            peakOnlyTapsSnapshot.push_back(entry.second);
        }
    }

    float maxSessionPeak = 0.0f;
    for (const auto &session : sessionsSnapshot)
    {
        const float sessionPeak = session->peakSample();
        if (sessionPeak > maxSessionPeak)
        {
            maxSessionPeak = sessionPeak;
        }
    }
    for (const auto &tap : peakOnlyTapsSnapshot)
    {
        const float tapPeak = tap->consumePeak();
        if (tapPeak > maxSessionPeak)
        {
            maxSessionPeak = tapPeak;
        }
    }

    const float devicePeak = m_cachedMuted.load(std::memory_order_relaxed)
        ? 0.0f
        : std::clamp(maxSessionPeak * m_cachedVolume.load(std::memory_order_relaxed), 0.0f, 1.0f);
    updatePeakSample(devicePeak);
}

float
MacOSAudioDevice::readVolume() const
{
    if (auto vol = macos::getPropertyData<Float32>(m_api, m_deviceId, kAudioHardwareServiceDeviceProperty_VirtualMainVolume, kAudioObjectPropertyScopeOutput))
    {
        return std::clamp(static_cast<float>(*vol), 0.0f, 1.0f);
    }

    if (auto vol = macos::getPropertyData<Float32>(m_api, m_deviceId, kAudioDevicePropertyVolumeScalar, kAudioObjectPropertyScopeOutput))
    {
        return std::clamp(static_cast<float>(*vol), 0.0f, 1.0f);
    }

    // Fall back to per-channel volume average across all output channels if no main volume control exists
    float sum = 0.0f;
    UInt32 count = 0;
    for (AudioObjectPropertyElement ch = 1; ch <= m_outputChannelCount; ++ch)
    {
        if (auto vol = macos::getPropertyData<Float32>(m_api, m_deviceId, kAudioDevicePropertyVolumeScalar, kAudioObjectPropertyScopeOutput, ch))
        {
            sum += static_cast<float>(*vol);
            ++count;
        }
    }
    if (count > 0)
    {
        return std::clamp(sum / static_cast<float>(count), 0.0f, 1.0f);
    }

    return 1.0f;
}

bool
MacOSAudioDevice::readMute() const
{
    if (auto muted = macos::getPropertyData<UInt32>(m_api, m_deviceId, kAudioDevicePropertyMute, kAudioObjectPropertyScopeOutput))
    {
        return *muted != 0;
    }

    bool anyPresent = false;
    bool allMuted = true;
    for (AudioObjectPropertyElement ch = 1; ch <= m_outputChannelCount; ++ch)
    {
        if (auto muted = macos::getPropertyData<UInt32>(m_api, m_deviceId, kAudioDevicePropertyMute, kAudioObjectPropertyScopeOutput, ch))
        {
            anyPresent = true;
            if (*muted == 0)
            {
                allMuted = false;
            }
        }
    }
    return anyPresent ? allMuted : false;
}

AudioDevice::State
MacOSAudioDevice::readState() const
{
    if (auto alive = macos::getPropertyData<UInt32>(m_api, m_deviceId, kAudioDevicePropertyDeviceIsAlive, kAudioObjectPropertyScopeGlobal))
    {
        if (*alive == 0)
        {
            return State::NotPresent;
        }
    }

    if (auto connected = macos::getPropertyData<UInt32>(m_api, m_deviceId, kAudioDevicePropertyJackIsConnected, kAudioObjectPropertyScopeOutput))
    {
        if (*connected == 0)
        {
            return State::Unplugged;
        }
    }

    return State::Active;
}

void
MacOSAudioDevice::refreshName()
{
    LOCK_GUARD(m_mutex);
    if (auto name = macos::getStringProperty(m_api, m_deviceId, kAudioObjectPropertyName, kAudioObjectPropertyScopeGlobal))
    {
        m_bLoggedFallbackName.store(false, std::memory_order_relaxed);
        updateName(*name);
    }
    else
    {
        if (!m_bLoggedFallbackName.exchange(true, std::memory_order_relaxed))
        {
            logMessage(LogLevel::Info, "MacOSAudioDevice",
                "Could not read name for CoreAudio device " + m_uid + "; falling back to device UID");
        }
        updateName(m_uid);
    }
}

void
MacOSAudioDevice::refreshIconPath()
{
    LOCK_GUARD(m_mutex);
    if (auto iconPath = macos::getUrlPathProperty(m_api, m_deviceId, kAudioDevicePropertyIcon, kAudioObjectPropertyScopeGlobal))
    {
        updateIconPath(*iconPath);
    }
}

void
MacOSAudioDevice::refreshState()
{
    LOCK_GUARD(m_mutex);
    updateState(readState());
}

void
MacOSAudioDevice::refreshVolume()
{
    LOCK_GUARD(m_mutex);
    const float vol = readVolume();
    m_cachedVolume.store(vol, std::memory_order_relaxed);
    updateVolume(vol);
}

void
MacOSAudioDevice::refreshMute()
{
    LOCK_GUARD(m_mutex);
    const bool muted = readMute();
    m_cachedMuted.store(muted, std::memory_order_relaxed);
    updateMute(muted);
}

bool
MacOSAudioDevice::changeVolume(float volume)
{
    if (!std::isfinite(volume))
    {
        return false;
    }

    LOCK_GUARD(m_mutex);
    const Float32 clamped = static_cast<Float32>(std::clamp(volume, 0.0f, 1.0f));
    bool bFoundSettable = false;
    bool bApplied = false;

    if (macos::isPropertySettable(m_api, m_deviceId, kAudioHardwareServiceDeviceProperty_VirtualMainVolume, kAudioObjectPropertyScopeOutput))
    {
        bFoundSettable = true;
        const OSStatus status = macos::setPropertyData(
            m_api, m_deviceId, kAudioHardwareServiceDeviceProperty_VirtualMainVolume, kAudioObjectPropertyScopeOutput, clamped);
        bApplied = (status == noErr);
        if (!bApplied)
        {
            logMessage(LogLevel::Warning, "MacOSAudioDevice", "Failed to set virtual main volume: OSStatus " + std::to_string(status));
        }
    }
    else if (macos::isPropertySettable(m_api, m_deviceId, kAudioDevicePropertyVolumeScalar, kAudioObjectPropertyScopeOutput))
    {
        bFoundSettable = true;
        const OSStatus status = macos::setPropertyData(
            m_api, m_deviceId, kAudioDevicePropertyVolumeScalar, kAudioObjectPropertyScopeOutput, clamped);
        bApplied = (status == noErr);
        if (!bApplied)
        {
            logMessage(LogLevel::Warning, "MacOSAudioDevice", "Failed to set main volume scalar: OSStatus " + std::to_string(status));
        }
    }
    else
    {
        for (AudioObjectPropertyElement ch = 1; ch <= m_outputChannelCount; ++ch)
        {
            if (macos::isPropertySettable(m_api, m_deviceId, kAudioDevicePropertyVolumeScalar, kAudioObjectPropertyScopeOutput, ch))
            {
                bFoundSettable = true;
                const OSStatus status = macos::setPropertyData(
                    m_api, m_deviceId, kAudioDevicePropertyVolumeScalar, kAudioObjectPropertyScopeOutput, clamped, ch);
                if (status == noErr)
                {
                    bApplied = true;
                }
                else
                {
                    logMessage(LogLevel::Warning, "MacOSAudioDevice", "Failed to set channel volume scalar: OSStatus " + std::to_string(status));
                }
            }
        }
    }

    if (!bFoundSettable)
    {
        logMessage(LogLevel::Info, "MacOSAudioDevice",
            "Device '" + getName() + "' (" + m_uid + ") does not expose a settable volume control; volume change ignored");
    }

    const float actualVolume = readVolume();
    m_cachedVolume.store(actualVolume, std::memory_order_relaxed);
    updateVolume(actualVolume);
    return bApplied;
}

bool
MacOSAudioDevice::changeMute(bool bMuted)
{
    LOCK_GUARD(m_mutex);
    const UInt32 muteVal = bMuted ? 1u : 0u;
    bool bFoundSettable = false;
    bool bApplied = false;

    if (macos::isPropertySettable(m_api, m_deviceId, kAudioDevicePropertyMute, kAudioObjectPropertyScopeOutput))
    {
        bFoundSettable = true;
        const OSStatus status = macos::setPropertyData(
            m_api, m_deviceId, kAudioDevicePropertyMute, kAudioObjectPropertyScopeOutput, muteVal);
        bApplied = (status == noErr);
        if (!bApplied)
        {
            logMessage(LogLevel::Warning, "MacOSAudioDevice", "Failed to set device mute: OSStatus " + std::to_string(status));
        }
    }
    else
    {
        for (AudioObjectPropertyElement ch = 1; ch <= m_outputChannelCount; ++ch)
        {
            if (macos::isPropertySettable(m_api, m_deviceId, kAudioDevicePropertyMute, kAudioObjectPropertyScopeOutput, ch))
            {
                bFoundSettable = true;
                const OSStatus status = macos::setPropertyData(
                    m_api, m_deviceId, kAudioDevicePropertyMute, kAudioObjectPropertyScopeOutput, muteVal, ch);
                if (status == noErr)
                {
                    bApplied = true;
                }
                else
                {
                    logMessage(LogLevel::Warning, "MacOSAudioDevice", "Failed to set channel mute: OSStatus " + std::to_string(status));
                }
            }
        }
    }

    if (!bFoundSettable)
    {
        logMessage(LogLevel::Info, "MacOSAudioDevice",
            "Device '" + getName() + "' (" + m_uid + ") does not expose a settable mute control; mute change ignored");
    }

    const bool actualMuted = readMute();
    m_cachedMuted.store(actualMuted, std::memory_order_relaxed);
    updateMute(actualMuted);
    return bApplied;
}

void
MacOSAudioDevice::onPropertyChanged(
    UInt32 numberAddresses,
    const AudioObjectPropertyAddress *addresses
)
{
    if (addresses == nullptr)
    {
        return;
    }

    for (UInt32 i = 0; i < numberAddresses; ++i)
    {
        switch (addresses[i].mSelector)
        {
            case kAudioObjectPropertyName:
                refreshName();
                break;
            case kAudioDevicePropertyDeviceIsAlive:
            case kAudioDevicePropertyJackIsConnected:
                refreshState();
                break;
            case kAudioHardwareServiceDeviceProperty_VirtualMainVolume:
            case kAudioDevicePropertyVolumeScalar:
                refreshVolume();
                break;
            case kAudioDevicePropertyMute:
                refreshMute();
                break;
            default:
                break;
        }
    }
}

} // namespace vmx
