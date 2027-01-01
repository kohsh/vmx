/* ==== Application Includes =============================================== */
#include "MacOSAudioSession.h"
#include "AppVolumeKey.h"
#include "MacOSProcessPolicy.h"
#include "SystemSounds.h"
#include <vmx/Log.h>

/* ==== Standard Library Includes ========================================== */
#include <algorithm>
#include <cmath>
#include <optional>
#include <exception>
#include <filesystem>
#include <system_error>
#include <string>

/* ==== Operating System Includes ========================================== */
#include <Block.h>

/* ==== Macros ============================================================= */
#define LOCK_GUARD(mutex_var) const std::lock_guard<decltype(mutex_var)> lock(mutex_var)

namespace vmx
{

/* ==== MacOSAudioSession Class ============================================ */
MacOSAudioSession::MacOSAudioSession(
    AudioObjectID processObjectId,
    AudioDeviceID targetDeviceId,
    const std::string &targetDeviceUid,
    std::shared_ptr<MacOSSessionStateCache> stateCache,
    std::shared_ptr<VolumeMemory> volumeMemory,
    const MacOSCoreAudioApi &api
)
  : m_api(api),
    m_processObjectId(processObjectId),
    m_id(std::to_string(processObjectId)),
    m_stateCache(std::move(stateCache)),
    m_volumeMemory(std::move(volumeMemory))
{
    if (auto pid = macos::getPropertyData<pid_t>(m_api, m_processObjectId, kAudioProcessPropertyPID, kAudioObjectPropertyScopeGlobal))
    {
        m_pid = *pid;
        if (m_pid > 0)
        {
            updateProcessId(static_cast<uint32_t>(m_pid));
        }
    }
    else
    {
        logMessage(LogLevel::Info, "MacOSAudioSession", "Could not resolve PID for audio process object " + m_id);
    }

    if (auto bundleId = macos::getStringProperty(m_api, m_processObjectId, kAudioProcessPropertyBundleID, kAudioObjectPropertyScopeGlobal))
    {
        m_bundleId = *bundleId;
    }

    const std::string executablePath = macos::getProcessExecutablePath(m_pid);
    pid_t responsiblePid = 0;
    std::string responsibleAppPath;
    if (isMacOSWebKitHelperProcess(executablePath, m_bundleId))
    {
        if (auto responsible = macos::getResponsibleProcess(m_pid))
        {
            responsiblePid = responsible->first;
            responsibleAppPath = std::move(responsible->second);
        }
    }

    std::string sessionName;
    m_cacheKey = m_bundleId;
    if (isMacOSSystemSoundsProcess(executablePath, m_bundleId))
    {
        // systemsoundserverd: alerts and UI sound effects. Name it as Windows does and give
        // it the Sound settings icon, since the daemon has no name or icon users recognize.
        updateSystemSounds(true);
        sessionName = std::string(kSystemSoundsName);
        updateName(sessionName);
        std::error_code ec;
        const bool bHasIcon = std::filesystem::exists(kMacOSSystemSoundsIconPath, ec);
        updateIconPath(bHasIcon ? std::string(kMacOSSystemSoundsIconPath) : std::string());
    }
    else
    {
        const uint32_t displayPid = m_pid > 0 ? static_cast<uint32_t>(m_pid) : 0u;
        const MacOSProcessIdentity identity = resolveMacOSProcessIdentity(
            executablePath, m_bundleId, displayPid, responsibleAppPath);
        sessionName = identity.name.empty() ? m_id : identity.name;
        updateName(sessionName);
        updateIconPath(identity.iconPath);
        if (identity.bResolvedFromResponsibleApp)
        {
            // Report the owning host app's PID (e.g. Safari rather than com.apple.WebKit.GPU)
            // so macOS UIs querying NSRunningApplication(processIdentifier:) get the host app's
            // icon instead of the generic XPC helper icon.
            if (responsiblePid > 0)
            {
                updateProcessId(static_cast<uint32_t>(responsiblePid));
            }
            // Distinguish separate WKWebView host apps (e.g. Safari vs Mail) that share
            // the same com.apple.WebKit.GPU bundle ID.
            m_cacheKey = !identity.iconPath.empty() ? identity.iconPath : sessionName;
        }
    }

    const uint32_t cachePid = m_pid > 0 ? static_cast<uint32_t>(m_pid) : 0u;
    const std::optional<MacOSSessionSettings> cachedSettings = m_stateCache
        ? m_stateCache->find(cachePid, m_cacheKey)
        : std::nullopt;
    MacOSSessionSettings initialSettings = cachedSettings.value_or(MacOSSessionSettings{});

    // Volume memory: an app seen in an earlier run starts at its last volume.
    // What this run already set (the cache) wins, so a session re-created on
    // another device keeps its mute too.
    m_volumeKey = appVolumeKey(isSystemSounds(), getIconPath(), sessionName);
    if (m_volumeMemory && !cachedSettings)
    {
        if (const auto remembered = m_volumeMemory->recall(m_volumeKey))
        {
            initialSettings.volume = *remembered;
        }
    }

    updateVolume(initialSettings.volume);
    updateMute(initialSettings.bMuted);
    updatePeakSample(0.0f);
    updateControlCapability(
        MacOSProcessTap::isProcessAuthorized()
            ? ControlCapability::Full
            : ControlCapability::PendingAuthorization
    );

    // Create a TCC-gated CoreAudio process tap for per-session volume, mute,
    // and peak metering. Pass cached volume/mute upfront so authorized taps
    // start directly in CATapMutedWhenTapped without leaking unattenuated audio.
    m_processTap = MacOSProcessTap::create(
        m_processObjectId,
        targetDeviceId,
        targetDeviceUid,
        initialSettings.volume,
        initialSettings.bMuted,
        [this]() { onTapAuthorized(); },
        /*bMonitorOnly=*/false,
        m_api
    );
    if (!m_processTap || !m_processTap->isActive())
    {
        logMessage(LogLevel::Info, "MacOSAudioSession",
            "Per-app process tap is unavailable for session '" + sessionName + "' (" + m_id +
            "); macOS audio capture permissions/capabilities may not be available and session controls will be read-only");
        updateControlCapability(ControlCapability::Unsupported);
    }
    else
    {
        if (m_processTap->isAuthorized())
        {
            markAuthorized();
        }
        else
        {
            logMessage(LogLevel::Info, "MacOSAudioSession",
                "Per-app process tap for session '" + sessionName + "' (" + m_id +
                ") is awaiting macOS System Audio Recording permission; volume, mute, and peak controls will activate once audio is observed");
        }
    }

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
        catch (const std::exception &e)
        {
            logMessage(LogLevel::Info, "MacOSAudioSession",
                "Unexpected exception in property listener for session '" + getName() + "' (" + m_id + "): " + e.what());
        }
        catch (...)
        {
            logMessage(LogLevel::Info, "MacOSAudioSession",
                "Unexpected unknown exception in property listener for session '" + getName() + "' (" + m_id + ")");
        }
    });

    const AudioObjectPropertyAddress stateAddresses[] = {
        { kAudioProcessPropertyIsRunningOutput, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain },
        { kAudioProcessPropertyIsRunning,       kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain },
    };

    for (const auto &address : stateAddresses)
    {
        if (m_api.AudioObjectHasProperty(m_processObjectId, &address))
        {
            const OSStatus status = m_api.AudioObjectAddPropertyListenerBlock(
                m_processObjectId, &address, m_listenerQueue, m_propertyListenerBlock);
            if (status == noErr)
            {
                m_registeredListeners.push_back(address);
            }
            else
            {
                logMessage(LogLevel::Info, "MacOSAudioSession",
                    "Failed to register property listener (selector " + std::to_string(address.mSelector) +
                    ") for session '" + sessionName + "' (" + m_id + "): OSStatus " + std::to_string(status));
            }
        }
    }
}

