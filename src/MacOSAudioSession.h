/**
 * @file MacOSAudioSession.h
 * @brief macOS CoreAudio process-object and process-tap implementation of AudioSession.
 * @ingroup internal_macos
 */

#pragma once

/* ==== Application Includes =============================================== */
#include "MacOSCoreAudioUtils.h"
#include "MacOSProcessTap.h"
#include "VolumeMemory.h"
#include <vmx/AudioSession.h>

/* ==== Standard Library Includes ========================================== */
#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

/* ==== Operating System Includes ========================================== */
#include <CoreAudio/CoreAudio.h>
#include <dispatch/dispatch.h>

namespace vmx
{

/**
 * @brief CoreAudio per-process audio session backed by `MacOSProcessTap` on macOS 14.2+.
 * @ingroup internal_macos
 *
 * Key architectural adaptations:
 * - **Process metadata & host attribution**: Uses `resolveMacOSProcessIdentity()` to attribute
 *   WebKit XPC helpers (`com.apple.WebKit.*`) to their owning host `.app` (name, icon, host PID,
 *   and cache key) via `getResponsibleProcess()`, and extracts `.app` bundle display names/icons
 *   via `proc_pidpath()`, falling back to executable basename, `BundleID` suffix, or `"PID <n>"`.
 *   `systemsoundserverd` is recognized via `isMacOSSystemSoundsProcess()` as `"System Sounds"`.
 * - **Zero-leak persistence**: Queries `SessionStateCache` (PID -> `m_cacheKey` fallback) and
 *   optional `VolumeMemory` before constructing `MacOSProcessTap` so authorized taps start
 *   directly at the cached or remembered volume/mute.
 * - **Live TCC capability reporting**: Maps tap availability and authorization into
 *   `AudioSession::ControlCapability` (`PendingAuthorization`, `Full`, or `Unsupported`) and
 *   emits a one-shot diagnostic hint after 8 consecutive active-but-silent peak polls.
 *
 * @see @ref macos_architecture
 */
class MacOSAudioSession : public AudioSession
{
public: /* Methods */
    /**
     * @brief Creates a session bound to @p processObjectId on @p targetDeviceId.
     *
     * @param processObjectId CoreAudio process `AudioObjectID`.
     * @param targetDeviceId  CoreAudio `AudioDeviceID` of the output endpoint.
     * @param targetDeviceUid Persistent UID of the output endpoint (for aggregate tap routing).
     * @param stateCache      Shared cache for restoring/persisting volume and mute settings.
     * @param volumeMemory    The app volumes kept across runs, or null when volume memory is off.
     * @param api             CoreAudio functions to call; must outlive this object.
     */
    MacOSAudioSession(
        AudioObjectID processObjectId,
        AudioDeviceID targetDeviceId,
        const std::string &targetDeviceUid,
        std::shared_ptr<MacOSSessionStateCache> stateCache,
        std::shared_ptr<VolumeMemory> volumeMemory = nullptr,
        const MacOSCoreAudioApi &api = MacOSCoreAudioApi::system()
    );

    /** @brief Returns the string session identifier (stringified `AudioObjectID`). */
    std::string getId() const { return m_id; }

    /** @brief Returns the CoreAudio process `AudioObjectID`. */
    AudioObjectID getObjectId() const { return m_processObjectId; }

    /** @brief Consumes the latest peak sample from the process tap and updates session peak state. */
    float peakSample();

    /** @brief Queries CoreAudio `kAudioProcessPropertyIsRunningOutput` and updates `AudioSession::State`. */
    void refreshState();

public: /* Virtual Methods */
    /** @brief Unregisters process listeners, drains the GCD queue, and tears down the process tap. */
    virtual ~MacOSAudioSession();

    /** @brief Updates the tap's target gain and persists it in `MacOSSessionStateCache` and optional `VolumeMemory`. */
    virtual bool changeVolume(float volume) override;

    /** @brief Updates the tap's mute state and persists it in `MacOSSessionStateCache`. */
    virtual bool changeMute(bool bMuted) override;

private: /* Methods */
    void markAuthorized();
    void handleAuthorizationState();
    void onTapAuthorized();
    void onPropertyChanged(UInt32 numberAddresses, const AudioObjectPropertyAddress *addresses);

private: /* Members */
    const MacOSCoreAudioApi &m_api;
    std::recursive_mutex m_mutex;
    std::atomic<bool> m_bDestroyed{false};
    std::atomic<bool> m_bLoggedAuthorized{false};
    std::atomic<bool> m_bLoggedPendingAuthControl{false};
    std::atomic<bool> m_bLoggedSilentActiveHint{false};
    std::atomic<bool> m_bLoggedUnknownState{false};
    std::atomic<uint32_t> m_silentActivePolls{0};
    AudioObjectID m_processObjectId = kAudioObjectUnknown;
    std::string m_id;
    pid_t m_pid = 0;
    std::string m_bundleId;
    std::string m_cacheKey; ///< Fallback key in m_stateCache (host app path for WebKit helpers, else m_bundleId).
    dispatch_queue_t m_listenerQueue = nullptr;
    AudioObjectPropertyListenerBlock m_propertyListenerBlock = nullptr;
    std::vector<AudioObjectPropertyAddress> m_registeredListeners;
    std::shared_ptr<MacOSSessionStateCache> m_stateCache;
    std::shared_ptr<VolumeMemory> m_volumeMemory;
    std::string m_volumeKey; ///< This app's key in m_volumeMemory; see appVolumeKey().
    std::unique_ptr<MacOSProcessTap> m_processTap;
};

} // namespace vmx
