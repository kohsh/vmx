/**
 * @file AudioSession.h
 * @brief Public AudioSession interface representing a per-application audio stream.
 * @ingroup public_api
 */

#pragma once

/* ==== Standard Library Includes ========================================== */
#include <cstdint>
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
 * @brief Represents an individual application audio session attached to an AudioDevice.
 * @ingroup public_api
 *
 * All public getters, mutators, and observer registration methods are thread-safe.
 * Observer callbacks are delivered asynchronously in strict FIFO order on a shared
 * internal NotificationDispatcher thread.
 */
class AudioSession
{
public: /* Enums */
    /**
     * @brief Playback activity state of an audio session.
     */
    enum class State
    {
        Active,   ///< Session is currently playing audio.
        Inactive, ///< Session exists but is not actively outputting audio.
        Expired,  ///< Session has ended and is pending removal.
        Unknown,  ///< State could not be determined.
    };

    /**
     * @brief Indicates whether per-session volume, mute, and peak controls are available.
     */
    enum class ControlCapability
    {
        Full,                 ///< Volume, mute, and peak metering are active and authorized.
        PendingAuthorization, ///< OS permission (e.g. macOS System Audio Recording TCC) has not been observed yet.
        Unsupported,          ///< Platform or OS version does not support per-session control.
    };

public: /* Classes */
    /**
     * @brief Listener interface for receiving AudioSession state updates.
     *
     * Callbacks are invoked on the internal NotificationDispatcher thread.
     * Observers are held via std::weak_ptr; destroying the observer automatically
     * unregisters it on subsequent notifications.
     */
    class Observer
    {
    public: /* Virtual Methods */
        virtual ~Observer() = default;

        /** @brief Invoked when the session's display name changes. */
        virtual void onNameChange(std::string name) = 0;

        /** @brief Invoked when the session's icon or application bundle path changes. */
        virtual void onIconPathChange(std::string iconPath) = 0;

        /** @brief Invoked when the session's playback activity state changes. */
        virtual void onStateChange(State state) = 0;

        /** @brief Invoked when the session's volume (1.0 is 100 %; more only where VolumeMixer::maxVolume() is above 1.0) changes. */
        virtual void onVolumeChange(float volume) = 0;

        /** @brief Invoked when the session's mute state changes. */
        virtual void onMuteChange(bool bMuted) = 0;

        /**
         * @brief Invoked when per-session control capability changes (e.g. TCC authorization observed).
         *
         * Has a default no-op implementation so existing observers do not need to override it.
         */
        virtual void onControlCapabilityChange(ControlCapability capability) { (void)capability; }
    };

public: /* Methods */
    /**
     * @brief Constructs an AudioSession and acquires the shared NotificationDispatcher.
     * @param volumeLimit The highest volume updateVolume() keeps: 1.0, unless the
     *                    platform can report more (see VolumeMixer::maxVolume()).
     */
    explicit AudioSession(float volumeLimit = 1.0f);

    /**
     * @brief Registers an observer to receive session updates.
     *
     * Duplicate registrations of the same observer instance are ignored.
     *
     * @param pObserver  Shared pointer to the observer (stored internally as std::weak_ptr).
     * @param bNotifyNow When true, enqueues an initial snapshot of all current properties
     *                   onto the NotificationDispatcher before any subsequent updates.
     */
    void addObserver(std::shared_ptr<Observer> pObserver, bool bNotifyNow);

    /**
     * @brief Unregisters a previously added observer.
     * @param pObserver Observer instance to remove.
     */
    void removeObserver(std::shared_ptr<Observer> pObserver);

    /** @brief Returns the display name of the owning application or session. */
    std::string getName() const;

    /** @brief Returns the platform-specific icon or application bundle path (may be empty). */
    std::string getIconPath() const;

    /** @brief Returns the current playback activity state. */
    State getState() const;

    /** @brief Returns the current session volume (1.0 is 100 %; more only where VolumeMixer::maxVolume() is above 1.0). */
    float getVolume() const;

    /** @brief Returns true if the session is currently muted. */
    bool isMuted() const;

    /** @brief Returns the most recent non-negative peak amplitude sample (finite values above 1.0 are preserved). */
    float getPeak() const;

    /** @brief Returns the OS process identifier (PID) of the owning process, or 0 if unavailable. */
    uint32_t getProcessId() const;

    /** @brief Returns true if this session represents OS system sounds (Windows' System Sounds session; `systemsoundserverd` on macOS). */
    bool isSystemSounds() const;

    /** @brief Returns the current per-session control capability / authorization status. */
    ControlCapability getControlCapability() const;

    /** @brief Convenience helper returning true iff getControlCapability() == ControlCapability::Full. */
    bool canControlVolume() const;

public: /* Virtual Methods */
    /** @brief Virtual destructor. */
    virtual ~AudioSession();

    /**
     * @brief Requests a change to the session's volume level.
     *
     * Non-finite values (NaN, infinity) are ignored; finite values are clamped to
     * 0.0 and the mixer's VolumeMixer::maxVolume().
     *
     * @param volume Desired volume, where 1.0 is 100 %.
     * @return true if the backend accepted the change, false on failure or unsupported control.
     */
    virtual bool changeVolume(float volume) = 0;

    /**
     * @brief Requests a change to the session's mute state.
     *
     * @param bMuted true to mute the session, false to unmute.
     * @return true if the backend accepted the change, false on failure or unsupported control.
     */
    virtual bool changeMute(bool bMuted) = 0;

protected: /* Methods */
    /**
     * @name Protected Backend & Subclass Hooks
     * @brief State-update helpers intended for platform backends and test doubles.
     *
     * Each `update*()` helper updates cached state under lock and, when the value
     * changed, dispatches the corresponding `AudioSession::Observer` notification
     * asynchronously—except `updatePeakSample()` (which forwards to the owning
     * `VolumeMixer`'s `PeakSink` for per-observer `PeakRate` delivery) and
     * `updateProcessId()` / `updateSystemSounds()` (which update cached fields
     * without emitting an observer callback).
     * @{
     */
    /** @brief Updates the cached display name and notifies observers if changed. */
    void updateName(std::string name);
    /** @brief Updates the cached icon path and notifies observers if changed. */
    void updateIconPath(std::string iconPath);
    /** @brief Updates the cached playback state and notifies observers if changed. */
    void updateState(State state);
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
    /** @brief Updates the cached OS process identifier (PID). */
    void updateProcessId(uint32_t processId);
    /** @brief Updates whether this session represents OS system sounds. */
    void updateSystemSounds(bool bSystemSounds);
    /** @brief Updates the cached control capability and notifies observers if changed. */
    void updateControlCapability(ControlCapability capability);
    /** @} */

private: /* Friends */
    friend class VolumeMixer;
    friend class AudioDevice;

private: /* Members */
    std::shared_ptr<NotificationDispatcher> m_dispatcher;
    std::shared_ptr<detail::PeakSink> m_pPeakSink;
    mutable std::recursive_mutex m_mutex;
    std::string m_name = "";
    std::string m_iconPath = "";
    State m_state = State::Unknown;
    const float m_volumeLimit;
    float m_volume = 0.0f;
    bool m_bMuted = false;
    float m_peak = 0.0f;
    uint32_t m_processId = 0;
    bool m_bSystemSounds = false;
    ControlCapability m_controlCapability = ControlCapability::Full;
    std::vector<std::weak_ptr<Observer>> m_observers;
};

} // namespace vmx
