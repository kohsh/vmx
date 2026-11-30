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

namespace vmx
{

namespace
{

constexpr float kGainRampStep = 1.0f / 128.0f;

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

} // namespace

std::unique_ptr<MacOSProcessTap>
MacOSProcessTap::create(
    AudioObjectID processObjectId,
    AudioDeviceID targetDeviceId,
    const std::string &targetDeviceUid
)
{
    auto tap = std::unique_ptr<MacOSProcessTap>(new MacOSProcessTap());
    if (!tap->start(processObjectId, targetDeviceId, targetDeviceUid))
    {
        return nullptr;
    }
    return tap;
}

MacOSProcessTap::~MacOSProcessTap()
{
    stop();
}

void
MacOSProcessTap::setVolume(float volume)
{
    m_targetVolume.store(std::clamp(volume, 0.0f, 1.0f), std::memory_order_relaxed);
}

void
MacOSProcessTap::setMute(bool bMuted)
{
    m_bMuted.store(bMuted, std::memory_order_relaxed);
}

float
MacOSProcessTap::consumePeak()
{
    return std::clamp(m_peakAccumulator.exchange(0.0f, std::memory_order_relaxed), 0.0f, 1.0f);
}

bool
MacOSProcessTap::start(
    AudioObjectID processObjectId,
    AudioDeviceID targetDeviceId,
    const std::string &targetDeviceUid
)
{
    if (@available(macOS 14.2, *))
    {
        @autoreleasepool
        {
            if (targetDeviceUid.empty() || processObjectId == kAudioObjectUnknown)
            {
                return false;
            }

            NSString *nsDeviceUid = [NSString stringWithUTF8String:targetDeviceUid.c_str()];
            if (nsDeviceUid == nil)
            {
                return false;
            }

            // Create a private stereo mixdown tap of this process that mutes
            // the process's direct hardware path while our IOProc is running.
            CATapDescription *tapDescription = [[CATapDescription alloc]
                initStereoMixdownOfProcesses:@[ @(processObjectId) ]];
            if (tapDescription == nil)
            {
                return false;
            }

            NSUUID *tapUuid = [NSUUID UUID];
            tapDescription.UUID = tapUuid;
            tapDescription.name = [NSString stringWithFormat:@"vmx-tap-%u", static_cast<unsigned int>(processObjectId)];
            tapDescription.privateTap = YES;
            tapDescription.muteBehavior = CATapMutedWhenTapped;

            AudioObjectID createdTapId = kAudioObjectUnknown;
            OSStatus status = AudioHardwareCreateProcessTap(tapDescription, &createdTapId);
            if (status != noErr || createdTapId == kAudioObjectUnknown)
            {
                return false;
            }
            m_tapId = createdTapId;

            // Read the tap's authoritative UID string (falls back to UUID string)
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
            m_tapInputBufferOffset = getInputBufferCount(targetDeviceId);

            NSString *nsAggUid = [NSString stringWithFormat:@"%s%@",
                kAggregateUidPrefix, [NSUUID UUID].UUIDString];
            NSString *nsAggName = [NSString stringWithFormat:@"vmx-tap-agg-%u",
                static_cast<unsigned int>(processObjectId)];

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
                stop();
                return false;
            }
            m_aggregateDeviceId = createdAggId;

            status = AudioDeviceCreateIOProcID(
                m_aggregateDeviceId,
                &MacOSProcessTap::ioProc,
                this,
                &m_ioProcId
            );
            if (status != noErr || m_ioProcId == nullptr)
            {
                stop();
                return false;
            }

            status = AudioDeviceStart(m_aggregateDeviceId, m_ioProcId);
            if (status != noErr)
            {
                stop();
                return false;
            }

            m_bStarted = true;
            return true;
        }
    }
    else
    {
        (void)processObjectId;
        (void)targetDeviceId;
        (void)targetDeviceUid;
        return false;
    }
}

void
MacOSProcessTap::stop()
{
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

    if (inInputData == nullptr || outOutputData == nullptr ||
        inInputData->mNumberBuffers == 0 || outOutputData->mNumberBuffers == 0)
    {
        return noErr;
    }

    const UInt32 inOffset = (m_tapInputBufferOffset < inInputData->mNumberBuffers)
        ? m_tapInputBufferOffset
        : 0;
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
                // Duplicate mono tap into stereo output if needed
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
