/**
 * @file AudioDsp.h
 * @brief Real-time-safe float32 audio gain ramping and peak metering primitives.
 * @ingroup internal_core
 */

#pragma once

/* ==== Standard Library Includes ========================================== */
#include <algorithm>
#include <cmath>
#include <cstddef>

namespace vmx
{

/**
 * @brief Allocation-free, `noexcept` DSP helpers executed on real-time audio threads.
 * @ingroup internal_core
 *
 * Extracted from `MacOSProcessTap` under the Humble Object pattern so real-time gain
 * ramping, planar/interleaved layout bridging, and mono-to-stereo upmix are unit-tested
 * deterministically across Linux, macOS, and Windows.
 *
 * @see @ref macos_architecture
 * @see @ref testing_and_ci
 */
namespace dsp
{

/** @brief Default per-frame linear gain step (128 frames for a full 0.0 -> 1.0 ramp, ~2.7ms at 48 kHz). */
constexpr float kDefaultGainRampStep = 1.0f / 128.0f;

/**
 * @brief Advances @p currentGain toward @p targetGain by at most @p rampStep.
 *
 * Snaps cleanly to @p targetGain when within @p rampStep to avoid overshoot or oscillation.
 */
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

/**
 * @brief Non-owning descriptor for planar or interleaved float32 PCM audio buffers.
 * @ingroup internal_core
 */
struct AudioBufferView
{
    static constexpr size_t kMaxChannels = 32; ///< Upper bound on supported channel pointers.

    const float *readPtrs[kMaxChannels] = {};  ///< Per-channel read pointers (for input views).
    float *writePtrs[kMaxChannels] = {};       ///< Per-channel write pointers (for output views).
    size_t channelCount = 0;                   ///< Number of active channels in the view.
    size_t frameCount = 0;                     ///< Number of audio frames in the buffer.
    size_t stride = 1;                         ///< Sample stride between frames (`1` for planar, `channelCount` for interleaved).
};

/**
 * @brief Computes the maximum absolute sample amplitude across all channels and frames in @p in.
 * @return Peak amplitude (`0.0f` if empty or silent).
 */
inline float
measurePeak(const AudioBufferView &in) noexcept
{
    const size_t channels = std::min(in.channelCount, AudioBufferView::kMaxChannels);
    float peak = 0.0f;
    for (size_t c = 0; c < channels; ++c)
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

/**
 * @brief Copies audio from @p in to @p out while smoothly ramping gain to prevent clicks/pops.
 *
 * Supports arbitrary combinations of planar and interleaved layouts. When @p in is mono
 * (`channelCount == 1`) and @p out has at least two channels, channel 0 is duplicated to
 * channel 1 (mono-to-stereo upmix).
 *
 * @param in          Input buffer view.
 * @param out         Output buffer view.
 * @param currentGain In/out gain state updated per frame across successive blocks.
 * @param targetGain  Desired linear gain (e.g. `0.0f` when muted).
 * @param rampStep    Maximum linear gain delta per audio frame.
 * @return Peak absolute post-gain amplitude observed across the processed block.
 */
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
    const size_t inChannels = std::min(in.channelCount, AudioBufferView::kMaxChannels);
    const size_t outChannels = std::min(out.channelCount, AudioBufferView::kMaxChannels);
    const size_t copyCh = std::min(inChannels, outChannels);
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

        if (inChannels == 1 && outChannels >= 2 &&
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
