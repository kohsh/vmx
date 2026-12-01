/* ==== Application Includes =============================================== */
#include "MacOSAudioSession.h"
#include <vmx/Log.h>

/* ==== Standard Library Includes ========================================== */
#include <algorithm>
#include <string>

/* ==== Operating System Includes ========================================== */
#include <Block.h>
#include <libproc.h>

/* ==== Macros ============================================================= */
#define LOCK_GUARD(mutex_var) const std::lock_guard<decltype(mutex_var)> lock(mutex_var)

namespace vmx
{

namespace
{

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
    if (auto pid = macos::getPropertyData<pid_t>(m_processObjectId, kAudioProcessPropertyPID, kAudioObjectPropertyScopeGlobal))
    {
        m_pid = *pid;
        if (m_pid > 0)
        {
            updateProcessId(static_cast<uint32_t>(m_pid));
        }
    }

    if (auto bundleId = macos::getStringProperty(m_processObjectId, kAudioProcessPropertyBundleID, kAudioObjectPropertyScopeGlobal))
    {
        m_bundleId = *bundleId;
    }

    std::string appPath;
    const std::string name = resolveProcessName(m_pid, m_bundleId, appPath);
    updateName(name.empty() ? m_id : name);
    updateIconPath(appPath);

    const uint32_t cachePid = m_pid > 0 ? static_cast<uint32_t>(m_pid) : 0u;
    const MacOSSessionSettings initialSettings = m_stateCache
        ? m_stateCache->lookup(cachePid, m_bundleId)
        : MacOSSessionSettings{};

    // Create a TCC-gated CoreAudio process tap for per-session volume, mute,
    // and peak metering. Degrades gracefully if TCC permission is denied or
    // the OS does not support process tapping.
    m_processTap = MacOSProcessTap::create(m_processObjectId, targetDeviceId, targetDeviceUid);
    if (!m_processTap || !m_processTap->isActive())
    {
        logMessage(LogLevel::Warning, "MacOSAudioSession", "Process tap unavailable for session " + m_id + "; session controls will be read-only");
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

bool
MacOSAudioSession::changeVolume(float volume)
{
    if (!m_processTap || !m_processTap->isActive())
    {
        logMessage(LogLevel::Warning, "MacOSAudioSession", "Cannot change volume for session " + m_id + ": process tap is inactive");
        return false;
    }

    const float clamped = std::clamp(volume, 0.0f, 1.0f);
    if (m_stateCache)
    {
        m_stateCache->updateVolume(m_pid > 0 ? static_cast<uint32_t>(m_pid) : 0u, m_bundleId, clamped);
    }
    m_processTap->setVolume(clamped);
    if (m_processTap->isAuthorized())
    {
        updateControlCapability(ControlCapability::Full);
    }
    updateVolume(clamped);
    return true;
}

bool
MacOSAudioSession::changeMute(bool bMuted)
{
    if (!m_processTap || !m_processTap->isActive())
    {
        logMessage(LogLevel::Warning, "MacOSAudioSession", "Cannot change mute for session " + m_id + ": process tap is inactive");
        return false;
    }

    if (m_stateCache)
    {
        m_stateCache->updateMute(m_pid > 0 ? static_cast<uint32_t>(m_pid) : 0u, m_bundleId, bMuted);
    }
    m_processTap->setMute(bMuted);
    if (m_processTap->isAuthorized())
    {
        updateControlCapability(ControlCapability::Full);
    }
    updateMute(bMuted);
    return true;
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
    if (auto isRunningOut = macos::getPropertyData<UInt32>(m_processObjectId, kAudioProcessPropertyIsRunningOutput, kAudioObjectPropertyScopeGlobal))
    {
        updateState(*isRunningOut != 0 ? State::Active : State::Inactive);
        return;
    }
    if (auto isRunning = macos::getPropertyData<UInt32>(m_processObjectId, kAudioProcessPropertyIsRunning, kAudioObjectPropertyScopeGlobal))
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

} // namespace vmx