MacOSAudioSession::~MacOSAudioSession()
{
    m_bDestroyed.store(true, std::memory_order_release);

    for (const auto &address : m_registeredListeners)
    {
        (void)m_api.AudioObjectRemovePropertyListenerBlock(m_processObjectId, &address, m_listenerQueue, m_propertyListenerBlock);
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
MacOSAudioSession::markAuthorized()
{
    updateControlCapability(ControlCapability::Full);
    m_silentActivePolls.store(0, std::memory_order_relaxed);
    if (!m_bLoggedAuthorized.exchange(true, std::memory_order_relaxed))
    {
        logMessage(LogLevel::Info, "MacOSAudioSession",
            "Per-app process tap authorized for session '" + getName() + "' (" + m_id +
            "); volume, mute, and peak controls are now active");
    }
}

void
MacOSAudioSession::onTapAuthorized()
{
    if (m_bDestroyed.load(std::memory_order_acquire))
    {
        return;
    }
    markAuthorized();
}

void
MacOSAudioSession::handleAuthorizationState()
{
    if (m_processTap && m_processTap->isAuthorized())
    {
        markAuthorized();
    }
}

bool
MacOSAudioSession::changeVolume(float volume)
{
    if (!std::isfinite(volume))
    {
        return false;
    }

    if (!m_processTap || !m_processTap->isActive())
    {
        logMessage(LogLevel::Warning, "MacOSAudioSession",
            "Cannot change volume for session '" + getName() + "' (" + m_id + "): process tap is inactive");
        return false;
    }

    const float clamped = std::clamp(volume, 0.0f, 1.0f);
    if (m_stateCache)
    {
        m_stateCache->updateVolume(m_pid > 0 ? static_cast<uint32_t>(m_pid) : 0u, m_cacheKey, clamped);
    }
    if (m_volumeMemory)
    {
        m_volumeMemory->remember(m_volumeKey, clamped);
    }
    m_processTap->setVolume(clamped);
    handleAuthorizationState();
    if (!m_processTap->isAuthorized() &&
        !m_bLoggedPendingAuthControl.exchange(true, std::memory_order_relaxed))
    {
        logMessage(LogLevel::Info, "MacOSAudioSession",
            "Volume/mute control for session '" + getName() + "' (" + m_id +
            ") is pending macOS System Audio Recording permission; change will take effect once audio capture is authorized");
    }
    updateVolume(clamped);
    return true;
}

bool
MacOSAudioSession::changeMute(bool bMuted)
{
    if (!m_processTap || !m_processTap->isActive())
    {
        logMessage(LogLevel::Warning, "MacOSAudioSession",
            "Cannot change mute for session '" + getName() + "' (" + m_id + "): process tap is inactive");
        return false;
    }

    if (m_stateCache)
    {
        m_stateCache->updateMute(m_pid > 0 ? static_cast<uint32_t>(m_pid) : 0u, m_cacheKey, bMuted);
    }
    m_processTap->setMute(bMuted);
    handleAuthorizationState();
    if (!m_processTap->isAuthorized() &&
        !m_bLoggedPendingAuthControl.exchange(true, std::memory_order_relaxed))
    {
        logMessage(LogLevel::Info, "MacOSAudioSession",
            "Volume/mute control for session '" + getName() + "' (" + m_id +
            ") is pending macOS System Audio Recording permission; change will take effect once audio capture is authorized");
    }
    updateMute(bMuted);
    return true;
}

float
MacOSAudioSession::peakSample()
{
    static constexpr uint32_t kSilentActivePollThreshold = 8;

    const float peak = m_processTap ? m_processTap->consumePeak() : 0.0f;
    if (m_processTap)
    {
        if (m_processTap->isAuthorized())
        {
            handleAuthorizationState();
        }
        else if (m_processTap->isActive())
        {
            if (getState() == State::Active)
            {
                const uint32_t silentPolls = m_silentActivePolls.fetch_add(1, std::memory_order_relaxed) + 1;
                if (silentPolls >= kSilentActivePollThreshold &&
                    !m_bLoggedSilentActiveHint.exchange(true, std::memory_order_relaxed))
                {
                    logMessage(LogLevel::Info, "MacOSAudioSession",
                        "Session '" + getName() + "' (" + m_id +
                        ") is actively playing audio but its process tap is receiving only silence; "
                        "check macOS System Audio Recording permission in System Settings > Privacy & Security");
                }
            }
            else
            {
                m_silentActivePolls.store(0, std::memory_order_relaxed);
            }
        }
    }
    updatePeakSample(peak);
    return peak;
}

void
MacOSAudioSession::refreshState()
{
    LOCK_GUARD(m_mutex);
    if (auto isRunningOut = macos::getPropertyData<UInt32>(m_api, m_processObjectId, kAudioProcessPropertyIsRunningOutput, kAudioObjectPropertyScopeGlobal))
    {
        m_bLoggedUnknownState.store(false, std::memory_order_relaxed);
        updateState(*isRunningOut != 0 ? State::Active : State::Inactive);
        return;
    }
    if (auto isRunning = macos::getPropertyData<UInt32>(m_api, m_processObjectId, kAudioProcessPropertyIsRunning, kAudioObjectPropertyScopeGlobal))
    {
        m_bLoggedUnknownState.store(false, std::memory_order_relaxed);
        updateState(*isRunning != 0 ? State::Active : State::Inactive);
        return;
    }
    if (!m_bLoggedUnknownState.exchange(true, std::memory_order_relaxed))
    {
        logMessage(LogLevel::Info, "MacOSAudioSession",
            "Could not query playback state for session '" + getName() + "' (" + m_id + "); reporting State::Unknown");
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
