#include "AudioBufferView.h"
#include "FuzzInput.h"

#include <algorithm>
#include <cstdint>
#include <limits>
#include <vector>

extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    vmx::fuzz::FuzzInput input(data, size);

    const size_t bufCount = input.range<size_t>(0, 40);
    const size_t offset = input.range<size_t>(0, 44);
    const bool useNullList = (bufCount == 0 && input.bit());

    std::vector<std::vector<float>> backing(bufCount);
    std::vector<vmx::dsp::AudioBufferDescriptor> descriptors(bufCount);

    for (size_t i = 0; i < bufCount; ++i)
    {
        const uint8_t chKind = input.u8() % 5u;
        uint32_t ch = 0;
        if (chKind == 0u)      { ch = 0u; }
        else if (chKind == 1u) { ch = 1u; }
        else if (chKind == 2u) { ch = input.range<uint32_t>(1, 32); }
        else if (chKind == 3u) { ch = input.range<uint32_t>(33, 128); }
        else                   { ch = input.u32(); }

        const bool isNull = (input.u8() % 6u) == 0u;
        const uint32_t byteSize = (input.u8() % 8u == 0u)
            ? input.u32()
            : input.range<uint32_t>(0, 1024);

        descriptors[i].channelCount = ch;
        descriptors[i].dataByteSize = byteSize;
        if (!isNull)
        {
            const size_t allocFloats = std::min<size_t>(
                (static_cast<size_t>(byteSize) + sizeof(float) - 1u) / sizeof(float),
                256u
            );
            backing[i].assign(std::max<size_t>(allocFloats, 1u), 0.25f);
            descriptors[i].data = backing[i].data();
        }
    }

    const vmx::dsp::AudioBufferDescriptor *ptr = useNullList ? nullptr : descriptors.data();
    const vmx::dsp::AudioBufferView inView = vmx::dsp::makeInputView(ptr, bufCount, offset);
    const vmx::dsp::AudioBufferView outView = vmx::dsp::makeOutputView(ptr, bufCount);

    auto verifyView = [&](const vmx::dsp::AudioBufferView &view, size_t off, bool isOutput)
    {
        FUZZ_CHECK(view.channelCount <= vmx::dsp::AudioBufferView::kMaxChannels);

        if (ptr == nullptr || off >= bufCount)
        {
            FUZZ_CHECK(view.channelCount == 0u);
            FUZZ_CHECK(view.frameCount == 0u);
            return;
        }

        const size_t rem = bufCount - off;
        if (rem == 1u)
        {
            const auto &b = descriptors[off];
            if (b.data == nullptr || b.channelCount == 0u ||
                static_cast<size_t>(b.channelCount) > std::numeric_limits<size_t>::max() / sizeof(float))
            {
                FUZZ_CHECK(view.channelCount == 0u);
                FUZZ_CHECK(view.frameCount == 0u);
                return;
            }
            const size_t expectedCh = std::min<size_t>(b.channelCount, vmx::dsp::AudioBufferView::kMaxChannels);
            const size_t expectedFrames = static_cast<size_t>(b.dataByteSize) / (sizeof(float) * static_cast<size_t>(b.channelCount));
            FUZZ_CHECK(view.channelCount == expectedCh);
            FUZZ_CHECK(view.stride == static_cast<size_t>(b.channelCount));
            FUZZ_CHECK(view.frameCount == expectedFrames);
            FUZZ_CHECK(view.frameCount * view.stride <= static_cast<size_t>(b.dataByteSize) / sizeof(float));

            for (size_t c = 0; c < view.channelCount; ++c)
            {
                const void *p = isOutput ? static_cast<const void *>(view.writePtrs[c])
                                         : static_cast<const void *>(view.readPtrs[c]);
                if (expectedFrames == 0u)
                {
                    FUZZ_CHECK(p == nullptr);
                }
                else
                {
                    FUZZ_CHECK(p == static_cast<const float *>(b.data) + c);
                }
            }
        }
        else
        {
            const size_t expectedCh = std::min<size_t>(rem, vmx::dsp::AudioBufferView::kMaxChannels);
            FUZZ_CHECK(view.channelCount == expectedCh);
            FUZZ_CHECK(view.stride == 1u);

            bool anyNonNull = false;
            size_t minFrames = 0u;
            for (size_t c = 0; c < expectedCh; ++c)
            {
                const auto &b = descriptors[off + c];
                const void *p = isOutput ? static_cast<const void *>(view.writePtrs[c])
                                         : static_cast<const void *>(view.readPtrs[c]);
                if (b.data == nullptr)
                {
                    FUZZ_CHECK(p == nullptr);
                }
                else
                {
                    FUZZ_CHECK(p == b.data);
                    const size_t f = static_cast<size_t>(b.dataByteSize) / sizeof(float);
                    minFrames = anyNonNull ? std::min(minFrames, f) : f;
                    anyNonNull = true;
                    FUZZ_CHECK(view.frameCount * view.stride <= static_cast<size_t>(b.dataByteSize) / sizeof(float));
                }
            }
            FUZZ_CHECK(view.frameCount == (anyNonNull ? minFrames : 0u));
        }
    };

    verifyView(inView, offset, false);
    verifyView(outView, 0, true);

    // Also run DSP over safe real-backed descriptors if sizes fit.
    bool safeForDsp = true;
    for (size_t i = 0; i < bufCount; ++i)
    {
        if (descriptors[i].data != nullptr &&
            descriptors[i].dataByteSize > backing[i].size() * sizeof(float))
        {
            safeForDsp = false;
            break;
        }
    }
    if (safeForDsp)
    {
        (void)vmx::dsp::measurePeak(inView);
    }

    return 0;
}
