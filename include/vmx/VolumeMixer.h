#pragma once

/* ==== Standard Library Includes ========================================== */
#include <chrono>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace vmx
{

class NotificationDispatcher;

/* ==== Classes ============================================================ */
class AudioSession
{
public: /* Enums */
    enum class State
    {
        Active,
        Inactive,
        Expired,
        Unknown,
    };

    enum class ControlCapability
    {
        Full,
        PendingAuthorization,
        Unsupported,
    };

public: /* Classes */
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
    void addObserver(std::shared_ptr<Observer> pObserver, bool bNotifyNow);
    void removeObserver(std::shared_ptr<Observer> pObserver);
    std::string getName() const;
    std::string getIconPath() const;
    State getState() const;
    float getVolume() const;
    bool isMuted() const;
    float getPeak() const;
    uint32_t getProcessId() const;
    bool isSystemSounds() const;
    ControlCapability getControlCapability() const;
    bool canControlVolume() const;

public: /* Virtual Methods */
    virtual ~AudioSession();
    virtual void changeVolume(float volume) = 0;
    virtual void changeMute(bool bMuted) = 0;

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

class AudioDevice
{
public: /* Enums */
    enum class State
    {
        Active,
        Disabled,
        NotPresent,
        Unplugged,
        Unknown,
    };

public: /* Classes */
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
    void addObserver(std::shared_ptr<Observer> pObserver, bool bNotifyNow);
    void removeObserver(std::shared_ptr<Observer> pObserver);
    std::string getName() const;
    std::string getIconPath() const;
    State getState() const;
    bool isDefault() const;
    float getVolume() const;
    bool isMuted() const;
    float getPeak() const;
    std::map<std::string, std::weak_ptr<AudioSession>> getSessions() const;

public: /* Virtual Methods */
    virtual ~AudioDevice();
    virtual void changeVolume(float volume) = 0;
    virtual void changeMute(bool bMuted) = 0;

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

class VolumeMixer
{
public: /* Classes */
    class Observer
    {
    public: /* Virtual Methods */
        virtual ~Observer() = default;
        virtual void onAudioDeviceAdded(const std::string &audioDeviceId, std::weak_ptr<AudioDevice> pAudioDevice) = 0;
        virtual void onAudioDeviceRemoved(const std::string &audioDeviceId) = 0;
    };

public: /* Methods */
    VolumeMixer();
    void addObserver(std::shared_ptr<Observer> pObserver, bool bNotifyNow);
    void removeObserver(std::shared_ptr<Observer> pObserver);
    std::map<std::string, std::weak_ptr<AudioDevice>> getDevices() const;

public: /* Virtual Methods */
    virtual ~VolumeMixer();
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
std::unique_ptr<VolumeMixer> createVolumeMixer();

} // namespace vmx