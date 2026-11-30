/* ==== Application Includes =============================================== */
#include "MacOSProcessTap.h"

/* ==== Standard Library Includes ========================================== */
#include <algorithm>
#include <cmath>
#include <cstring>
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

constexpr float kGainRampStep = 1.0f / 128.0f;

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

float measureRawPeak(const AudioBufferList *inInputData, UInt32 inOffset) noexcept
{
    float peak = 0.0f;
    for (UInt32 b = inOffset; b < inInputData->mNumberBuffers; ++b)
    {
        const AudioBuffer &inBuf = inInputData->mBuffers[b];
        if (inBuf.mData == nullptr || inBuf.mDataByteSize < sizeof(float))
        {
            continue;
        }
        const auto *src = static_cast<const float*>(inBuf.mData);
        const UInt32 sampleCount = inBuf.mDataByteSize / sizeof(float);
        for (UInt32 i = 0; i < sampleCount; ++i)
        {
            const float absSample = std::fabs(src[i]);
            if (absSample > peak)
            {
                peak = absSample;
            }
        }
    }
    return peak;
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
        catch (...)
        {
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
            if (AudioObjectAddPropertyListenerBlock(
                    m_targetDeviceId, &address, m_recovery->queue, m_recovery->listenerBlock) == noErr)
            {
                m_recovery->targetAddresses.push_back(address);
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
            if (AudioObjectAddPropertyListenerBlock(
                    m_aggregateDeviceId, &address, m_recovery->queue, m_recovery->listenerBlock) == noErr)
            {
                m_recovery->aggregateAddresses.push_back(address);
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
        stopLocked();
        return;
    }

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
        m_bPassthroughActive.store(false, std::memory_order_relaxed);
        m_bInterceptionEnabled = false;
    }
    else
    {
        m_currentGain = 1.0f;
        m_bPassthroughActive.store(false, std::memory_order_relaxed);
        m_bInterceptionEnabled = false;
    }

    (void)startLocked(/*bMuteWhenTapped=*/false);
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
            m_bPassthroughActive.store(false, std::memory_order_relaxed);
            (void)startLocked(/*bMuteWhenTapped=*/false);
        }
    }
    else
    {
        m_currentGain = 1.0f;
        m_bPassthroughActive.store(false, std::memory_order_relaxed);
        m_bInterceptionEnabled = false;
        (void)startLocked(/*bMuteWhenTapped=*/false);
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
                return false;
            }

            NSString *nsDeviceUid = [NSString stringWithUTF8String:m_targetDeviceUid.c_str()];
            if (nsDeviceUid == nil)
            {
                return false;
            }

            CATapDescription *tapDescription = [[CATapDescription alloc]
                initStereoMixdownOfProcesses:@[ @(m_processObjectId) ]];
            if (tapDescription == nil)
            {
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
                return false;
            }
            m_tapId = createdTapId;

            AudioStreamBasicDescription tapAsbd{};
            if (getStreamFormat(m_tapId, kAudioTapPropertyFormat, kAudioObjectPropertyScopeGlobal, tapAsbd) &&
                !isFloat32LinearPcm(tapAsbd))
            {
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
                stopLocked();
                return false;
            }
            m_aggregateDeviceId = createdAggId;

            AudioStreamBasicDescription outputAsbd{};
            if (getStreamFormat(m_aggregateDeviceId, kAudioDevicePropertyStreamFormat, kAudioObjectPropertyScopeOutput, outputAsbd) &&
                !isFloat32LinearPcm(outputAsbd))
            {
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
                stopLocked();
                return false;
            }

            status = AudioDeviceStart(m_aggregateDeviceId, m_ioProcId);
            if (status != noErr)
            {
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

    // In passive CATapUnmuted mode, only measure peak levels and verify that
    // non-zero audio is arriving (confirming TCC authorization); leave
    // outOutputData silent so the tapped app is neither silenced nor doubled.
    if (!m_bPassthroughActive.load(std::memory_order_relaxed))
    {
        const float rawPeak = measureRawPeak(inInputData, inOffset);
        if (rawPeak > 0.0f)
        {
            m_bAudioObserved.store(true, std::memory_order_relaxed);
            updateAtomicMax(m_peakAccumulator, rawPeak);
        }
        return noErr;
    }

    if (outOutputData == nullptr || outOutputData->mNumberBuffers == 0)
    {
        return noErr;
    }

    const UInt32 inBufCount = inInputData->mNumberBuffers - inOffset;
    const UInt32 outBufCount = outOutputData->mNumberBuffers;

    const float targetGain = m_bMuted.load(std::memory_order_relaxed)
        ? 0.0f
        : m_targetVolume.load(std::memory_order_relaxed);
    float gain = m_currentGain;
    float blockPeak = 0.0f;

    const bool inInterleaved = (inBufCount == 1);
    const bool outInterleaved = (outBufCount == 1);

    if (inInterleaved && outInterleaved)
    {
        const AudioBuffer &inBuf = inInputData->mBuffers[inOffset];
        AudioBuffer &outBuf = outOutputData->mBuffers[0];
        if (inBuf.mData != nullptr && outBuf.mData != nullptr &&
            inBuf.mNumberChannels > 0 && outBuf.mNumberChannels > 0)
        {
            const UInt32 inCh = inBuf.mNumberChannels;
            const UInt32 outCh = outBuf.mNumberChannels;
            const UInt32 inFrames = inBuf.mDataByteSize / (sizeof(float) * inCh);
            const UInt32 outFrames = outBuf.mDataByteSize / (sizeof(float) * outCh);
            const UInt32 frames = std::min(inFrames, outFrames);

            const auto *src = static_cast<const float*>(inBuf.mData);
            auto *dst = static_cast<float*>(outBuf.mData);

            for (UInt32 f = 0; f < frames; ++f)
            {
                const float diff = targetGain - gain;
                if (std::fabs(diff) <= kGainRampStep)
                {
                    gain = targetGain;
                }
                else
                {
                    gain += (diff > 0.0f) ? kGainRampStep : -kGainRampStep;
                }

                const UInt32 copyCh = std::min(inCh, outCh);
                for (UInt32 c = 0; c < copyCh; ++c)
                {
                    const float sample = src[f * inCh + c] * gain;
                    dst[f * outCh + c] = sample;
                    const float absSample = std::fabs(sample);
                    if (absSample > blockPeak)
                    {
                        blockPeak = absSample;
                    }
                }
                if (inCh == 1 && outCh >= 2)
                {
                    dst[f * outCh + 1] = dst[f * outCh];
                }
            }
        }
    }
    else if (!inInterleaved && !outInterleaved)
    {
        const UInt32 copyCh = std::min(inBufCount, outBufCount);
        UInt32 frames = 0;
        if (copyCh > 0 && inInputData->mBuffers[inOffset].mData != nullptr && outOutputData->mBuffers[0].mData != nullptr)
        {
            const UInt32 inFrames = inInputData->mBuffers[inOffset].mDataByteSize / sizeof(float);
            const UInt32 outFrames = outOutputData->mBuffers[0].mDataByteSize / sizeof(float);
            frames = std::min(inFrames, outFrames);
        }

        for (UInt32 f = 0; f < frames; ++f)
        {
            const float diff = targetGain - gain;
            if (std::fabs(diff) <= kGainRampStep)
            {
                gain = targetGain;
            }
            else
            {
                gain += (diff > 0.0f) ? kGainRampStep : -kGainRampStep;
            }

            for (UInt32 c = 0; c < copyCh; ++c)
            {
                const AudioBuffer &inBuf = inInputData->mBuffers[inOffset + c];
                AudioBuffer &outBuf = outOutputData->mBuffers[c];
                if (inBuf.mData != nullptr && outBuf.mData != nullptr)
                {
                    const auto *src = static_cast<const float*>(inBuf.mData);
                    auto *dst = static_cast<float*>(outBuf.mData);
                    const float sample = src[f] * gain;
                    dst[f] = sample;
                    const float absSample = std::fabs(sample);
                    if (absSample > blockPeak)
                    {
                        blockPeak = absSample;
                    }
                }
            }
        }
    }
    else if (inInterleaved && !outInterleaved)
    {
        const AudioBuffer &inBuf = inInputData->mBuffers[inOffset];
        if (inBuf.mData != nullptr && inBuf.mNumberChannels > 0 && outOutputData->mBuffers[0].mData != nullptr)
        {
            const UInt32 inCh = inBuf.mNumberChannels;
            const UInt32 inFrames = inBuf.mDataByteSize / (sizeof(float) * inCh);
            const UInt32 outFrames = outOutputData->mBuffers[0].mDataByteSize / sizeof(float);
            const UInt32 frames = std::min(inFrames, outFrames);
            const UInt32 copyCh = std::min(inCh, outBufCount);
            const auto *src = static_cast<const float*>(inBuf.mData);

            for (UInt32 f = 0; f < frames; ++f)
            {
                const float diff = targetGain - gain;
                if (std::fabs(diff) <= kGainRampStep)
                {
                    gain = targetGain;
                }
                else
                {
                    gain += (diff > 0.0f) ? kGainRampStep : -kGainRampStep;
                }

                for (UInt32 c = 0; c < copyCh; ++c)
                {
                    AudioBuffer &outBuf = outOutputData->mBuffers[c];
                    if (outBuf.mData != nullptr)
                    {
                        const float sample = src[f * inCh + c] * gain;
                        static_cast<float*>(outBuf.mData)[f] = sample;
                        const float absSample = std::fabs(sample);
                        if (absSample > blockPeak)
                        {
                            blockPeak = absSample;
                        }
                    }
                }
                if (inCh == 1 && outBufCount >= 2 && outOutputData->mBuffers[1].mData != nullptr)
                {
                    static_cast<float*>(outOutputData->mBuffers[1].mData)[f] =
                        static_cast<float*>(outOutputData->mBuffers[0].mData)[f];
                }
            }
        }
    }
    else // !inInterleaved && outInterleaved
    {
        AudioBuffer &outBuf = outOutputData->mBuffers[0];
        if (outBuf.mData != nullptr && outBuf.mNumberChannels > 0 && inInputData->mBuffers[inOffset].mData != nullptr)
        {
            const UInt32 outCh = outBuf.mNumberChannels;
            const UInt32 inFrames = inInputData->mBuffers[inOffset].mDataByteSize / sizeof(float);
            const UInt32 outFrames = outBuf.mDataByteSize / (sizeof(float) * outCh);
            const UInt32 frames = std::min(inFrames, outFrames);
            const UInt32 copyCh = std::min(inBufCount, outCh);
            auto *dst = static_cast<float*>(outBuf.mData);

            for (UInt32 f = 0; f < frames; ++f)
            {
                const float diff = targetGain - gain;
                if (std::fabs(diff) <= kGainRampStep)
                {
                    gain = targetGain;
                }
                else
                {
                    gain += (diff > 0.0f) ? kGainRampStep : -kGainRampStep;
                }

                for (UInt32 c = 0; c < copyCh; ++c)
                {
                    const AudioBuffer &inBuf = inInputData->mBuffers[inOffset + c];
                    if (inBuf.mData != nullptr)
                    {
                        const float sample = static_cast<const float*>(inBuf.mData)[f] * gain;
                        dst[f * outCh + c] = sample;
                        const float absSample = std::fabs(sample);
                        if (absSample > blockPeak)
                        {
                            blockPeak = absSample;
                        }
                    }
                }
            }
        }
    }

    m_currentGain = gain;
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
