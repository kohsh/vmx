/**
 * @file AudioDevice.h
 * @brief Public AudioDevice interface representing an OS audio output endpoint.
 * @ingroup public_api
 */

#pragma once

/* ==== VMX Includes ======================================================= */
#include <vmx/AudioSession.h>

/* ==== Standard Library Includes ========================================== */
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
class PeakSink;
} // namespace detail

/* ==== Classes ============================================================ */

/**
 * @brief Represents an OS audio output endpoint and its attached AudioSessions.
 * @ingroup public_api
 *
 * All public getters, mutators, and observer registration methods are thread-safe.
 * Observer callbacks are delivered asynchronously in strict FIFO order on a shared
 * internal NotificationDispatcher thread.
 */
class AudioDevice
{
public: /* Enums */
    /**
     * @brief Availability state of an audio endpoint device.
     */
    enum class State
    {
        Active,     ///< Device is connected and available for audio output.
        Disabled,   ///< Device is disabled in OS settings.
        NotPresent, ///< Device is no longer present in the system.
        Unplugged,  ///< Device jack is unplugged.
        Unknown,    ///< State could not be determined.
    };

public: /* Classes */
    /**
     * @brief Listener interface for receiving AudioDevice property and session lifecycle updates.
     *
     * Callbacks are invoked on the internal NotificationDispatcher thread.
     * Observers are held via std::weak_ptr.
     */
    class Observer
    {
    public: /* Virtual Methods */
        virtual ~Observer() = default;

        /** @brief Invoked when the device's human-readable name changes. */
        virtual void onNameChange(std::string name) = 0;

        /** @brief Invoked when the device's platform-specific icon path changes. */
        virtual void onIconPathChange(std::string iconPath) = 0;

        /** @brief Invoked when the device's availability state changes. */
        virtual void onStateChange(State state) = 0;

        /** @brief Invoked when the device becomes or ceases to be the OS default output device. */
        virtual void onDefaultChange(bool bIsDefaultDevice) = 0;

        /** @brief Invoked when the device's master volume (1.0 is 100 %; more only where VolumeMixer::maxVolume() is above 1.0) changes. */
        virtual void onVolumeChange(float volume) = 0;

        /** @brief Invoked when the device's master mute state changes. */
        virtual void onMuteChange(bool bMuted) = 0;

        /**
         * @brief Invoked when an AudioSession attaches to this device.
         * @param audioSessionId Platform-assigned session identifier.
         * @param pAudioSession  Weak pointer to the session; lock before use.
         */
        virtual void onAudioSessionAdded(const std::string &audioSessionId, std::weak_ptr<AudioSession> pAudioSession) = 0;

        /**
         * @brief Invoked when an AudioSession detaches from or expires on this device.
         * @param audioSessionId Identifier of the removed session.
         */
        virtual void onAudioSessionRemoved(const std::string &audioSessionId) = 0;
    };

public: /* Methods */
    /**
     * @brief Constructs an AudioDevice and acquires the shared NotificationDispatcher.
     * @param volumeLimit The highest volume updateVolume() keeps: 1.0, unless the
     *                    platform can report more (see VolumeMixer::maxVolume()).
     */
    explicit AudioDevice(float volumeLimit = 1.0f);

    /**
     * @brief Registers an observer to receive device property and session updates.
     *
     * Duplicate registrations of the same observer instance are ignored.
     *
     * @param pObserver  Shared pointer to the observer (stored internally as std::weak_ptr).
     * @param bNotifyNow When true, enqueues an initial snapshot of all current properties
     *                   and active sessions onto the NotificationDispatcher.
     */
    void addObserver(std::shared_ptr<Observer> pObserver, bool bNotifyNow);

    /**
     * @brief Unregisters a previously added observer.
     * @param pObserver Observer instance to remove.
     */
    void removeObserver(std::shared_ptr<Observer> pObserver);

    /** @brief Returns the human-readable device name. */
    std::string getName() const;

    /** @brief Returns the platform-specific device icon path (may be empty). */
    std::string getIconPath() const;

    /** @brief Returns the current availability state of the device. */
    State getState() const;

