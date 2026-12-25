/**
 * @file AudioBufferView.h
 * @brief Portable adapter constructing AudioBufferView descriptors from raw audio buffer lists.
 * @ingroup internal_core
 */

#pragma once

/* ==== Application Includes =============================================== */
#include "AudioDsp.h"

/* ==== Standard Library Includes ========================================== */
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>

namespace vmx::dsp
{

/**
 * @brief Platform-independent description of one audio buffer (matching CoreAudio `AudioBuffer`).
 * @ingroup internal_core
 */
struct AudioBufferDescriptor
{
    uint32_t channelCount = 0;
    uint32_t dataByteSize = 0;
    void *data = nullptr;
};

namespace detail
{

/**
 * @brief Builds an AudioBufferView from @p bufferCount buffers starting at @p offset.
 *
 * When a single buffer remains after @p offset, it is treated as interleaved float32 PCM;
 * when multiple buffers remain, they are treated as planar float32 PCM (one buffer per channel).
 * Guarantees `channelCount <= AudioBufferView::kMaxChannels` and that
 * `frameCount * stride * sizeof(float)` never exceeds any active buffer's `dataByteSize`.
 */
template <bool IsOutput, typename GetBufferFn>
AudioBufferView buildAudioBufferView(
    size_t bufferCount,
    size_t offset,
    GetBufferFn &&getBuffer
) noexcept
{
    AudioBufferView view{};
    if (offset >= bufferCount)
    {
        return view;
    }

    const size_t bufCount = bufferCount - offset;
    if (bufCount == 1)
    {
        const AudioBufferDescriptor buf = getBuffer(offset);
        if (buf.data == nullptr || buf.channelCount == 0)
        {
            return view;
        }
        const size_t rawChannels = static_cast<size_t>(buf.channelCount);
        if (rawChannels > std::numeric_limits<size_t>::max() / sizeof(float))
        {
            return view;
        }
        const size_t ch = std::min(rawChannels, AudioBufferView::kMaxChannels);
        const size_t frameCount = static_cast<size_t>(buf.dataByteSize) / (sizeof(float) * rawChannels);
        view.channelCount = ch;
        view.stride = rawChannels;
        view.frameCount = frameCount;
        if (frameCount == 0)
        {
            return view;
        }
        for (size_t c = 0; c < ch; ++c)
        {
            if constexpr (IsOutput)
            {
                view.writePtrs[c] = static_cast<float *>(buf.data) + c;
            }
            else
            {
                view.readPtrs[c] = static_cast<const float *>(buf.data) + c;
            }
        }
    }
    else
    {
        const size_t ch = std::min(bufCount, AudioBufferView::kMaxChannels);
        view.channelCount = ch;
        view.stride = 1;
        size_t minFrames = 0;
        bool hasAny = false;
        for (size_t c = 0; c < ch; ++c)
        {
            const AudioBufferDescriptor buf = getBuffer(offset + c);
            if (buf.data != nullptr)
            {
                if constexpr (IsOutput)
                {
                    view.writePtrs[c] = static_cast<float *>(buf.data);
                }
                else
                {
                    view.readPtrs[c] = static_cast<const float *>(buf.data);
                }
                const size_t bufFrames = static_cast<size_t>(buf.dataByteSize) / sizeof(float);
                minFrames = hasAny ? std::min(minFrames, bufFrames) : bufFrames;
                hasAny = true;
            }
        }
        view.frameCount = minFrames;
    }
    return view;
}

} // namespace detail

/**
 * @brief Builds a read-only AudioBufferView from @p buffers starting at @p offset.
 * @ingroup internal_core
 */
inline AudioBufferView makeInputView(
    const AudioBufferDescriptor *buffers,
    size_t bufferCount,
    size_t offset = 0
) noexcept
{
    if (buffers == nullptr)
    {
        return AudioBufferView{};
    }
    return detail::buildAudioBufferView<false>(
        bufferCount,
        offset,
        [buffers](size_t idx) noexcept { return buffers[idx]; }
    );
}

/**
 * @brief Builds a writable AudioBufferView from @p buffers.
 * @ingroup internal_core
 */
inline AudioBufferView makeOutputView(
    const AudioBufferDescriptor *buffers,
    size_t bufferCount
) noexcept
{
    if (buffers == nullptr)
    {
        return AudioBufferView{};
    }
    return detail::buildAudioBufferView<true>(
        bufferCount,
        0,
        [buffers](size_t idx) noexcept { return buffers[idx]; }
    );
}

} // namespace vmx::dsp
