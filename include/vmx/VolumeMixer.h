#pragma once

/* ==== VMX Includes ======================================================= */
#include <vmx/AudioDevice.h>
#include <vmx/AudioSession.h>
#include <vmx/Log.h>

/* ==== Standard Library Includes ========================================== */
#include <chrono>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace vmx
{

class NotificationDispatcher;

/* ==== Classes ============================================================ */

/**
 * @brief Top-level entry point for discovering and monitoring OS audio output devices.
 *
 * Obtain a platform-appropriate instance via vmx::createVolumeMixer().
 * All public methods are thread-safe; observer callbacks run asynchronously in FIFO
 * order on a shared internal NotificationDispatcher thread.
 */
class VolumeMixer
{
public: /* Classes */
    /**
     * @brief Listener interface for AudioDevice arrival and removal events.
     *
     * Observers are held via std::weak_ptr.
     */
    class Observer
    {
    public: /* Virtual Methods */
        virtual ~Observer() = default;
        virtual void onAudioDeviceAdded(const std::string &audioDeviceId, std::weak_ptr<AudioDevice> pAudioDevice) = 0;
        virtual void onAudioDeviceRemoved(const std::string &audioDeviceId) = 0;
    };

public: /* Methods */
    VolumeMixer();

    /**
     * @brief Registers an observer to receive device discovery and removal notifications.
     *
     * Duplicate registrations of the same observer instance are ignored.
     *
     * @param pObserver  Shared pointer to the observer (stored internally as std::weak_ptr).
     * @param bNotifyNow When true, enqueues onAudioDeviceAdded() for all currently known
     *                   devices onto the NotificationDispatcher before subsequent updates.
     */
    void addObserver(std::shared_ptr<Observer> pObserver, bool bNotifyNow);

    /**
     * @brief Unregisters a previously added observer.
     * @param pObserver Observer instance to remove.
     */
    void removeObserver(std::shared_ptr<Observer> pObserver);

    /**
     * @brief Returns a snapshot map of currently known audio output devices keyed by device ID.
     *
     * Devices are returned as std::weak_ptr; lock before use and handle expiration gracefully.
     */
    std::map<std::string, std::weak_ptr<AudioDevice>> getDevices() const;

public: /* Virtual Methods */
    virtual ~VolumeMixer();

    /**
     * @brief Configures the polling interval for device and session peak metering.
     *
     * Pass std::chrono::milliseconds(0) to pause peak sampling (the default on construction).
     *
     * @param period Interval between peak meter samples, or 0ms to disable sampling.
     */
    virtual void setPeakSamplingPeriod(std::chrono::milliseconds period) = 0;

protected: /* Methods */
    void addDevice(const std::string &audioDeviceId, std::shared_ptr<AudioDevice> pAudioDevice);
    void removeDevice(const std::string &audioDeviceId);

private: /* Members */
    std::shared_ptr<NotificationDispatcher> m_dispatcher;
    mutable std::mutex m_mutex;
    std::vector<std::weak_ptr<Observer>> m_observers;
    std::map<std::string /*audioDeviceId*/, std::shared_ptr<AudioDevice>> m_audioDevices;
};

/* ==== Factory Functions ================================================== */

/**
 * @brief Creates a VolumeMixer implementation for the current operating system.
 *
 * Supported platforms: Windows (WASAPI) and macOS (CoreAudio).
 *
 * @throws std::runtime_error On unsupported platforms or unrecoverable OS initialization errors.
 * @return Owning pointer to the platform VolumeMixer instance.
 */
std::unique_ptr<VolumeMixer> createVolumeMixer();

} // namespace vmx