    /** @brief Returns true if this device is currently the OS default output device. */
    bool isDefault() const;

    /** @brief Returns the current master output volume (1.0 is 100 %; more only where VolumeMixer::maxVolume() is above 1.0). */
    float getVolume() const;

    /** @brief Returns true if the device is currently muted. */
    bool isMuted() const;

    /** @brief Returns the most recent non-negative peak amplitude sample (finite values above 1.0 are preserved). */
    float getPeak() const;

    /**
     * @brief Returns a snapshot map of currently active audio sessions keyed by session ID.
     *
     * Sessions are returned as std::weak_ptr; lock before use and handle expiration gracefully.
     */
    std::map<std::string, std::weak_ptr<AudioSession>> getSessions() const;

public: /* Virtual Methods */
    /** @brief Virtual destructor. */
    virtual ~AudioDevice();

    /**
     * @brief Requests a change to the device's master output volume.
     *
     * Non-finite values (NaN, infinity) are ignored; finite values are clamped to
     * 0.0 and the mixer's VolumeMixer::maxVolume().
     *
     * @param volume Desired volume, where 1.0 is 100 %.
     * @return true if the backend applied the volume change, false otherwise.
     */
    virtual bool changeVolume(float volume) = 0;

    /**
     * @brief Requests a change to the device's master mute state.
     *
     * @param bMuted true to mute the device, false to unmute.
     * @return true if the backend applied the mute change, false otherwise.
     */
    virtual bool changeMute(bool bMuted) = 0;

protected: /* Methods */
    /**
     * @name Protected Backend & Subclass Hooks
     * @brief State-update and session-lifecycle helpers for platform backends and test doubles.
     * @{
     */
    /** @brief Updates the cached device name and notifies observers if changed. */
    void updateName(std::string name);
    /** @brief Updates the cached icon path and notifies observers if changed. */
    void updateIconPath(std::string iconPath);
    /** @brief Updates the cached availability state and notifies observers if changed. */
    void updateState(State state);
    /** @brief Updates the cached default-device flag and notifies observers if changed. */
    void updateDefault(bool bIsDefaultDevice);
    /**
     * @brief Updates the cached volume and notifies observers if changed.
     *
     * Non-finite values (NaN, infinity) are ignored, keeping the last valid value
     * without notifying observers. Finite values are clamped to 0.0 and the limit
     * given to the constructor, and subjected to epsilon suppression.
     */
    void updateVolume(float volume);
    /** @brief Updates the cached mute state and notifies observers if changed. */
    void updateMute(bool bMuted);
    /**
     * @brief Records a new peak sample and passes it to the owning mixer.
     *
     * Non-finite values (NaN, infinity) are ignored, keeping the last valid value
     * without notifying observers. Negative finite values are clamped to 0.0, and
     * finite peaks above 1.0 are preserved. The mixer delivers peaks to its observers
     * at each one's own PeakRate (see VolumeMixer::Observer::onPeakSample());
     * getPeak() returns the latest.
     */
    void updatePeakSample(float peak);
    /** @brief Registers @p pAudioSession under @p audioSessionId and notifies observers. */
    void addSession(const std::string &audioSessionId, std::shared_ptr<AudioSession> pAudioSession);
    /** @brief Removes the session keyed by @p audioSessionId and notifies observers. */
    void removeSession(const std::string &audioSessionId);
    /** @} */

private: /* Friends */
    friend class VolumeMixer;

private: /* Members */
    std::shared_ptr<NotificationDispatcher> m_dispatcher;
    std::shared_ptr<detail::PeakSink> m_pPeakSink;
    mutable std::recursive_mutex m_mutex;
    std::string m_name = "";
    std::string m_iconPath = "";
    State m_state = State::Unknown;
    bool m_bIsDefaultDevice = false;
    const float m_volumeLimit;
    float m_volume = 0.0f;
    bool m_bMuted = false;
    float m_peak = 0.0f;
    std::vector<std::weak_ptr<Observer>> m_observers;
    std::map<std::string /*audioSessionId*/, std::shared_ptr<AudioSession>> m_audioSessions;
};

} // namespace vmx
