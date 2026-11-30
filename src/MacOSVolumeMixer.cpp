/* ==== Application Includes =============================================== */
#include "MacOSVolumeMixer.h"

/* ==== Standard Library Includes ========================================== */
#include <algorithm>
#include <cstring>
#include <optional>
#include <set>
#include <string>
#include <vector>

/* ==== Operating System Includes ========================================== */
#include <Block.h>
#include <libproc.h>
#include <unistd.h>

/* ==== Macros ============================================================= */
#define LOCK_GUARD(mutex_var) const std::lock_guard<decltype(mutex_var)> lock(mutex_var)

namespace vmx
{

namespace
{

template <typename CFType>
class ScopedCFRef
{
public:
    explicit ScopedCFRef(CFType ref = nullptr)
      : m_ref(ref)
    {
    }

    ~ScopedCFRef()
    {
        if (m_ref != nullptr)
        {
            CFRelease(m_ref);
        }
    }

    ScopedCFRef(const ScopedCFRef&) = delete;
    ScopedCFRef& operator=(const ScopedCFRef&) = delete;

    CFType get() const { return m_ref; }
    CFType* outPtr() { return &m_ref; }
    explicit operator bool() const { return m_ref != nullptr; }

private:
    CFType m_ref = nullptr;
};

std::string cfStringToUtf8(CFStringRef cfStr)
{
    if (cfStr == nullptr)
    {
        return "";
    }

    if (const char *direct = CFStringGetCStringPtr(cfStr, kCFStringEncodingUTF8))
    {
        return std::string(direct);
    }

    const CFIndex length = CFStringGetLength(cfStr);
    const CFIndex maxSize = CFStringGetMaximumSizeForEncoding(length, kCFStringEncodingUTF8) + 1;
    std::string result(static_cast<size_t>(maxSize), '\0');
    if (CFStringGetCString(cfStr, result.data(), maxSize, kCFStringEncodingUTF8))
    {
        result.resize(std::strlen(result.c_str()));
        return result;
    }

    return "";
}

bool hasProperty(
    AudioObjectID objectId,
    AudioObjectPropertySelector selector,
    AudioObjectPropertyScope scope,
    AudioObjectPropertyElement element = kAudioObjectPropertyElementMain
)
{
    const AudioObjectPropertyAddress address = { selector, scope, element };
    return AudioObjectHasProperty(objectId, &address) != 0;
}

bool isPropertySettable(
    AudioObjectID objectId,
    AudioObjectPropertySelector selector,
    AudioObjectPropertyScope scope,
    AudioObjectPropertyElement element = kAudioObjectPropertyElementMain
)
{
    const AudioObjectPropertyAddress address = { selector, scope, element };
    if (!AudioObjectHasProperty(objectId, &address))
    {
        return false;
    }

    Boolean settable = false;
    if (AudioObjectIsPropertySettable(objectId, &address, &settable) != noErr)
    {
        return false;
    }
    return settable != 0;
}

template <typename T>
std::optional<T> getPropertyData(
    AudioObjectID objectId,
    AudioObjectPropertySelector selector,
    AudioObjectPropertyScope scope,
    AudioObjectPropertyElement element = kAudioObjectPropertyElementMain
)
{
    const AudioObjectPropertyAddress address = { selector, scope, element };
    if (!AudioObjectHasProperty(objectId, &address))
    {
        return std::nullopt;
    }

    T value{};
    UInt32 dataSize = sizeof(T);
    if (AudioObjectGetPropertyData(objectId, &address, 0, nullptr, &dataSize, &value) != noErr)
    {
        return std::nullopt;
    }
    return value;
}

template <typename T>
OSStatus setPropertyData(
    AudioObjectID objectId,
    AudioObjectPropertySelector selector,
    AudioObjectPropertyScope scope,
    const T &value,
    AudioObjectPropertyElement element = kAudioObjectPropertyElementMain
)
{
    const AudioObjectPropertyAddress address = { selector, scope, element };
    return AudioObjectSetPropertyData(objectId, &address, 0, nullptr, sizeof(T), &value);
}

template <typename T>
std::vector<T> getPropertyArray(
    AudioObjectID objectId,
    AudioObjectPropertySelector selector,
    AudioObjectPropertyScope scope,
    AudioObjectPropertyElement element = kAudioObjectPropertyElementMain
)
{
    const AudioObjectPropertyAddress address = { selector, scope, element };
    if (!AudioObjectHasProperty(objectId, &address))
    {
        return {};
    }

    UInt32 dataSize = 0;
    if (AudioObjectGetPropertyDataSize(objectId, &address, 0, nullptr, &dataSize) != noErr || dataSize == 0)
    {
        return {};
    }

    std::vector<T> items(dataSize / sizeof(T));
    if (AudioObjectGetPropertyData(objectId, &address, 0, nullptr, &dataSize, items.data()) != noErr)
    {
        return {};
    }
    items.resize(dataSize / sizeof(T));
    return items;
}

std::optional<std::string> getStringProperty(
    AudioObjectID objectId,
    AudioObjectPropertySelector selector,
    AudioObjectPropertyScope scope,
    AudioObjectPropertyElement element = kAudioObjectPropertyElementMain
)
{
    const AudioObjectPropertyAddress address = { selector, scope, element };
    if (!AudioObjectHasProperty(objectId, &address))
    {
        return std::nullopt;
    }

    ScopedCFRef<CFStringRef> cfStr;
    UInt32 dataSize = sizeof(CFStringRef);
    if (AudioObjectGetPropertyData(objectId, &address, 0, nullptr, &dataSize, cfStr.outPtr()) != noErr)
    {
        return std::nullopt;
    }
    if (!cfStr)
    {
        return std::nullopt;
    }
    return cfStringToUtf8(cfStr.get());
}

std::optional<std::string> getUrlPathProperty(
    AudioObjectID objectId,
    AudioObjectPropertySelector selector,
    AudioObjectPropertyScope scope,
    AudioObjectPropertyElement element = kAudioObjectPropertyElementMain
)
{
    const AudioObjectPropertyAddress address = { selector, scope, element };
    if (!AudioObjectHasProperty(objectId, &address))
    {
        return std::nullopt;
    }

    ScopedCFRef<CFURLRef> cfUrl;
    UInt32 dataSize = sizeof(CFURLRef);
    if (AudioObjectGetPropertyData(objectId, &address, 0, nullptr, &dataSize, cfUrl.outPtr()) != noErr)
    {
        return std::nullopt;
    }
    if (!cfUrl)
    {
        return std::nullopt;
    }

    ScopedCFRef<CFStringRef> pathStr(CFURLCopyFileSystemPath(cfUrl.get(), kCFURLPOSIXPathStyle));
    if (!pathStr)
    {
        return std::nullopt;
    }
    return cfStringToUtf8(pathStr.get());
}

UInt32 getOutputChannelCount(AudioDeviceID deviceId)
{
    const AudioObjectPropertyAddress address = {
        kAudioDevicePropertyStreamConfiguration,
        kAudioObjectPropertyScopeOutput,
        kAudioObjectPropertyElementMain
    };
    if (!AudioObjectHasProperty(deviceId, &address))
    {
        return 0;
    }

    UInt32 dataSize = 0;
    if (AudioObjectGetPropertyDataSize(deviceId, &address, 0, nullptr, &dataSize) != noErr || dataSize == 0)
    {
        return 0;
    }

    std::vector<UInt8> buffer(dataSize);
    auto *bufferList = reinterpret_cast<AudioBufferList*>(buffer.data());
    if (AudioObjectGetPropertyData(deviceId, &address, 0, nullptr, &dataSize, bufferList) != noErr)
    {
        return 0;
    }

    UInt32 totalChannels = 0;
    for (UInt32 i = 0; i < bufferList->mNumberBuffers; ++i)
    {
        totalChannels += bufferList->mBuffers[i].mNumberChannels;
    }
    return totalChannels;
}

std::string resolveProcessName(pid_t pid, const std::string &bundleId, std::string &outAppPath)
{
    outAppPath.clear();

    if (pid > 0)
    {
        char pathBuf[PROC_PIDPATHINFO_MAXSIZE] = { 0 };
        const int len = proc_pidpath(pid, pathBuf, sizeof(pathBuf));
        if (len > 0)
        {
            const std::string fullPath(pathBuf, static_cast<size_t>(len));

            // If inside a .app bundle, prefer the bundle's display name (e.g. "Safari")
            const size_t appPos = fullPath.find(".app/");
            if (appPos != std::string::npos)
            {
                outAppPath = fullPath.substr(0, appPos + 4);
                const size_t slashPos = fullPath.rfind('/', appPos);
                if (slashPos != std::string::npos && appPos > slashPos + 1)
                {
                    return fullPath.substr(slashPos + 1, appPos - slashPos - 1);
                }
            }

            const size_t slashPos = fullPath.rfind('/');
            if (slashPos != std::string::npos && slashPos + 1 < fullPath.size())
            {
                return fullPath.substr(slashPos + 1);
            }
            return fullPath;
        }
    }

    if (!bundleId.empty())
    {
        const size_t dotPos = bundleId.rfind('.');
        if (dotPos != std::string::npos && dotPos + 1 < bundleId.size())
        {
            return bundleId.substr(dotPos + 1);
        }
        return bundleId;
    }

    return "PID " + std::to_string(pid);
}

} // namespace

/* ==== MacOSAudioSession Class ============================================ */
MacOSAudioSession::MacOSAudioSession(
    AudioObjectID processObjectId,
    AudioDeviceID targetDeviceId,
    const std::string &targetDeviceUid,
    std::shared_ptr<MacOSSessionStateCache> stateCache
)
  : m_processObjectId(processObjectId),
    m_id(std::to_string(processObjectId)),
    m_stateCache(std::move(stateCache))
{
    if (auto pid = getPropertyData<pid_t>(m_processObjectId, kAudioProcessPropertyPID, kAudioObjectPropertyScopeGlobal))
    {
        m_pid = *pid;
        if (m_pid > 0)
        {
            updateProcessId(static_cast<uint32_t>(m_pid));
        }
    }

    if (auto bundleId = getStringProperty(m_processObjectId, kAudioProcessPropertyBundleID, kAudioObjectPropertyScopeGlobal))
    {
        m_bundleId = *bundleId;
    }

    std::string appPath;
    const std::string name = resolveProcessName(m_pid, m_bundleId, appPath);
    updateName(name.empty() ? m_id : name);
    updateIconPath(appPath);

    const MacOSSessionSettings initialSettings = m_stateCache
        ? m_stateCache->lookup(m_pid, m_bundleId)
        : MacOSSessionSettings{};

    // Create a TCC-gated CoreAudio process tap for per-session volume, mute,
    // and peak metering. Degrades gracefully if TCC permission is denied or
    // the OS does not support process tapping.
    m_processTap = MacOSProcessTap::create(m_processObjectId, targetDeviceId, targetDeviceUid);
    if (!m_processTap || !m_processTap->isActive())
    {
        updateControlCapability(ControlCapability::Unsupported);
    }
    else
    {
        m_processTap->setVolume(initialSettings.volume);
        m_processTap->setMute(initialSettings.bMuted);
        if (m_processTap->isAuthorized())
        {
            updateControlCapability(ControlCapability::Full);
        }
        else
        {
            updateControlCapability(ControlCapability::PendingAuthorization);
        }
    }

    updateVolume(initialSettings.volume);
    updateMute(initialSettings.bMuted);
    updatePeakSample(0.0f);
    refreshState();

    m_listenerQueue = dispatch_queue_create("com.vmx.macos.session", DISPATCH_QUEUE_SERIAL);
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
        catch (...)
        {
        }
    });

    const AudioObjectPropertyAddress stateAddresses[] = {
        { kAudioProcessPropertyIsRunningOutput, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain },
        { kAudioProcessPropertyIsRunning,       kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain },
    };

    for (const auto &address : stateAddresses)
    {
        if (AudioObjectHasProperty(m_processObjectId, &address))
        {
            if (AudioObjectAddPropertyListenerBlock(m_processObjectId, &address, m_listenerQueue, m_propertyListenerBlock) == noErr)
            {
                m_registeredListeners.push_back(address);
            }
        }
    }
}

