#pragma once

/* ==== Application Includes =============================================== */
#include "MacOSAudioSession.h"
#include "MacOSCoreAudioUtils.h"
#include <vmx/AudioDevice.h>

/* ==== Standard Library Includes ========================================== */
#include <atomic>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <vector>

/* ==== Operating System Includes ========================================== */
#include <AudioToolbox/AudioHardwareService.h>
#include <CoreAudio/CoreAudio.h>
#include <dispatch/dispatch.h>

namespace vmx
{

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
    virtual bool changeVolume(float volume) override;
    virtual bool changeMute(bool bMuted) override;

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
    std::atomic<bool> m_bLoggedFallbackName{false};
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

} // namespace vmx
