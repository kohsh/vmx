/* ==== Application Includes =============================================== */
#include "AudioDsp.h"
#include "MacOSProcessTap.h"
#include <vmx/Log.h>

/* ==== Standard Library Includes ========================================== */
#include <algorithm>
#include <cmath>
#include <cstring>
#include <exception>
#include <vector>

/* ==== Operating System Includes ========================================== */
#import <CoreAudio/AudioHardwareTapping.h>
#import <CoreAudio/CATapDescription.h>
#import <Foundation/Foundation.h>
#include <dispatch/dispatch.h>

namespace vmx
{

namespace
{

bool isFloat32LinearPcm(const AudioStreamBasicDescription &asbd) noexcept
{
    return asbd.mFormatID == kAudioFormatLinearPCM &&
           (asbd.mFormatFlags & kAudioFormatFlagIsFloat) != 0 &&
           asbd.mBitsPerChannel == 32 &&
           asbd.mChannelsPerFrame > 0 &&
           asbd.mSampleRate > 0.0;
}

bool getStreamFormat(
    AudioObjectID objectId,
    AudioObjectPropertySelector selector,
    AudioObjectPropertyScope scope,
    AudioStreamBasicDescription &outAsbd
)
{
    const AudioObjectPropertyAddress address = {
        selector,
        scope,
        kAudioObjectPropertyElementMain
    };
    if (!AudioObjectHasProperty(objectId, &address))
    {
        return false;
    }

    UInt32 dataSize = sizeof(outAsbd);
    return AudioObjectGetPropertyData(objectId, &address, 0, nullptr, &dataSize, &outAsbd) == noErr;
}

UInt32 getInputBufferCount(AudioDeviceID deviceId)
{
    const AudioObjectPropertyAddress address = {
        kAudioDevicePropertyStreamConfiguration,
        kAudioObjectPropertyScopeInput,
        kAudioObjectPropertyElementMain
    };
    if (!AudioObjectHasProperty(deviceId, &address))
    {
        return 0;
    }

    UInt32 dataSize = 0;
    if (AudioObjectGetPropertyDataSize(deviceId, &address, 0, nullptr, &dataSize) != noErr || dataSize == 0)
    {
        return 0;
    }

    std::vector<UInt8> storage(dataSize);
    auto *bufferList = reinterpret_cast<AudioBufferList*>(storage.data());
    if (AudioObjectGetPropertyData(deviceId, &address, 0, nullptr, &dataSize, bufferList) != noErr)
    {
        return 0;
    }

    return bufferList->mNumberBuffers;
}

void updateAtomicMax(std::atomic<float> &target, float value) noexcept
{
    float prev = target.load(std::memory_order_relaxed);
    while (value > prev && !target.compare_exchange_weak(prev, value, std::memory_order_relaxed))
    {
    }
}

void zeroOutputBuffers(AudioBufferList *outOutputData) noexcept
{
    if (outOutputData == nullptr)
    {
        return;
    }

    for (UInt32 b = 0; b < outOutputData->mNumberBuffers; ++b)
    {
        AudioBuffer &buf = outOutputData->mBuffers[b];
        if (buf.mData != nullptr && buf.mDataByteSize > 0)
        {
            std::memset(buf.mData, 0, buf.mDataByteSize);
        }
    }
}

dsp::AudioBufferView makeInputView(const AudioBufferList *bufferList, UInt32 offset) noexcept
{
    dsp::AudioBufferView view{};
    if (bufferList == nullptr || offset >= bufferList->mNumberBuffers)
    {
        return view;
    }

    const UInt32 bufCount = bufferList->mNumberBuffers - offset;
    if (bufCount == 1)
    {
        const AudioBuffer &buf = bufferList->mBuffers[offset];
        if (buf.mData == nullptr || buf.mNumberChannels == 0)
        {
            return view;
        }
        const size_t ch = std::min<size_t>(buf.mNumberChannels, dsp::AudioBufferView::kMaxChannels);
        const auto *base = static_cast<const float*>(buf.mData);
        view.channelCount = ch;
        view.stride = buf.mNumberChannels;
        view.frameCount = buf.mDataByteSize / (sizeof(float) * buf.mNumberChannels);
        for (size_t c = 0; c < ch; ++c)
        {
            view.readPtrs[c] = base + c;
        }
    }
    else
    {
        const size_t ch = std::min<size_t>(bufCount, dsp::AudioBufferView::kMaxChannels);
        view.channelCount = ch;
        view.stride = 1;
        size_t minFrames = 0;
        bool hasAny = false;
        for (size_t c = 0; c < ch; ++c)
        {
            const AudioBuffer &buf = bufferList->mBuffers[offset + static_cast<UInt32>(c)];
            if (buf.mData != nullptr)
            {
                view.readPtrs[c] = static_cast<const float*>(buf.mData);
                const size_t bufFrames = buf.mDataByteSize / sizeof(float);
                minFrames = hasAny ? std::min(minFrames, bufFrames) : bufFrames;
                hasAny = true;
            }
        }
        view.frameCount = minFrames;
    }
    return view;
}

dsp::AudioBufferView makeOutputView(AudioBufferList *bufferList) noexcept
{
    dsp::AudioBufferView view{};
    if (bufferList == nullptr || bufferList->mNumberBuffers == 0)
    {
        return view;
    }

    const UInt32 bufCount = bufferList->mNumberBuffers;
    if (bufCount == 1)
    {
        AudioBuffer &buf = bufferList->mBuffers[0];
        if (buf.mData == nullptr || buf.mNumberChannels == 0)
        {
            return view;
        }
        const size_t ch = std::min<size_t>(buf.mNumberChannels, dsp::AudioBufferView::kMaxChannels);
        auto *base = static_cast<float*>(buf.mData);
        view.channelCount = ch;
        view.stride = buf.mNumberChannels;
        view.frameCount = buf.mDataByteSize / (sizeof(float) * buf.mNumberChannels);
        for (size_t c = 0; c < ch; ++c)
        {
            view.writePtrs[c] = base + c;
        }
    }
    else
    {
        const size_t ch = std::min<size_t>(bufCount, dsp::AudioBufferView::kMaxChannels);
        view.channelCount = ch;
        view.stride = 1;
        size_t minFrames = 0;
        bool hasAny = false;
        for (size_t c = 0; c < ch; ++c)
        {
            AudioBuffer &buf = bufferList->mBuffers[static_cast<UInt32>(c)];
            if (buf.mData != nullptr)
            {
                view.writePtrs[c] = static_cast<float*>(buf.mData);
                const size_t bufFrames = buf.mDataByteSize / sizeof(float);
                minFrames = hasAny ? std::min(minFrames, bufFrames) : bufFrames;
                hasAny = true;
            }
        }
        view.frameCount = minFrames;
    }
    return view;
}

bool isDeviceAlive(AudioDeviceID deviceId)
{
    const AudioObjectPropertyAddress address = {
        kAudioDevicePropertyDeviceIsAlive,
        kAudioObjectPropertyScopeGlobal,
        kAudioObjectPropertyElementMain
    };
    if (!AudioObjectHasProperty(deviceId, &address))
    {
        return true;
    }

    UInt32 alive = 0;
    UInt32 dataSize = sizeof(alive);
    if (AudioObjectGetPropertyData(deviceId, &address, 0, nullptr, &dataSize, &alive) != noErr)
    {
        return false;
    }
    return alive != 0;
}

} // namespace

struct MacOSProcessTap::RecoveryState
{
    dispatch_queue_t queue = nullptr;
    AudioObjectPropertyListenerBlock listenerBlock = nil;
    std::vector<AudioObjectPropertyAddress> targetAddresses;
    std::vector<AudioObjectPropertyAddress> aggregateAddresses;
};

MacOSProcessTap::MacOSProcessTap(
    AudioObjectID processObjectId,
    AudioDeviceID targetDeviceId,
    std::string targetDeviceUid
)
  : m_processObjectId(processObjectId),
    m_targetDeviceId(targetDeviceId),
    m_targetDeviceUid(std::move(targetDeviceUid)),
    m_recovery(std::make_unique<RecoveryState>())
{
    m_recovery->queue = dispatch_queue_create("com.vmx.macos.tap-recovery", DISPATCH_QUEUE_SERIAL);
    m_recovery->listenerBlock = ^(UInt32 numberAddresses, const AudioObjectPropertyAddress *addresses)
    {
        (void)numberAddresses;
        (void)addresses;
        if (m_bDestroyed.load(std::memory_order_acquire))
        {
            return;
        }
        try
        {
            handleDeviceConfigurationChange();
        }
        catch (const std::exception &e)
        {
            logMessage(LogLevel::Info, "MacOSProcessTap",
                "Unexpected exception in device configuration change handler for process " +
                std::to_string(m_processObjectId) + ": " + e.what());
        }
        catch (...)
        {
            logMessage(LogLevel::Info, "MacOSProcessTap",
                "Unexpected unknown exception in device configuration change handler for process " +
                std::to_string(m_processObjectId));
        }
    };
}

std::unique_ptr<MacOSProcessTap>
MacOSProcessTap::create(
    AudioObjectID processObjectId,
    AudioDeviceID targetDeviceId,
    const std::string &targetDeviceUid
)
{
    auto tap = std::unique_ptr<MacOSProcessTap>(
        new MacOSProcessTap(processObjectId, targetDeviceId, targetDeviceUid)
    );
    {
        std::lock_guard<std::mutex> lock(tap->m_lifecycleMutex);
        // Start in CATapUnmuted passive monitoring mode so the tapped application
        // is never silenced if macOS TCC audio capture permission has not been
        // granted yet. Once non-zero audio is observed from the tap, volume/mute
        // changes will seamlessly switch the tap to CATapMutedWhenTapped.
        if (!tap->startLocked(/*bMuteWhenTapped=*/false))
        {
            return nullptr;
        }
    }
    tap->registerTargetListeners();
    return tap;
}

MacOSProcessTap::~MacOSProcessTap()
{
    m_bDestroyed.store(true, std::memory_order_release);
    unregisterTargetListeners();

    if (m_recovery && m_recovery->queue != nullptr)
    {
        dispatch_sync(m_recovery->queue, ^{});
    }

    {
        std::lock_guard<std::mutex> lock(m_lifecycleMutex);
        stopLocked();
    }

    if (m_recovery && m_recovery->queue != nullptr)
    {
        dispatch_sync(m_recovery->queue, ^{});
    }
}

void
MacOSProcessTap::registerTargetListeners()
{
    if (!m_recovery || m_recovery->queue == nullptr || m_recovery->listenerBlock == nil ||
        m_targetDeviceId == kAudioObjectUnknown)
    {
        return;
    }

    const AudioObjectPropertyAddress addresses[] = {
        { kAudioDevicePropertyNominalSampleRate,   kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain },
        { kAudioDevicePropertyStreamConfiguration, kAudioObjectPropertyScopeInput,  kAudioObjectPropertyElementMain },
        { kAudioDevicePropertyStreamConfiguration, kAudioObjectPropertyScopeOutput, kAudioObjectPropertyElementMain },
        { kAudioDevicePropertyDeviceIsAlive,       kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain },
    };

    for (const auto &address : addresses)
    {
        if (AudioObjectHasProperty(m_targetDeviceId, &address))
        {
            const OSStatus status = AudioObjectAddPropertyListenerBlock(
                m_targetDeviceId, &address, m_recovery->queue, m_recovery->listenerBlock);
            if (status == noErr)
            {
                m_recovery->targetAddresses.push_back(address);
            }
            else
            {
                logMessage(LogLevel::Info, "MacOSProcessTap",
                    "Failed to register target device listener (selector " +
                    std::to_string(address.mSelector) + ") for process " +
                    std::to_string(m_processObjectId) + ": OSStatus " + std::to_string(status));
            }
        }
    }
}

void
MacOSProcessTap::unregisterTargetListeners()
{
    if (!m_recovery || m_recovery->queue == nullptr || m_recovery->listenerBlock == nil)
    {
        return;
    }

    for (const auto &address : m_recovery->targetAddresses)
    {
        (void)AudioObjectRemovePropertyListenerBlock(
            m_targetDeviceId, &address, m_recovery->queue, m_recovery->listenerBlock);
    }
    m_recovery->targetAddresses.clear();
}

void
MacOSProcessTap::registerAggregateListenersLocked()
{
    if (!m_recovery || m_recovery->queue == nullptr || m_recovery->listenerBlock == nil ||
        m_aggregateDeviceId == kAudioObjectUnknown)
    {
        return;
    }

    const AudioObjectPropertyAddress addresses[] = {
        { kAudioDevicePropertyDeviceIsAlive,     kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain },
        { kAudioDevicePropertyNominalSampleRate, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain },
    };

    for (const auto &address : addresses)
    {
        if (AudioObjectHasProperty(m_aggregateDeviceId, &address))
        {
            const OSStatus status = AudioObjectAddPropertyListenerBlock(
                m_aggregateDeviceId, &address, m_recovery->queue, m_recovery->listenerBlock);
            if (status == noErr)
            {
                m_recovery->aggregateAddresses.push_back(address);
            }
            else
            {
                logMessage(LogLevel::Info, "MacOSProcessTap",
                    "Failed to register aggregate device listener (selector " +
                    std::to_string(address.mSelector) + ") for process " +
                    std::to_string(m_processObjectId) + ": OSStatus " + std::to_string(status));
            }
        }
    }
}

void
MacOSProcessTap::unregisterAggregateListenersLocked()
{
    if (!m_recovery || m_recovery->queue == nullptr || m_recovery->listenerBlock == nil ||
        m_aggregateDeviceId == kAudioObjectUnknown)
    {
        return;
    }

    for (const auto &address : m_recovery->aggregateAddresses)
    {
        (void)AudioObjectRemovePropertyListenerBlock(
            m_aggregateDeviceId, &address, m_recovery->queue, m_recovery->listenerBlock);
    }
    m_recovery->aggregateAddresses.clear();
}

void
MacOSProcessTap::handleDeviceConfigurationChange()
{
    std::lock_guard<std::mutex> lock(m_lifecycleMutex);
    if (m_bDestroyed.load(std::memory_order_acquire))
    {
        return;
    }

    if (!isDeviceAlive(m_targetDeviceId))
    {
        logMessage(LogLevel::Info, "MacOSProcessTap", "Target output device went offline; stopping tap for process " + std::to_string(m_processObjectId));
        stopLocked();
        return;
    }

    logMessage(LogLevel::Debug, "MacOSProcessTap", "Restarting process tap after device configuration change for process " + std::to_string(m_processObjectId));
    const bool wantInterception =
        m_bAudioObserved.load(std::memory_order_relaxed) && needsInterception();

    stopLocked();

    if (wantInterception)
    {
        m_currentGain = m_bMuted.load(std::memory_order_relaxed)
            ? 0.0f
            : m_targetVolume.load(std::memory_order_relaxed);
        m_bPassthroughActive.store(true, std::memory_order_relaxed);
        if (startLocked(/*bMuteWhenTapped=*/true))
        {
            m_bInterceptionEnabled = true;
            return;
        }
        logMessage(LogLevel::Info, "MacOSProcessTap",
            "Failed to restart process tap in interception mode for process " +
            std::to_string(m_processObjectId) + "; falling back to passive monitoring");
        m_bPassthroughActive.store(false, std::memory_order_relaxed);
        m_bInterceptionEnabled = false;
    }
    else
    {
        m_currentGain = 1.0f;
        m_bPassthroughActive.store(false, std::memory_order_relaxed);
        m_bInterceptionEnabled = false;
    }

    if (!startLocked(/*bMuteWhenTapped=*/false))
    {
        logMessage(LogLevel::Info, "MacOSProcessTap",
            "Failed to restart process tap in passive mode after device change for process " +
            std::to_string(m_processObjectId) + "; per-app tap is now inactive");
    }
}

void
MacOSProcessTap::setVolume(float volume)
{
    m_targetVolume.store(std::clamp(volume, 0.0f, 1.0f), std::memory_order_relaxed);
    updateInterceptionMode();
}

void
MacOSProcessTap::setMute(bool bMuted)
{
    m_bMuted.store(bMuted, std::memory_order_relaxed);
    updateInterceptionMode();
}

float
MacOSProcessTap::consumePeak()
{
    updateInterceptionMode();
    return std::clamp(m_peakAccumulator.exchange(0.0f, std::memory_order_relaxed), 0.0f, 1.0f);
}

bool
MacOSProcessTap::needsInterception() const
{
    return m_bMuted.load(std::memory_order_relaxed) ||
           m_targetVolume.load(std::memory_order_relaxed) < 0.999f;
}

void
MacOSProcessTap::updateInterceptionMode()
{
    const bool wantInterception =
        m_bAudioObserved.load(std::memory_order_relaxed) && needsInterception();
    if (wantInterception == m_bPassthroughActive.load(std::memory_order_relaxed))
    {
        return;
    }

    std::lock_guard<std::mutex> lock(m_lifecycleMutex);
    if (!m_bStarted)
    {
        return;
    }

    const bool wantInterceptionLocked =
        m_bAudioObserved.load(std::memory_order_relaxed) && needsInterception();
    if (wantInterceptionLocked == m_bInterceptionEnabled)
    {
        return;
    }

    stopLocked();

    if (wantInterceptionLocked)
    {
        m_currentGain = m_bMuted.load(std::memory_order_relaxed)
            ? 0.0f
            : m_targetVolume.load(std::memory_order_relaxed);
        m_bPassthroughActive.store(true, std::memory_order_relaxed);

        if (startLocked(/*bMuteWhenTapped=*/true))
        {
            m_bInterceptionEnabled = true;
        }
        else
        {
            logMessage(LogLevel::Info, "MacOSProcessTap",
                "Failed to switch process tap to interception mode for process " +
                std::to_string(m_processObjectId) + "; falling back to passive monitoring (volume/mute changes will not affect audio)");
            m_bPassthroughActive.store(false, std::memory_order_relaxed);
            if (!startLocked(/*bMuteWhenTapped=*/false))
            {
                logMessage(LogLevel::Info, "MacOSProcessTap",
                    "Failed to restore passive process tap for process " +
                    std::to_string(m_processObjectId) + "; per-app tap is now inactive");
            }
        }
    }
    else
    {
        m_currentGain = 1.0f;
        m_bPassthroughActive.store(false, std::memory_order_relaxed);
        m_bInterceptionEnabled = false;
        if (!startLocked(/*bMuteWhenTapped=*/false))
        {
            logMessage(LogLevel::Info, "MacOSProcessTap",
                "Failed to restart process tap in passive mode for process " +
                std::to_string(m_processObjectId) + "; per-app tap is now inactive");
        }
    }
}

bool
MacOSProcessTap::startLocked(bool bMuteWhenTapped)
{
    if (@available(macOS 14.2, *))
    {
        @autoreleasepool
        {
            if (m_targetDeviceUid.empty() || m_processObjectId == kAudioObjectUnknown)
            {
                logMessage(LogLevel::Info, "MacOSProcessTap",
                    "Cannot start process tap: invalid target device UID or process object ID");
                return false;
            }

            NSString *nsDeviceUid = [NSString stringWithUTF8String:m_targetDeviceUid.c_str()];
            if (nsDeviceUid == nil)
            {
                logMessage(LogLevel::Info, "MacOSProcessTap",
                    "Cannot start process tap for process " + std::to_string(m_processObjectId) +
                    ": target device UID is not valid UTF-8");
                return false;
            }

            CATapDescription *tapDescription = [[CATapDescription alloc]
                initStereoMixdownOfProcesses:@[ @(m_processObjectId) ]];
            if (tapDescription == nil)
            {
                logMessage(LogLevel::Info, "MacOSProcessTap",
                    "Cannot start process tap for process " + std::to_string(m_processObjectId) +
                    ": failed to create CATapDescription");
                return false;
            }

            NSUUID *tapUuid = [NSUUID UUID];
            tapDescription.UUID = tapUuid;
            tapDescription.name = [NSString stringWithFormat:@"vmx-tap-%u", static_cast<unsigned int>(m_processObjectId)];
            tapDescription.privateTap = YES;
            tapDescription.muteBehavior = bMuteWhenTapped ? CATapMutedWhenTapped : CATapUnmuted;

            AudioObjectID createdTapId = kAudioObjectUnknown;
            OSStatus status = AudioHardwareCreateProcessTap(tapDescription, &createdTapId);
            if (status != noErr || createdTapId == kAudioObjectUnknown)
            {
                logMessage(LogLevel::Warning, "MacOSProcessTap",
                    "AudioHardwareCreateProcessTap failed for process " + std::to_string(m_processObjectId) +
                    " with OSStatus " + std::to_string(status) +
                    " (per-app audio capture permission or capability may be unavailable)");
                return false;
            }
            m_tapId = createdTapId;

            AudioStreamBasicDescription tapAsbd{};
            if (getStreamFormat(m_tapId, kAudioTapPropertyFormat, kAudioObjectPropertyScopeGlobal, tapAsbd) &&
                !isFloat32LinearPcm(tapAsbd))
            {
                logMessage(LogLevel::Warning, "MacOSProcessTap", "Tap stream format is not 32-bit float LinearPCM; aborting tap startup");
                stopLocked();
                return false;
            }

            NSString *nsTapUid = tapUuid.UUIDString;
            {
                const AudioObjectPropertyAddress uidAddr = {
                    kAudioTapPropertyUID,
                    kAudioObjectPropertyScopeGlobal,
                    kAudioObjectPropertyElementMain
                };
                CFStringRef cfTapUid = nullptr;
                UInt32 uidSize = sizeof(cfTapUid);
                if (AudioObjectGetPropertyData(m_tapId, &uidAddr, 0, nullptr, &uidSize, &cfTapUid) == noErr && cfTapUid != nullptr)
                {
                    nsTapUid = CFBridgingRelease(cfTapUid);
                }
            }

            // If the target hardware device also exposes input buffers (e.g. a
            // combined USB interface), its input buffers precede the tap's
            // input buffers inside the aggregate device's inInputData list.
            m_tapInputBufferOffset = getInputBufferCount(m_targetDeviceId);

            NSString *nsAggUid = [NSString stringWithFormat:@"%s%@",
                kAggregateUidPrefix, [NSUUID UUID].UUIDString];
            NSString *nsAggName = [NSString stringWithFormat:@"vmx-tap-agg-%u",
                static_cast<unsigned int>(m_processObjectId)];

            NSDictionary *subDeviceDict = @{
                @(kAudioSubDeviceUIDKey): nsDeviceUid,
            };
            NSDictionary *subTapDict = @{
                @(kAudioSubTapUIDKey): nsTapUid,
                @(kAudioSubTapDriftCompensationKey): @YES,
            };
            NSDictionary *aggregateDesc = @{
                @(kAudioAggregateDeviceNameKey): nsAggName,
                @(kAudioAggregateDeviceUIDKey): nsAggUid,
                @(kAudioAggregateDeviceSubDeviceListKey): @[ subDeviceDict ],
                @(kAudioAggregateDeviceMainSubDeviceKey): nsDeviceUid,
                @(kAudioAggregateDeviceClockDeviceKey): nsDeviceUid,
                @(kAudioAggregateDeviceTapListKey): @[ subTapDict ],
                @(kAudioAggregateDeviceIsPrivateKey): @YES,
                @(kAudioAggregateDeviceTapAutoStartKey): @YES,
            };

            AudioDeviceID createdAggId = kAudioObjectUnknown;
            status = AudioHardwareCreateAggregateDevice(
                (__bridge CFDictionaryRef)aggregateDesc,
                &createdAggId
            );
            if (status != noErr || createdAggId == kAudioObjectUnknown)
            {
                logMessage(LogLevel::Error, "MacOSProcessTap", "AudioHardwareCreateAggregateDevice failed with OSStatus " + std::to_string(status));
                stopLocked();
                return false;
            }
            m_aggregateDeviceId = createdAggId;

            AudioStreamBasicDescription outputAsbd{};
            if (getStreamFormat(m_aggregateDeviceId, kAudioDevicePropertyStreamFormat, kAudioObjectPropertyScopeOutput, outputAsbd) &&
                !isFloat32LinearPcm(outputAsbd))
            {
                logMessage(LogLevel::Warning, "MacOSProcessTap", "Aggregate output stream format is not 32-bit float LinearPCM; aborting tap startup");
                stopLocked();
                return false;
            }

            status = AudioDeviceCreateIOProcID(
                m_aggregateDeviceId,
                &MacOSProcessTap::ioProc,
                this,
                &m_ioProcId
            );
            if (status != noErr || m_ioProcId == nullptr)
            {
                logMessage(LogLevel::Error, "MacOSProcessTap", "AudioDeviceCreateIOProcID failed with OSStatus " + std::to_string(status));
                stopLocked();
                return false;
            }

            status = AudioDeviceStart(m_aggregateDeviceId, m_ioProcId);
            if (status != noErr)
            {
                logMessage(LogLevel::Error, "MacOSProcessTap", "AudioDeviceStart failed with OSStatus " + std::to_string(status));
                stopLocked();
                return false;
            }

            m_bStarted = true;
            registerAggregateListenersLocked();
            return true;
        }
    }
    else
    {
        (void)bMuteWhenTapped;
        logMessage(LogLevel::Info, "MacOSProcessTap", "CoreAudio process taps require macOS 14.2 or later");
        return false;
    }
}

void
MacOSProcessTap::stopLocked()
{
    unregisterAggregateListenersLocked();

    if (m_bStarted && m_aggregateDeviceId != kAudioObjectUnknown && m_ioProcId != nullptr)
    {
        (void)AudioDeviceStop(m_aggregateDeviceId, m_ioProcId);
        m_bStarted = false;
    }

    if (m_aggregateDeviceId != kAudioObjectUnknown && m_ioProcId != nullptr)
    {
        (void)AudioDeviceDestroyIOProcID(m_aggregateDeviceId, m_ioProcId);
        m_ioProcId = nullptr;
    }

    if (m_aggregateDeviceId != kAudioObjectUnknown)
    {
        (void)AudioHardwareDestroyAggregateDevice(m_aggregateDeviceId);
        m_aggregateDeviceId = kAudioObjectUnknown;
    }

    if (m_tapId != kAudioObjectUnknown)
    {
        if (@available(macOS 14.2, *))
        {
            (void)AudioHardwareDestroyProcessTap(m_tapId);
        }
        m_tapId = kAudioObjectUnknown;
    }
}

OSStatus
MacOSProcessTap::processAudio(
    const AudioBufferList *inInputData,
    AudioBufferList *outOutputData
) noexcept
{
    zeroOutputBuffers(outOutputData);

    if (inInputData == nullptr || inInputData->mNumberBuffers == 0)
    {
        return noErr;
    }

    const UInt32 inOffset = (m_tapInputBufferOffset < inInputData->mNumberBuffers)
        ? m_tapInputBufferOffset
        : 0;
    const dsp::AudioBufferView inView = makeInputView(inInputData, inOffset);

    // In passive CATapUnmuted mode, only measure peak levels and verify that
    // non-zero audio is arriving (confirming TCC authorization); leave
    // outOutputData silent so the tapped app is neither silenced nor doubled.
    if (!m_bPassthroughActive.load(std::memory_order_relaxed))
    {
        const float rawPeak = dsp::measurePeak(inView);
        if (rawPeak > 0.0f)
        {
            m_bAudioObserved.store(true, std::memory_order_relaxed);
            updateAtomicMax(m_peakAccumulator, rawPeak);
        }
        return noErr;
    }

    const dsp::AudioBufferView outView = makeOutputView(outOutputData);
    if (outView.channelCount == 0 || outView.frameCount == 0)
    {
        return noErr;
    }

    const float targetGain = m_bMuted.load(std::memory_order_relaxed)
        ? 0.0f
        : m_targetVolume.load(std::memory_order_relaxed);
    const float blockPeak = dsp::applyRampedGain(inView, outView, m_currentGain, targetGain);

    if (blockPeak > 0.0f)
    {
        updateAtomicMax(m_peakAccumulator, blockPeak);
    }

    return noErr;
}

OSStatus
MacOSProcessTap::ioProc(
    AudioDeviceID inDevice,
    const AudioTimeStamp *inNow,
    const AudioBufferList *inInputData,
    const AudioTimeStamp *inInputTime,
    AudioBufferList *outOutputData,
    const AudioTimeStamp *inOutputTime,
    void *inClientData
) noexcept
{
    (void)inDevice;
    (void)inNow;
    (void)inInputTime;
    (void)inOutputTime;

    if (inClientData == nullptr)
    {
        zeroOutputBuffers(outOutputData);
        return noErr;
    }

    return static_cast<MacOSProcessTap*>(inClientData)->processAudio(inInputData, outOutputData);
}

} // namespace vmx