MacOSAudioSession::~MacOSAudioSession()
{
    m_bDestroyed.store(true, std::memory_order_release);

    for (const auto &address : m_registeredListeners)
    {
        (void)AudioObjectRemovePropertyListenerBlock(m_processObjectId, &address, m_listenerQueue, m_propertyListenerBlock);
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

    m_processTap.reset();
}

void
MacOSAudioSession::changeVolume(float volume)
{
    const float clamped = std::clamp(volume, 0.0f, 1.0f);
    if (m_stateCache)
    {
        m_stateCache->updateVolume(m_pid, m_bundleId, clamped);
    }
    if (m_processTap)
    {
        m_processTap->setVolume(clamped);
        if (m_processTap->isAuthorized())
        {
            updateControlCapability(ControlCapability::Full);
        }
    }
    updateVolume(clamped);
}

void
MacOSAudioSession::changeMute(bool bMuted)
{
    if (m_stateCache)
    {
        m_stateCache->updateMute(m_pid, m_bundleId, bMuted);
    }
    if (m_processTap)
    {
        m_processTap->setMute(bMuted);
        if (m_processTap->isAuthorized())
        {
            updateControlCapability(ControlCapability::Full);
        }
    }
    updateMute(bMuted);
}

float
MacOSAudioSession::peakSample()
{
    const float peak = m_processTap ? m_processTap->consumePeak() : 0.0f;
    if (m_processTap && m_processTap->isAuthorized())
    {
        updateControlCapability(ControlCapability::Full);
    }
    updatePeakSample(peak);
    return peak;
}

void
MacOSAudioSession::refreshState()
{
    LOCK_GUARD(m_mutex);
    if (auto isRunningOut = getPropertyData<UInt32>(m_processObjectId, kAudioProcessPropertyIsRunningOutput, kAudioObjectPropertyScopeGlobal))
    {
        updateState(*isRunningOut != 0 ? State::Active : State::Inactive);
        return;
    }
    if (auto isRunning = getPropertyData<UInt32>(m_processObjectId, kAudioProcessPropertyIsRunning, kAudioObjectPropertyScopeGlobal))
    {
        updateState(*isRunning != 0 ? State::Active : State::Inactive);
        return;
    }
    updateState(State::Unknown);
}

void
MacOSAudioSession::onPropertyChanged(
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
            case kAudioProcessPropertyIsRunningOutput:
            case kAudioProcessPropertyIsRunning:
                refreshState();
                break;
            default:
                break;
        }
    }
}

