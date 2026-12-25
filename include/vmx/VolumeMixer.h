/**
 * @file VolumeMixer.h
 * @brief Top-level public VolumeMixer interface and platform factory function.
 * @ingroup public_api
 */

#pragma once

/* ==== VMX Includes ======================================================= */
#include <vmx/AudioDevice.h>
#include <vmx/AudioSession.h>
#include <vmx/Log.h>
#include <vmx/PeakRate.h>
#include <vmx/VolumeMixerOptions.h>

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

namespace detail
{
class PeakRouter;
} // namespace detail

/* ==== Classes ============================================================ */

/**
 * @brief Top-level entry point for discovering and monitoring OS audio output devices.
 * @ingroup public_api
 *
 * Obtain a platform-appropriate instance via vmx::createVolumeMixer().
 * All public methods are thread-safe; observer callbacks run asynchronously in FIFO
 * order on a shared internal NotificationDispatcher thread.
 */
class VolumeMixer
{
public: /* Classes */
    /**
     * @brief Listener interface for AudioDevice arrival and removal events, and for peak levels.
     *
     * Observers are held via std::weak_ptr. An observer that wants peaks says
     * how often when it registers (`addObserver(..., rate)`) or later
     * (`setPeakRate()`); its request lasts exactly as long as its
     * registration.
     */
    class Observer
    {
    public: /* Virtual Methods */
        virtual ~Observer() = default;

        /**
         * @brief Invoked when an audio output device is discovered or becomes available.
         * @param audioDeviceId Platform-assigned device identifier.
         * @param pAudioDevice  Weak pointer to the device; lock before use.
         */
        virtual void onAudioDeviceAdded(const std::string &audioDeviceId, std::weak_ptr<AudioDevice> pAudioDevice) = 0;

        /**
         * @brief Invoked when an audio output device is removed or becomes unavailable.
         * @param audioDeviceId Identifier of the removed device.
         */
        virtual void onAudioDeviceRemoved(const std::string &audioDeviceId) = 0;

        /**
         * @brief Invoked at this observer's own PeakRate with the loudest level of its period.
         *
         * Called once per period for each device and session whose level changed
         * since the last call. The default does nothing, for observers that want no
         * peaks.
         *
         * @param audioDeviceId  The device.
         * @param audioSessionId The session, or empty for the device's own level.
         * @param peak           The loudest sample of the period (non-negative; finite values above 1.0 are preserved).
         */
        virtual void onPeakSample(const std::string &audioDeviceId, const std::string &audioSessionId, float peak)
        {
            (void)audioDeviceId;
            (void)audioSessionId;
            (void)peak;
        }
    };

public: /* Methods */
    /** @brief Constructs a VolumeMixer and acquires the shared NotificationDispatcher. */
    VolumeMixer();

    /**
     * @brief Registers an observer to receive device discovery and removal notifications, and peaks.
     *
     * Duplicate registrations of the same observer instance are ignored, except
     * that @p peakRate replaces the one it had.
     *
     * The mixer samples peaks at the fastest rate any live observer wants and
     * stops sampling when none wants any. Each observer still receives peaks
     * at its own rate (see Observer::onPeakSample()).
     *
     * @param pObserver  Shared pointer to the observer (stored internally as std::weak_ptr).
     * @param bNotifyNow When true, enqueues onAudioDeviceAdded() for all currently known
     *                   devices onto the NotificationDispatcher before subsequent updates.
     * @param peakRate   How often the observer wants peaks; PeakRate::Off (the default) for none.
     */
    void addObserver(std::shared_ptr<Observer> pObserver, bool bNotifyNow, PeakRate peakRate = PeakRate::Off);

    /**
     * @brief Changes how often a registered observer wants peaks.
     *
     * Ignored for an observer that is not registered.
     *
     * @param pObserver The registered observer.
     * @param peakRate  Its new rate; PeakRate::Off for none.
     */
    void setPeakRate(const std::shared_ptr<Observer> &pObserver, PeakRate peakRate);

