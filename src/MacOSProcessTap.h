#pragma once

/* ==== Standard Library Includes ========================================== */
#include <atomic>
#include <memory>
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
        const std::string &targetDeviceUid
    );

public: /* Methods */
    ~MacOSProcessTap();
    MacOSProcessTap(const MacOSProcessTap&) = delete;
    MacOSProcessTap& operator=(const MacOSProcessTap&) = delete;

    void setVolume(float volume);
    void setMute(bool bMuted);
    float consumePeak();
    bool isActive() const { return m_bStarted; }
    static constexpr const char* kAggregateUidPrefix = "com.vmx.tap-aggregate.";

private: /* Methods */
    MacOSProcessTap() = default;
    bool start(
        AudioObjectID processObjectId,
        AudioDeviceID targetDeviceId,
        const std::string &targetDeviceUid
    );
    void stop();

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
    AudioObjectID m_tapId = kAudioObjectUnknown;
    AudioDeviceID m_aggregateDeviceId = kAudioObjectUnknown;
    AudioDeviceIOProcID m_ioProcId = nullptr;
    bool m_bStarted = false;
    UInt32 m_tapInputBufferOffset = 0;

    std::atomic<float> m_targetVolume{1.0f};
    std::atomic<bool> m_bMuted{false};
    std::atomic<float> m_peakAccumulator{0.0f};

    // Accessed exclusively on CoreAudio's real-time IO thread
    float m_currentGain = 1.0f;
};

} // namespace vmx
