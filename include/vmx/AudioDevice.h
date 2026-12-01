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
    virtual bool changeVolume(float volume) = 0;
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