    /**
     * @brief Unregisters a previously added observer, withdrawing its peak rate.
     * @param pObserver Observer instance to remove.
     */
    void removeObserver(std::shared_ptr<Observer> pObserver);

    /** @brief The rate the mixer currently samples peaks at: the fastest any live observer wants. */
    PeakRate activePeakRate() const;

    /**
     * @brief Returns a snapshot map of currently known audio output devices keyed by device ID.
     *
     * Devices are returned as std::weak_ptr; lock before use and handle expiration gracefully.
     */
    std::map<std::string, std::weak_ptr<AudioDevice>> getDevices() const;

public: /* Virtual Methods */
    /**
     * @brief Virtual destructor.
     *
     * A backend must stop its peak sampling in its own destructor, before this one runs.
     */
    virtual ~VolumeMixer();

    /**
     * @brief The highest volume changeVolume() accepts on this platform, for devices and sessions.
     *
     * 1.0 (100 %) on Windows and macOS. Linux can amplify, and returns 1.5, the
     * limit its desktops use. A volume may be reported above even that, if another
     * program set it. The mixer never changes such a volume by itself, and whether
     * users may go past 100 % is the caller's decision.
     */
    virtual float maxVolume() const { return 1.0f; }

    /**
     * @brief The last problem reading or writing VolumeMixerOptions::volumeMemoryFile, or empty.
     *
     * Always empty where volume memory is off or the platform does not act on it.
     */
    virtual std::string volumeMemoryError() const { return {}; }

protected: /* Virtual Methods */
    /**
     * @brief Backend hook: sample device and session peaks every @p period.
     *
     * Called by the mixer whenever the fastest rate its observers want changes;
     * 0 ms stops sampling (the state on construction). Not for consumers: they
     * ask for a PeakRate through addObserver() or setPeakRate().
     *
     * @param period Interval between peak samples, or 0 ms to stop sampling.
     */
    virtual void setPeakSamplingPeriod(std::chrono::milliseconds period) = 0;

protected: /* Methods */
    /**
     * @name Protected Backend & Subclass Hooks
     * @brief Device-lifecycle helpers intended for platform backends and test doubles.
     * @{
     */
    /** @brief Registers @p pAudioDevice under @p audioDeviceId and notifies observers. */
    void addDevice(const std::string &audioDeviceId, std::shared_ptr<AudioDevice> pAudioDevice);
    /** @brief Removes the device keyed by @p audioDeviceId and notifies observers. */
    void removeDevice(const std::string &audioDeviceId);
    /** @} */

private: /* Members */
    std::shared_ptr<NotificationDispatcher> m_dispatcher;
    mutable std::mutex m_mutex;
    std::vector<std::weak_ptr<Observer>> m_observers;
    std::map<std::string /*audioDeviceId*/, std::shared_ptr<AudioDevice>> m_audioDevices;
    std::shared_ptr<detail::PeakRouter> m_pPeakRouter;
};

/* ==== Factory Functions ================================================== */

/**
 * @brief Creates a VolumeMixer implementation for the current operating system.
 * @ingroup public_api
 *
 * Supported platforms: Windows (WASAPI), macOS (CoreAudio) and Linux (PipeWire
 * and PulseAudio, through the system's libpulse). A process
 * should make one mixer and share it (a `std::shared_ptr` will do): each
 * mixer watches the whole system, and on macOS each taps every app's audio.
 *
 * @param options Opt-in behaviours, such as volume memory; see VolumeMixerOptions.
 * @throws std::runtime_error On unsupported platforms or unrecoverable OS initialization errors.
 * @return Owning pointer to the platform VolumeMixer instance.
 */
std::unique_ptr<VolumeMixer> createVolumeMixer(const VolumeMixerOptions &options = {});

} // namespace vmx
