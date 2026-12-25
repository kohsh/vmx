/**
 * @file CoreAudioBufferList.h
 * @brief Portable bounds-checked reader for CoreAudio AudioBufferList bytes and property arrays.
 * @ingroup internal_core
 */

#pragma once

/* ==== Standard Library Includes ========================================== */
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <optional>

namespace vmx::macos::detail
{

/**
 * @brief Portable layout matching CoreAudio's `AudioBuffer`.
 * @ingroup internal_core
 */
struct PortableAudioBuffer
{
    uint32_t mNumberChannels = 0;
    uint32_t mDataByteSize = 0;
    uintptr_t mData = 0;
};

/**
 * @brief Portable layout matching CoreAudio's `AudioBufferList`.
 * @ingroup internal_core
 */
struct PortableAudioBufferList
{
    uint32_t mNumberBuffers = 0;
    PortableAudioBuffer mBuffers[1];
};

// Named, since MSVC refuses offsetof in a default argument.
inline constexpr size_t kBuffersOffset = offsetof(PortableAudioBufferList, mBuffers);
inline constexpr size_t kChannelsOffset = offsetof(PortableAudioBuffer, mNumberChannels);

/**
 * @brief Validated buffer and channel counts extracted from an `AudioBufferList` byte buffer.
 * @ingroup internal_core
 */
struct AudioBufferListSummary
{
    uint32_t bufferCount = 0;
    uint32_t totalChannels = 0;
};

/**
 * @brief Validates an `AudioBufferList` byte buffer against @p byteSize before reading elements.
 *
 * Checks that `mNumberBuffers` fits within `bytes[0..byteSize)` without overflow, then sums
 * each buffer's `mNumberChannels` (clamped to `UINT32_MAX` on overflow). Returns `std::nullopt`
 * if @p bytes is null or truncated for the declared buffer count.
 */
inline std::optional<AudioBufferListSummary> parseAudioBufferList(
    const uint8_t *bytes,
    size_t byteSize,
    size_t buffersOffset = kBuffersOffset,
    size_t bufferStride = sizeof(PortableAudioBuffer),
    size_t channelsOffsetInBuffer = kChannelsOffset
) noexcept
{
    if (bytes == nullptr ||
        byteSize < sizeof(uint32_t) ||
        bufferStride < sizeof(uint32_t) ||
        channelsOffsetInBuffer > bufferStride - sizeof(uint32_t))
    {
        return std::nullopt;
    }

    uint32_t numberBuffers = 0;
    std::memcpy(&numberBuffers, bytes, sizeof(numberBuffers));

    if (numberBuffers == 0)
    {
        return AudioBufferListSummary{ 0u, 0u };
    }

    if (byteSize < buffersOffset)
    {
        return std::nullopt;
    }
    const size_t availableBufferBytes = byteSize - buffersOffset;
    if (availableBufferBytes / bufferStride < static_cast<size_t>(numberBuffers))
    {
        return std::nullopt;
    }

    uint64_t totalChannels = 0;
    for (uint32_t i = 0; i < numberBuffers; ++i)
    {
        const size_t elemOffset =
            buffersOffset + static_cast<size_t>(i) * bufferStride + channelsOffsetInBuffer;
        uint32_t channels = 0;
        std::memcpy(&channels, bytes + elemOffset, sizeof(channels));
        totalChannels += channels;
    }

    const uint32_t clampedTotal = (totalChannels > std::numeric_limits<uint32_t>::max())
        ? std::numeric_limits<uint32_t>::max()
        : static_cast<uint32_t>(totalChannels);

    return AudioBufferListSummary{ numberBuffers, clampedTotal };
}

/**
 * @brief Computes the safe element count for a CoreAudio variable-length array property.
 *
 * Clamps @p returnedBytes to @p bufferCapacityBytes before dividing by @p elementSize.
 */
inline size_t checkedPropertyArrayCount(
    size_t bufferCapacityBytes,
    size_t returnedBytes,
    size_t elementSize
) noexcept
{
    if (elementSize == 0)
    {
        return 0;
    }
    const size_t safeBytes = (returnedBytes <= bufferCapacityBytes)
        ? returnedBytes
        : bufferCapacityBytes;
    return safeBytes / elementSize;
}

} // namespace vmx::macos::detail
