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

/* ==== Classes ============================================================ */

/**
 * @brief Represents an individual application audio session attached to an AudioDevice.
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
        virtual void onNameChange(std::string name) = 0;
        virtual void onIconPathChange(std::string iconPath) = 0;
        virtual void onStateChange(State state) = 0;
        virtual void onVolumeChange(float volume) = 0;
        virtual void onMuteChange(bool bMuted) = 0;
        virtual void onPeakSample(float peak) = 0;
        virtual void onControlCapabilityChange(ControlCapability capability) { (void)capability; }
    };

public: /* Methods */
    AudioSession();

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

    /** @brief Returns the current normalized session volume in [0.0, 1.0]. */
    float getVolume() const;

    /** @brief Returns true if the session is currently muted. */
    bool isMuted() const;

    /** @brief Returns the most recent normalized peak amplitude sample in [0.0, 1.0]. */
    float getPeak() const;

    /** @brief Returns the OS process identifier (PID) of the owning process, or 0 if unavailable. */
    uint32_t getProcessId() const;

    /** @brief Returns true if this session represents OS system sounds (Windows). */
    bool isSystemSounds() const;

    /** @brief Returns the current per-session control capability / authorization status. */
    ControlCapability getControlCapability() const;

    /** @brief Convenience helper returning true iff getControlCapability() == ControlCapability::Full. */
    bool canControlVolume() const;

public: /* Virtual Methods */
    virtual ~AudioSession();

    /**
     * @brief Requests a change to the session's volume level.
     *
     * Values outside [0.0, 1.0] are clamped by the backend.
     *
     * @param volume Desired normalized volume in [0.0, 1.0].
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
    void updateName(std::string name);
    void updateIconPath(std::string iconPath);
    void updateState(State state);
    void updateVolume(float volume);
    void updateMute(bool bMuted);
    void updatePeakSample(float peak);
    void updateProcessId(uint32_t processId);
    void updateSystemSounds(bool bSystemSounds);
    void updateControlCapability(ControlCapability capability);

private: /* Members */
    std::shared_ptr<NotificationDispatcher> m_dispatcher;
    mutable std::recursive_mutex m_mutex;
    std::string m_name = "";
    std::string m_iconPath = "";
    State m_state = State::Unknown;
    float m_volume = 0.0f;
    bool m_bMuted = false;
    float m_peak = 0.0f;
    uint32_t m_processId = 0;
    bool m_bSystemSounds = false;
    ControlCapability m_controlCapability = ControlCapability::Full;
    std::vector<std::weak_ptr<Observer>> m_observers;
};

} // namespace vmx
