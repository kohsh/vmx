#pragma once

/* ==== Application Includes =============================================== */
#include "MacOSProcessTap.h"
#include "PeriodicWorkThread.h"
#include <vmx/VolumeMixer.h>

/* ==== Standard Library Includes ========================================== */
#include <atomic>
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
#include <dispatch/dispatch.h>

namespace vmx
{

/* ==== Helper Classes ===================================================== */
struct MacOSSessionSettings
{
    float volume = 1.0f;
    bool bMuted = false;
};

class MacOSSessionStateCache
{
public:
    MacOSSessionSettings lookup(pid_t pid, const std::string &bundleId) const
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (pid > 0)
        {
            auto it = m_byPid.find(pid);
            if (it != m_byPid.end())
            {
                return it->second;
            }
        }
        if (!bundleId.empty())
        {
            auto it = m_byBundleId.find(bundleId);
            if (it != m_byBundleId.end())
            {
                return it->second;
            }
        }
        return {};
    }

    void updateVolume(pid_t pid, const std::string &bundleId, float volume)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (pid > 0)
        {
            m_byPid[pid].volume = volume;
        }
        if (!bundleId.empty())
        {
            m_byBundleId[bundleId].volume = volume;
        }
    }

    void updateMute(pid_t pid, const std::string &bundleId, bool bMuted)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (pid > 0)
        {
            m_byPid[pid].bMuted = bMuted;
        }
        if (!bundleId.empty())
        {
            m_byBundleId[bundleId].bMuted = bMuted;
        }
    }

private:
    mutable std::mutex m_mutex;
    std::map<pid_t, MacOSSessionSettings> m_byPid;
    std::map<std::string, MacOSSessionSettings> m_byBundleId;
};

/* ==== Volume Mixer Classes =============================================== */
class MacOSAudioSession : public AudioSession
{
public: /* Methods */
    MacOSAudioSession(
        AudioObjectID processObjectId,
        AudioDeviceID targetDeviceId,
        const std::string &targetDeviceUid,
        std::shared_ptr<MacOSSessionStateCache> stateCache
    );
    std::string getId() const { return m_id; }
    AudioObjectID getObjectId() const { return m_processObjectId; }
    float peakSample();

public: /* Virtual Methods */
    virtual ~MacOSAudioSession();
    virtual void changeVolume(float volume) override;
    virtual void changeMute(bool bMuted) override;

private: /* Methods */
    void refreshState();
    void onPropertyChanged(UInt32 numberAddresses, const AudioObjectPropertyAddress *addresses);

private: /* Members */
    std::recursive_mutex m_mutex;
    std::atomic<bool> m_bDestroyed{false};
    AudioObjectID m_processObjectId = kAudioObjectUnknown;
    std::string m_id;
    pid_t m_pid = 0;
    std::string m_bundleId;
    dispatch_queue_t m_listenerQueue = nullptr;
    AudioObjectPropertyListenerBlock m_propertyListenerBlock = nullptr;
    std::vector<AudioObjectPropertyAddress> m_registeredListeners;
    std::shared_ptr<MacOSSessionStateCache> m_stateCache;
    std::unique_ptr<MacOSProcessTap> m_processTap;
};

class MacOSAudioDevice : public AudioDevice
{
public: /* Methods */
    MacOSAudioDevice(
        AudioDeviceID deviceId,
        bool bDefaultDevice,
        std::shared_ptr<MacOSSessionStateCache> sessionStateCache
    );
    std::string getUid() const { return m_uid; }
    AudioDeviceID getDeviceId() const { return m_deviceId; }
    void setDefaultDevice(bool bDefaultDevice);
    void syncSessions(const std::set<AudioObjectID> &activeProcessObjectIds);
    void peakSample();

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

private: /* Members */
    std::recursive_mutex m_mutex;
    std::atomic<bool> m_bDestroyed{false};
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
    void peakSample();
    void onSystemPropertyChanged(UInt32 numberAddresses, const AudioObjectPropertyAddress *addresses);
    void onProcessPropertyChanged(UInt32 numberAddresses, const AudioObjectPropertyAddress *addresses);

private: /* Members */
    std::mutex m_mutex;
    std::atomic<bool> m_bDestroyed{false};
    dispatch_queue_t m_listenerQueue = nullptr;
    AudioObjectPropertyListenerBlock m_systemListenerBlock = nullptr;
    AudioObjectPropertyListenerBlock m_processListenerBlock = nullptr;
    std::vector<AudioObjectPropertyAddress> m_registeredSystemListeners;
    std::set<AudioObjectID> m_trackedProcessObjects;
    std::shared_ptr<MacOSSessionStateCache> m_sessionStateCache;
    std::map<AudioDeviceID, std::shared_ptr<MacOSAudioDevice>> m_devicesByAudioId;
    PeriodicWorkThread m_peakSamplingThread;
};

} // namespace vmx
