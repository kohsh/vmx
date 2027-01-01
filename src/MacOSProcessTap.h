/**
 * @file MacOSProcessTap.h
 * @brief macOS 14.2+ CoreAudio process tap and real-time DSP interception engine.
 * @ingroup internal_macos
 */

#pragma once

/* ==== Application Includes =============================================== */
#include "MacOSCoreAudioApi.h"

/* ==== Standard Library Includes ========================================== */
#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <string>

/* ==== Operating System Includes ========================================== */
#include <CoreAudio/CoreAudio.h>

namespace vmx
{

/**
 * @brief Intercepts, attenuates, and meters a single application's audio via CoreAudio process taps.
 * @ingroup internal_macos
 *
 * Uses macOS 14.2+ `AudioHardwareCreateProcessTap` combined with a private CoreAudio aggregate
 * device (`com.vmx.tap-aggregate.*`) and a lock-free, allocation-free, `noexcept` real-time
 * `AudioDeviceIOProc` backed by `vmx::dsp::applyRampedGain()`.
 *
 * Key architectural details:
 * - **Safe TCC passive-to-active promotion & monitor-only mode**: Control taps start in passive
 *   `CATapUnmuted` mode until non-zero audio is observed by any tap in the host process
 *   (`isProcessAuthorized()`), then wake the recovery GCD queue via a lock-free
 *   `DISPATCH_SOURCE_TYPE_DATA_OR` (`__unsafe_unretained` under ARC) and promote in-place via
 *   `kAudioTapPropertyDescription` (falling back to tap restart) to `CATapMutedWhenTapped`.
 *   Once authorized, control taps remain in `CATapMutedWhenTapped` even at 100% volume to avoid
 *   audio-path handoff clicks. Taps created with `bMonitorOnly = true` (used for hidden transient
 *   system processes) remain permanently in passive `CATapUnmuted` mode for peak metering only.
 * - **Combo interface buffer alignment**: Computes `m_tapInputBufferOffset` from the target
 *   device's hardware input buffer count so hardware inputs are skipped before reading tap PCM.
 * - **Automatic configuration recovery & two-stage teardown drain**: Listeners on target and
 *   aggregate devices rebuild the aggregate pipeline on sample-rate/stream changes; the
 *   destructor drains `m_recovery->queue` both before and after `stopLocked()`.
 *
 * @see @ref macos_architecture
 */
class MacOSProcessTap
{
public: /* Factory */
    /**
     * @brief Creates and starts a process tap targeting @p processObjectId on @p targetDeviceId.
     *
     * @param processObjectId CoreAudio process object to tap.
     * @param targetDeviceId  Destination output device ID.
     * @param targetDeviceUid Destination output device UID for aggregate sub-device wiring.
     * @param initialVolume   Initial normalized gain in [0.0, 1.0].
     * @param bInitialMuted   Initial mute flag.
     * @param onAuthorized    Optional callback invoked once TCC authorization is observed.
     * @param bMonitorOnly    When true, stays permanently in passive `CATapUnmuted` peak-metering
     *                        mode and never intercepts, mutes, or re-routes the process's audio.
     * @param api              CoreAudio functions to call; must outlive the tap.
     * @return Running tap instance, or `nullptr` if process taps are unavailable or creation fails.
     */
    static std::unique_ptr<MacOSProcessTap> create(
        AudioObjectID processObjectId,
        AudioDeviceID targetDeviceId,
        const std::string &targetDeviceUid,
        float initialVolume = 1.0f,
        bool bInitialMuted = false,
        std::function<void()> onAuthorized = nullptr,
        bool bMonitorOnly = false,
        const MacOSCoreAudioApi &api = MacOSCoreAudioApi::system()
    );

public: /* Methods */
    /** @brief Stops the IOProc, destroys the private aggregate device, and releases the process tap. */
    ~MacOSProcessTap();
    MacOSProcessTap(const MacOSProcessTap&) = delete;
    MacOSProcessTap& operator=(const MacOSProcessTap&) = delete;

    /** @brief Sets the target normalized volume in [0.0, 1.0] (ramped smoothly on the IO thread). */
    void setVolume(float volume);

    /** @brief Sets the mute flag (ramped smoothly to/from `0.0f` on the IO thread). */
    void setMute(bool bMuted);

    /** @brief Atomically reads and resets the maximum peak observed since the last call (post-gain when active, raw input in passive/monitor-only mode). */
    float consumePeak();

    /** @brief Returns true if the CoreAudio aggregate IOProc is currently running. */
    bool isActive() const { return m_bStarted; }

    /** @brief Returns true if TCC audio capture authorization has been observed for this tap or process. */
    bool isAuthorized() const;

    /** @brief Returns true if any `MacOSProcessTap` in the current process has observed authorized audio. */
    static bool isProcessAuthorized();

    /** @brief UID prefix applied to private aggregate devices so `MacOSVolumeMixer` filters them out. */
    static constexpr const char* kAggregateUidPrefix = "com.vmx.tap-aggregate.";

private: /* Methods */
    struct RecoveryState;

    MacOSProcessTap(
        AudioObjectID processObjectId,
        AudioDeviceID targetDeviceId,
        std::string targetDeviceUid,
        float initialVolume,
        bool bInitialMuted,
        std::function<void()> onAuthorized,
        bool bMonitorOnly,
        const MacOSCoreAudioApi &api
    );
    bool startLocked(bool bMuteWhenTapped);
    void stopLocked();
    bool setTapMuteBehaviorLocked(bool bMuteWhenTapped);
    void registerTargetListeners();
    void unregisterTargetListeners();
    void registerAggregateListenersLocked();
    void unregisterAggregateListenersLocked();
    void handleDeviceConfigurationChange();
    void handleAuthorizationObserved();
    void markAudioObserved() noexcept;
    void updateInterceptionMode();

    OSStatus processAudio(
        const AudioBufferList *inInputData,
        AudioBufferList *outOutputData
    ) noexcept;

    static OSStatus ioProc(
        AudioDeviceID inDevice,
        const AudioTimeStamp *inNow,
        const AudioBufferList *inInputData,
        const AudioTimeStamp *inInputTime,
        AudioBufferList *outOutputData,
        const AudioTimeStamp *inOutputTime,
        void *inClientData
    ) noexcept;

private: /* Members */
    const MacOSCoreAudioApi &m_api;
    std::mutex m_lifecycleMutex;
    AudioObjectID m_processObjectId = kAudioObjectUnknown;
    AudioDeviceID m_targetDeviceId = kAudioObjectUnknown;
    std::string m_targetDeviceUid;

    AudioObjectID m_tapId = kAudioObjectUnknown;
    AudioDeviceID m_aggregateDeviceId = kAudioObjectUnknown;
    AudioDeviceIOProcID m_ioProcId = nullptr;
    bool m_bStarted = false;
    bool m_bInterceptionEnabled = false;
    bool m_bMonitorOnly = false;
    UInt32 m_tapInputBufferOffset = 0;

    std::atomic<bool> m_bDestroyed{false};
    std::atomic<bool> m_bAudioObserved{false};
    std::atomic<bool> m_bPassthroughActive{false};
    std::atomic<float> m_targetVolume{1.0f};
    std::atomic<bool> m_bMuted{false};
    std::atomic<float> m_peakAccumulator{0.0f};
    std::function<void()> m_onAuthorized;
    std::unique_ptr<RecoveryState> m_recovery;

    // Accessed exclusively on CoreAudio's real-time IO thread (or while stopped)
    float m_currentGain = 1.0f;
    bool m_bWasPassthroughActive = false;
};

} // namespace vmx
