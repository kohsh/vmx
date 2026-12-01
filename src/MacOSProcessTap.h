#pragma once

/* ==== Standard Library Includes ========================================== */
#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <string>

/* ==== Operating System Includes ========================================== */
#include <CoreAudio/CoreAudio.h>

namespace vmx
{

class MacOSProcessTap
{
public: /* Factory */
    static std::unique_ptr<MacOSProcessTap> create(
        AudioObjectID processObjectId,
        AudioDeviceID targetDeviceId,
        const std::string &targetDeviceUid,
        float initialVolume = 1.0f,
        bool bInitialMuted = false,
        std::function<void()> onAuthorized = nullptr
    );

public: /* Methods */
    ~MacOSProcessTap();
    MacOSProcessTap(const MacOSProcessTap&) = delete;
    MacOSProcessTap& operator=(const MacOSProcessTap&) = delete;

    void setVolume(float volume);
    void setMute(bool bMuted);
    float consumePeak();
    bool isActive() const { return m_bStarted; }
    bool isAuthorized() const;
    static bool isProcessAuthorized();
    static constexpr const char* kAggregateUidPrefix = "com.vmx.tap-aggregate.";

private: /* Methods */
    struct RecoveryState;

    MacOSProcessTap(
        AudioObjectID processObjectId,
        AudioDeviceID targetDeviceId,
        std::string targetDeviceUid,
        float initialVolume,
        bool bInitialMuted,
        std::function<void()> onAuthorized
    );
    bool startLocked(bool bMuteWhenTapped);
    void stopLocked();
    bool setTapMuteBehaviorLocked(bool bMuteWhenTapped);
    void registerTargetListeners();
    void unregisterTargetListeners();
    void registerAggregateListenersLocked();
    void unregisterAggregateListenersLocked();
    void handleDeviceConfigurationChange();
    void handleAuthorizationObserved();
    void markAudioObserved() noexcept;
    void updateInterceptionMode();

    OSStatus processAudio(
        const AudioBufferList *inInputData,
        AudioBufferList *outOutputData
    ) noexcept;

    static OSStatus ioProc(
        AudioDeviceID inDevice,
        const AudioTimeStamp *inNow,
        const AudioBufferList *inInputData,
        const AudioTimeStamp *inInputTime,
        AudioBufferList *outOutputData,
        const AudioTimeStamp *inOutputTime,
        void *inClientData
    ) noexcept;

private: /* Members */
    std::mutex m_lifecycleMutex;
    AudioObjectID m_processObjectId = kAudioObjectUnknown;
    AudioDeviceID m_targetDeviceId = kAudioObjectUnknown;
    std::string m_targetDeviceUid;

    AudioObjectID m_tapId = kAudioObjectUnknown;
    AudioDeviceID m_aggregateDeviceId = kAudioObjectUnknown;
    AudioDeviceIOProcID m_ioProcId = nullptr;
    bool m_bStarted = false;
    bool m_bInterceptionEnabled = false;
    UInt32 m_tapInputBufferOffset = 0;

    std::atomic<bool> m_bDestroyed{false};
    std::atomic<bool> m_bAudioObserved{false};
    std::atomic<bool> m_bPassthroughActive{false};
    std::atomic<float> m_targetVolume{1.0f};
    std::atomic<bool> m_bMuted{false};
    std::atomic<float> m_peakAccumulator{0.0f};
    std::function<void()> m_onAuthorized;
    std::unique_ptr<RecoveryState> m_recovery;

    // Accessed exclusively on CoreAudio's real-time IO thread (or while stopped)
    float m_currentGain = 1.0f;
    bool m_bWasPassthroughActive = false;
};

} // namespace vmx
