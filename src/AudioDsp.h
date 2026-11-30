#pragma once

/* ==== Standard Library Includes ========================================== */
#include <algorithm>
#include <cmath>
#include <cstddef>

namespace vmx
{
namespace dsp
{

constexpr float kDefaultGainRampStep = 1.0f / 128.0f;

inline float
stepGain(
    float currentGain,
    float targetGain,
    float rampStep = kDefaultGainRampStep
) noexcept
{
    const float diff = targetGain - currentGain;
    if (std::fabs(diff) <= rampStep)
    {
        return targetGain;
    }
    return currentGain + ((diff > 0.0f) ? rampStep : -rampStep);
}

struct AudioBufferView
{
    static constexpr size_t kMaxChannels = 32;

    const float *readPtrs[kMaxChannels] = {};
    float *writePtrs[kMaxChannels] = {};
    size_t channelCount = 0;
    size_t frameCount = 0;
    size_t stride = 1; // 1 for planar, channelCount for interleaved
};

inline float
measurePeak(const AudioBufferView &in) noexcept
{
    float peak = 0.0f;
    for (size_t c = 0; c < in.channelCount; ++c)
    {
        const float *src = in.readPtrs[c];
        if (src == nullptr)
        {
            continue;
        }
        for (size_t f = 0; f < in.frameCount; ++f)
        {
            const float absSample = std::fabs(src[f * in.stride]);
            if (absSample > peak)
            {
                peak = absSample;
            }
        }
    }
    return peak;
}

inline float
applyRampedGain(
    const AudioBufferView &in,
    const AudioBufferView &out,
    float &currentGain,
    float targetGain,
    float rampStep = kDefaultGainRampStep
) noexcept
{
    const size_t frames = std::min(in.frameCount, out.frameCount);
    const size_t copyCh = std::min(in.channelCount, out.channelCount);
    float gain = currentGain;
    float blockPeak = 0.0f;

    for (size_t f = 0; f < frames; ++f)
    {
        gain = stepGain(gain, targetGain, rampStep);

        for (size_t c = 0; c < copyCh; ++c)
        {
            const float *src = in.readPtrs[c];
            float *dst = out.writePtrs[c];
            if (src != nullptr && dst != nullptr)
            {
                const float sample = src[f * in.stride] * gain;
                dst[f * out.stride] = sample;
                const float absSample = std::fabs(sample);
                if (absSample > blockPeak)
                {
                    blockPeak = absSample;
                }
            }
        }

        if (in.channelCount == 1 && out.channelCount >= 2 &&
            out.writePtrs[0] != nullptr && out.writePtrs[1] != nullptr)
        {
            out.writePtrs[1][f * out.stride] = out.writePtrs[0][f * out.stride];
        }
    }

    currentGain = gain;
    return blockPeak;
}

} // namespace dsp
} // namespace vmx