/* ==== MacOSAudioDevice Class ============================================= */
MacOSAudioDevice::MacOSAudioDevice(
    AudioDeviceID deviceId,
    bool bDefaultDevice,
    std::shared_ptr<MacOSSessionStateCache> sessionStateCache
)
  : m_deviceId(deviceId),
    m_outputChannelCount(getOutputChannelCount(deviceId)),
    m_sessionStateCache(std::move(sessionStateCache))
{
    if (auto uid = getStringProperty(m_deviceId, kAudioDevicePropertyDeviceUID, kAudioObjectPropertyScopeGlobal))
    {
        m_uid = *uid;
    }
    else
    {
        m_uid = std::to_string(m_deviceId);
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
        catch (...)
        {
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
        (void)AudioObjectRemovePropertyListenerBlock(m_deviceId, &address, m_listenerQueue, m_propertyListenerBlock);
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
    if (!AudioObjectHasProperty(m_deviceId, &address))
    {
        return;
    }

    if (AudioObjectAddPropertyListenerBlock(m_deviceId, &address, m_listenerQueue, m_propertyListenerBlock) == noErr)
    {
        m_registeredListeners.push_back(address);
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
            std::make_shared<MacOSAudioSession>(procId, m_deviceId, m_uid, m_sessionStateCache)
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
MacOSAudioDevice::peakSample()
{
    std::vector<std::shared_ptr<MacOSAudioSession>> sessionsSnapshot;
    {
        LOCK_GUARD(m_mutex);
        sessionsSnapshot.reserve(m_sessions.size());
        for (const auto &entry : m_sessions)
        {
            sessionsSnapshot.push_back(entry.second);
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

    const float devicePeak = m_cachedMuted.load(std::memory_order_relaxed)
        ? 0.0f
        : std::clamp(maxSessionPeak * m_cachedVolume.load(std::memory_order_relaxed), 0.0f, 1.0f);
    updatePeakSample(devicePeak);
}

float
MacOSAudioDevice::readVolume() const
{
    if (auto vol = getPropertyData<Float32>(m_deviceId, kAudioHardwareServiceDeviceProperty_VirtualMainVolume, kAudioObjectPropertyScopeOutput))
    {
        return std::clamp(static_cast<float>(*vol), 0.0f, 1.0f);
    }

    if (auto vol = getPropertyData<Float32>(m_deviceId, kAudioDevicePropertyVolumeScalar, kAudioObjectPropertyScopeOutput))
    {
        return std::clamp(static_cast<float>(*vol), 0.0f, 1.0f);
    }

    // Fall back to per-channel volume average across all output channels if no main volume control exists
    float sum = 0.0f;
    UInt32 count = 0;
    for (AudioObjectPropertyElement ch = 1; ch <= m_outputChannelCount; ++ch)
    {
        if (auto vol = getPropertyData<Float32>(m_deviceId, kAudioDevicePropertyVolumeScalar, kAudioObjectPropertyScopeOutput, ch))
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
    if (auto muted = getPropertyData<UInt32>(m_deviceId, kAudioDevicePropertyMute, kAudioObjectPropertyScopeOutput))
    {
        return *muted != 0;
    }

    bool anyPresent = false;
    bool allMuted = true;
    for (AudioObjectPropertyElement ch = 1; ch <= m_outputChannelCount; ++ch)
    {
        if (auto muted = getPropertyData<UInt32>(m_deviceId, kAudioDevicePropertyMute, kAudioObjectPropertyScopeOutput, ch))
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
    if (auto alive = getPropertyData<UInt32>(m_deviceId, kAudioDevicePropertyDeviceIsAlive, kAudioObjectPropertyScopeGlobal))
    {
        if (*alive == 0)
        {
            return State::NotPresent;
        }
    }

    if (auto connected = getPropertyData<UInt32>(m_deviceId, kAudioDevicePropertyJackIsConnected, kAudioObjectPropertyScopeOutput))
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
    if (auto name = getStringProperty(m_deviceId, kAudioObjectPropertyName, kAudioObjectPropertyScopeGlobal))
    {
        updateName(*name);
    }
    else
    {
        updateName(m_uid);
    }
}

void
MacOSAudioDevice::refreshIconPath()
{
    LOCK_GUARD(m_mutex);
    if (auto iconPath = getUrlPathProperty(m_deviceId, kAudioDevicePropertyIcon, kAudioObjectPropertyScopeGlobal))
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

void
MacOSAudioDevice::changeVolume(float volume)
{
    LOCK_GUARD(m_mutex);
    const Float32 clamped = static_cast<Float32>(std::clamp(volume, 0.0f, 1.0f));

    if (isPropertySettable(m_deviceId, kAudioHardwareServiceDeviceProperty_VirtualMainVolume, kAudioObjectPropertyScopeOutput))
    {
        (void)setPropertyData(m_deviceId, kAudioHardwareServiceDeviceProperty_VirtualMainVolume, kAudioObjectPropertyScopeOutput, clamped);
    }
    else if (isPropertySettable(m_deviceId, kAudioDevicePropertyVolumeScalar, kAudioObjectPropertyScopeOutput))
    {
        (void)setPropertyData(m_deviceId, kAudioDevicePropertyVolumeScalar, kAudioObjectPropertyScopeOutput, clamped);
    }
    else
    {
        for (AudioObjectPropertyElement ch = 1; ch <= m_outputChannelCount; ++ch)
        {
            if (isPropertySettable(m_deviceId, kAudioDevicePropertyVolumeScalar, kAudioObjectPropertyScopeOutput, ch))
            {
                (void)setPropertyData(m_deviceId, kAudioDevicePropertyVolumeScalar, kAudioObjectPropertyScopeOutput, clamped, ch);
            }
        }
    }

    const float actualVolume = readVolume();
    m_cachedVolume.store(actualVolume, std::memory_order_relaxed);
    updateVolume(actualVolume);
}

void
MacOSAudioDevice::changeMute(bool bMuted)
{
    LOCK_GUARD(m_mutex);
    const UInt32 muteVal = bMuted ? 1u : 0u;

    if (isPropertySettable(m_deviceId, kAudioDevicePropertyMute, kAudioObjectPropertyScopeOutput))
    {
        (void)setPropertyData(m_deviceId, kAudioDevicePropertyMute, kAudioObjectPropertyScopeOutput, muteVal);
    }
    else
    {
        for (AudioObjectPropertyElement ch = 1; ch <= m_outputChannelCount; ++ch)
        {
            if (isPropertySettable(m_deviceId, kAudioDevicePropertyMute, kAudioObjectPropertyScopeOutput, ch))
            {
                (void)setPropertyData(m_deviceId, kAudioDevicePropertyMute, kAudioObjectPropertyScopeOutput, muteVal, ch);
            }
        }
    }

    const bool actualMuted = readMute();
    m_cachedMuted.store(actualMuted, std::memory_order_relaxed);
    updateMute(actualMuted);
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
    const auto allDeviceIds = getPropertyArray<AudioDeviceID>(
        kAudioObjectSystemObject,
        kAudioHardwarePropertyDevices,
        kAudioObjectPropertyScopeGlobal
    );

    const AudioDeviceID defaultDeviceId = getPropertyData<AudioDeviceID>(
        kAudioObjectSystemObject,
        kAudioHardwarePropertyDefaultOutputDevice,
        kAudioObjectPropertyScopeGlobal
    ).value_or(kAudioObjectUnknown);

    std::set<AudioDeviceID> currentOutputIds;
    for (AudioDeviceID deviceId : allDeviceIds)
    {
        // Skip our own private tap aggregate devices
        if (auto uid = getStringProperty(deviceId, kAudioDevicePropertyDeviceUID, kAudioObjectPropertyScopeGlobal))
        {
            if (uid->starts_with(MacOSProcessTap::kAggregateUidPrefix))
            {
                continue;
            }
        }

        if (getOutputChannelCount(deviceId) > 0)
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
    const AudioDeviceID defaultDeviceId = getPropertyData<AudioDeviceID>(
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
    if (!hasProperty(kAudioObjectSystemObject, kAudioHardwarePropertyProcessObjectList, kAudioObjectPropertyScopeGlobal))
    {
        return;
    }

    const auto processObjectIds = getPropertyArray<AudioObjectID>(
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
        if (auto pid = getPropertyData<pid_t>(procId, kAudioProcessPropertyPID, kAudioObjectPropertyScopeGlobal))
        {
            if (*pid == selfPid)
            {
                continue;
            }
        }

        currentProcessSet.insert(procId);

        const auto outputDevices = getPropertyArray<AudioDeviceID>(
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
