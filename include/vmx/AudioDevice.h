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

/* ==== Classes ============================================================ */

/**
 * @brief Represents an OS audio output endpoint and its attached AudioSessions.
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
        virtual void onNameChange(std::string name) = 0;
        virtual void onIconPathChange(std::string iconPath) = 0;
        virtual void onStateChange(State state) = 0;
        virtual void onDefaultChange(bool bIsDefaultDevice) = 0;
        virtual void onVolumeChange(float volume) = 0;
        virtual void onMuteChange(bool bMuted) = 0;
        virtual void onPeakSample(float peak) = 0;
        virtual void onAudioSessionAdded(const std::string &audioSessionId, std::weak_ptr<AudioSession> pAudioSession) = 0;
        virtual void onAudioSessionRemoved(const std::string &audioSessionId) = 0;
    };

public: /* Methods */
    AudioDevice();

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

    /** @brief Returns the current normalized master output volume in [0.0, 1.0]. */
    float getVolume() const;

    /** @brief Returns true if the device is currently muted. */
    bool isMuted() const;

    /** @brief Returns the most recent normalized peak amplitude sample in [0.0, 1.0]. */
    float getPeak() const;

    /**
     * @brief Returns a snapshot map of currently active audio sessions keyed by session ID.
     *
     * Sessions are returned as std::weak_ptr; lock before use and handle expiration gracefully.
     */
    std::map<std::string, std::weak_ptr<AudioSession>> getSessions() const;

public: /* Virtual Methods */
    virtual ~AudioDevice();

    /**
     * @brief Requests a change to the device's master output volume.
     *
     * Values outside [0.0, 1.0] are clamped by the backend.
     *
     * @param volume Desired normalized volume in [0.0, 1.0].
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
    void updateName(std::string name);
    void updateIconPath(std::string iconPath);
    void updateState(State state);
    void updateDefault(bool bIsDefaultDevice);
    void updateVolume(float volume);
    void updateMute(bool bMuted);
    void updatePeakSample(float peak);
    void addSession(const std::string &audioSessionId, std::shared_ptr<AudioSession> pAudioSession);
    void removeSession(const std::string &audioSessionId);

private: /* Members */
    std::shared_ptr<NotificationDispatcher> m_dispatcher;
    mutable std::recursive_mutex m_mutex;
    std::string m_name = "";
    std::string m_iconPath = "";
    State m_state = State::Unknown;
    bool m_bIsDefaultDevice = false;
    float m_volume = 0.0f;
    bool m_bMuted = false;
    float m_peak = 0.0f;
    std::vector<std::weak_ptr<Observer>> m_observers;
    std::map<std::string /*audioSessionId*/, std::shared_ptr<AudioSession>> m_audioSessions;
};

} // namespace vmx
