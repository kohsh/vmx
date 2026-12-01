#pragma once

/* ==== Application Includes =============================================== */
#include "MacOSCoreAudioUtils.h"
#include "MacOSProcessTap.h"
#include <vmx/AudioSession.h>

/* ==== Standard Library Includes ========================================== */
#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

/* ==== Operating System Includes ========================================== */
#include <CoreAudio/CoreAudio.h>
#include <dispatch/dispatch.h>

namespace vmx
{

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
    void refreshState();

public: /* Virtual Methods */
    virtual ~MacOSAudioSession();
    virtual bool changeVolume(float volume) override;
    virtual bool changeMute(bool bMuted) override;

private: /* Methods */
    void markAuthorized();
    void handleAuthorizationState();
    void onTapAuthorized();
    void onPropertyChanged(UInt32 numberAddresses, const AudioObjectPropertyAddress *addresses);

private: /* Members */
    std::recursive_mutex m_mutex;
    std::atomic<bool> m_bDestroyed{false};
    std::atomic<bool> m_bLoggedAuthorized{false};
    std::atomic<bool> m_bLoggedPendingAuthControl{false};
    std::atomic<bool> m_bLoggedSilentActiveHint{false};
    std::atomic<bool> m_bLoggedUnknownState{false};
    std::atomic<uint32_t> m_silentActivePolls{0};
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

} // namespace vmx
