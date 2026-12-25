#include "CoreAudioBufferList.h"
#include "FuzzInput.h"

#include <cstdint>
#include <cstring>
#include <limits>
#include <vector>

extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    vmx::fuzz::FuzzInput input(data, size);

    const size_t reportedBytes = input.range<size_t>(0, 4096);
    const size_t elementSize = input.range<size_t>(0, 64);
    const size_t capacityBytes = input.range<size_t>(0, 4096);
    const size_t gotCount = vmx::macos::detail::checkedPropertyArrayCount(capacityBytes, reportedBytes, elementSize);
    if (elementSize == 0u)
    {
        FUZZ_CHECK(gotCount == 0u);
    }
    else
    {
        const size_t bounded = (reportedBytes <= capacityBytes) ? reportedBytes : capacityBytes;
        FUZZ_CHECK(gotCount == bounded / elementSize);
        FUZZ_CHECK(gotCount * elementSize <= capacityBytes);
    }

    const std::vector<uint8_t> raw = input.remainingBytes();
    const uint8_t *ptr = raw.empty() ? nullptr : raw.data();
    const auto parsed = vmx::macos::detail::parseAudioBufferList(ptr, raw.size());

    // Independent model checking bounds before reading any AudioBuffer element.
    constexpr size_t kBuffersOffset = offsetof(vmx::macos::detail::PortableAudioBufferList, mBuffers);
    constexpr size_t kBufferStride = sizeof(vmx::macos::detail::PortableAudioBuffer);
    constexpr size_t kChannelsOffset = offsetof(vmx::macos::detail::PortableAudioBuffer, mNumberChannels);

    if (ptr == nullptr || raw.size() < sizeof(uint32_t))
    {
        FUZZ_CHECK(!parsed.has_value());
        return 0;
    }

    uint32_t numBuffers = 0;
    std::memcpy(&numBuffers, ptr, sizeof(numBuffers));
    if (numBuffers == 0u)
    {
        FUZZ_CHECK(parsed.has_value());
        FUZZ_CHECK(parsed->bufferCount == 0u);
        FUZZ_CHECK(parsed->totalChannels == 0u);
        return 0;
    }

    if (raw.size() < kBuffersOffset ||
        (raw.size() - kBuffersOffset) / kBufferStride < static_cast<size_t>(numBuffers))
    {
        FUZZ_CHECK(!parsed.has_value());
        return 0;
    }

    FUZZ_CHECK(parsed.has_value());
    FUZZ_CHECK(parsed->bufferCount == numBuffers);

    uint64_t expectedChannels = 0;
    for (uint32_t i = 0; i < numBuffers; ++i)
    {
        uint32_t ch = 0;
        std::memcpy(&ch, ptr + kBuffersOffset + static_cast<size_t>(i) * kBufferStride + kChannelsOffset, sizeof(ch));
        expectedChannels += ch;
    }
    const uint32_t clamped = (expectedChannels > std::numeric_limits<uint32_t>::max())
        ? std::numeric_limits<uint32_t>::max()
        : static_cast<uint32_t>(expectedChannels);
    FUZZ_CHECK(parsed->totalChannels == clamped);

    return 0;
}
