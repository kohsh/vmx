/**
 * @file MacOSAudioDevice.h
 * @brief macOS CoreAudio implementation of AudioDevice.
 * @ingroup internal_macos
 */

#pragma once

/* ==== Application Includes =============================================== */
#include "MacOSAudioSession.h"
#include "MacOSCoreAudioUtils.h"
#include <vmx/AudioDevice.h>

/* ==== Standard Library Includes ========================================== */
#include <atomic>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <vector>

/* ==== Operating System Includes ========================================== */
#include <AudioToolbox/AudioHardwareService.h>
#include <CoreAudio/CoreAudio.h>
#include <dispatch/dispatch.h>

namespace vmx
{

/**
 * @brief CoreAudio output endpoint wrapper implementing `AudioDevice` on macOS.
 * @ingroup internal_macos
 *
 * Key architectural adaptations over CoreAudio device properties:
 * - **3-tier volume & mute fallbacks**: Resolves master volume via `VirtualMainVolume` ->
 *   main-element `VolumeScalar` -> per-channel (`1..N`) average/writes, and master mute via
 *   main `Mute` -> per-channel all-muted fallback, with post-write read-back verification.
 * - **Synthesized device peak meter**: CoreAudio output devices lack a native post-mix peak
 *   meter, so `peakSample()` aggregates `max(session->peakSample(), peakOnlyTap->consumePeak()) *
 *   m_cachedVolume` (or `0.0f` when `m_cachedMuted` is set).
 * - **Out-of-lock session reconciliation**: `syncSessions()` constructs and tears down
 *   `MacOSAudioSession` instances (and their `MacOSProcessTap` pipelines) outside `m_mutex`
 *   to avoid lock inversions with CoreAudio HAL and GCD teardown barriers.
 *
 * @see @ref macos_architecture
 */
class MacOSAudioDevice : public AudioDevice
{
public: /* Methods */
    /**
     * @brief Wraps a CoreAudio output device and attaches property listeners.
     *
     * @param deviceId          CoreAudio `AudioDeviceID`.
     * @param bDefaultDevice    Whether this device is currently the system default output.
     * @param sessionStateCache Shared session volume/mute cache passed to child sessions.
     * @param volumeMemory      App volumes kept across runs, passed to child sessions (null when off).
     * @param api               CoreAudio functions to call; must outlive this object.
     */
    MacOSAudioDevice(
        AudioDeviceID deviceId,
        bool bDefaultDevice,
        std::shared_ptr<MacOSSessionStateCache> sessionStateCache,
        std::shared_ptr<VolumeMemory> volumeMemory = nullptr,
        const MacOSCoreAudioApi &api = MacOSCoreAudioApi::system()
    );

    /** @brief Returns the persistent CoreAudio device UID string (used as the public device ID). */
    std::string getUid() const { return m_uid; }

    /** @brief Returns the CoreAudio `AudioDeviceID` for this endpoint. */
    AudioDeviceID getDeviceId() const { return m_deviceId; }

    /** @brief Updates whether this device is the OS default output device. */
    void setDefaultDevice(bool bDefaultDevice);

    /**
     * @brief Reconciles active `MacOSAudioSession` objects against @p activeProcessObjectIds.
     *
     * Creates sessions for newly attached processes and tears down sessions for detached ones.
     */
    void syncSessions(const std::set<AudioObjectID> &activeProcessObjectIds);

    /**
     * @brief Reconciles hidden monitor-only taps for active transient system processes.
     *
     * Transient processes (e.g. PowerChime, NotificationCenter, Siri) are never exposed
     * as public sessions, but while actively outputting audio their peaks still contribute
     * to this device's synthesized peak meter.
     */
    void syncPeakOnlyTaps(const std::set<AudioObjectID> &activeTransientProcessObjectIds);

    /** @brief Samples peak levels across child sessions and hidden peak-only taps and updates the aggregate device peak. */
    void peakSample();

public: /* Virtual Methods */
    /** @brief Unregisters CoreAudio listeners, drains the GCD queue, and destroys child sessions and peak-only taps. */
    virtual ~MacOSAudioDevice();

    /** @brief Applies a clamped master output volume via CoreAudio HAL. */
    virtual bool changeVolume(float volume) override;

    /** @brief Applies master output mute via CoreAudio HAL. */
    virtual bool changeMute(bool bMuted) override;

private: /* Methods */
    float readVolume() const;
    bool readMute() const;
    State readState() const;
    void refreshName();
    void refreshIconPath();
    void refreshState();
    void refreshVolume();
    void refreshMute();
    void registerListenerIfPresent(const AudioObjectPropertyAddress &address);
    void onPropertyChanged(UInt32 numberAddresses, const AudioObjectPropertyAddress *addresses);

private: /* Members */
    const MacOSCoreAudioApi &m_api;
    std::recursive_mutex m_mutex;
    std::atomic<bool> m_bDestroyed{false};
    std::atomic<bool> m_bLoggedFallbackName{false};
    AudioDeviceID m_deviceId = kAudioObjectUnknown;
    UInt32 m_outputChannelCount = 0;
    std::string m_uid;
    std::atomic<float> m_cachedVolume{1.0f};
    std::atomic<bool> m_cachedMuted{false};
    dispatch_queue_t m_listenerQueue = nullptr;
    AudioObjectPropertyListenerBlock m_propertyListenerBlock = nullptr;
    std::vector<AudioObjectPropertyAddress> m_registeredListeners;
    std::shared_ptr<MacOSSessionStateCache> m_sessionStateCache;
    std::shared_ptr<VolumeMemory> m_volumeMemory;
    std::map<AudioObjectID, std::shared_ptr<MacOSAudioSession>> m_sessions;
    std::map<AudioObjectID, std::shared_ptr<MacOSProcessTap>> m_peakOnlyTaps;
};

} // namespace vmx
