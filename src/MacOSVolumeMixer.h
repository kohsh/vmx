#pragma once

/* ==== Application Includes =============================================== */
#include <vmx/VolumeMixer.h>

/* ==== Standard Library Includes ========================================== */
#include <chrono>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <vector>

/* ==== Operating System Includes ========================================== */
#include <AudioToolbox/AudioHardwareService.h>
#include <CoreAudio/CoreAudio.h>
#include <CoreFoundation/CoreFoundation.h>

namespace vmx
{

/* ==== Volume Mixer Classes =============================================== */
class MacOSAudioSession : public AudioSession
{
public: /* Methods */
    MacOSAudioSession(AudioObjectID processObjectId);
    std::string getId() const { return m_id; }
    AudioObjectID getObjectId() const { return m_processObjectId; }

public: /* Virtual Methods */
    virtual ~MacOSAudioSession();
    virtual void changeVolume(float volume) override;
    virtual void changeMute(bool bMuted) override;

private: /* Methods */
    void refreshState();
    void onPropertyChanged(UInt32 numberAddresses, const AudioObjectPropertyAddress *addresses);
    static OSStatus propertyListenerProc(
        AudioObjectID objectId,
        UInt32 numberAddresses,
        const AudioObjectPropertyAddress *addresses,
        void *clientData
    );

private: /* Members */
    std::recursive_mutex m_mutex;
    AudioObjectID m_processObjectId = kAudioObjectUnknown;
    std::string m_id;
    pid_t m_pid = 0;
    std::string m_bundleId;
    std::vector<AudioObjectPropertyAddress> m_registeredListeners;
};

class MacOSAudioDevice : public AudioDevice
{
public: /* Methods */
    MacOSAudioDevice(AudioDeviceID deviceId, bool bDefaultDevice);
    std::string getUid() const { return m_uid; }
    AudioDeviceID getDeviceId() const { return m_deviceId; }
    void setDefaultDevice(bool bDefaultDevice);
    void syncSessions(const std::set<AudioObjectID> &activeProcessObjectIds);

public: /* Virtual Methods */
    virtual ~MacOSAudioDevice();
    virtual void changeVolume(float volume) override;
    virtual void changeMute(bool bMuted) override;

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
    static OSStatus propertyListenerProc(
        AudioObjectID objectId,
        UInt32 numberAddresses,
        const AudioObjectPropertyAddress *addresses,
        void *clientData
    );

private: /* Members */
    std::recursive_mutex m_mutex;
    AudioDeviceID m_deviceId = kAudioObjectUnknown;
    std::string m_uid;
    std::vector<AudioObjectPropertyAddress> m_registeredListeners;
    std::map<AudioObjectID, std::shared_ptr<MacOSAudioSession>> m_sessions;
};

class MacOSVolumeMixer : public VolumeMixer
{
public: /* Methods */
    MacOSVolumeMixer();

public: /* Virtual Methods */
    virtual ~MacOSVolumeMixer();
    virtual void setPeakSamplingPeriod(std::chrono::milliseconds period) override;

private: /* Methods */
    void refreshDevices();
    void refreshDefaultDevice();
    void refreshProcesses();
    void onSystemPropertyChanged(UInt32 numberAddresses, const AudioObjectPropertyAddress *addresses);
    void onProcessPropertyChanged(AudioObjectID processObjectId, UInt32 numberAddresses, const AudioObjectPropertyAddress *addresses);
    static OSStatus systemPropertyListenerProc(
        AudioObjectID objectId,
        UInt32 numberAddresses,
        const AudioObjectPropertyAddress *addresses,
        void *clientData
    );
    static OSStatus processPropertyListenerProc(
        AudioObjectID objectId,
        UInt32 numberAddresses,
        const AudioObjectPropertyAddress *addresses,
        void *clientData
    );

private: /* Members */
    std::mutex m_mutex;
    std::chrono::milliseconds m_peakSamplingPeriod{0};
    std::vector<AudioObjectPropertyAddress> m_registeredSystemListeners;
    std::set<AudioObjectID> m_trackedProcessObjects;
    std::map<AudioDeviceID, std::shared_ptr<MacOSAudioDevice>> m_devicesByAudioId;
};

} // namespace vmx
