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
 * Subscribes to CoreAudio device property notifications (name, icon, alive/jack state,
 * virtual main volume, and mute) on a serial GCD queue, reconciles attached per-process
 * `MacOSAudioSession` instances, and aggregates session peak samples into the device peak meter.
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
     */
    MacOSAudioDevice(
        AudioDeviceID deviceId,
        bool bDefaultDevice,
        std::shared_ptr<MacOSSessionStateCache> sessionStateCache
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

    /** @brief Samples peak levels across child sessions and updates the aggregate device peak. */
    void peakSample();

public: /* Virtual Methods */
    /** @brief Unregisters CoreAudio listeners, drains the GCD queue, and destroys child sessions. */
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
    std::map<AudioObjectID, std::shared_ptr<MacOSAudioSession>> m_sessions;
};

} // namespace vmx
