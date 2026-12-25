#include "AudioDsp.h"
#include "FuzzInput.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

namespace
{

bool floatBitEqualOrBothNaN(float a, float b) noexcept
{
    if (std::isnan(a) && std::isnan(b))
    {
        return true;
    }
    return std::memcmp(&a, &b, sizeof(float)) == 0;
}

float refMeasurePeak(
    const std::vector<std::vector<float>> &samples,
    const std::vector<bool> &inNonNull,
    size_t frames
) noexcept
{
    float peak = 0.0f;
    for (size_t c = 0; c < samples.size(); ++c)
    {
        if (!inNonNull[c])
        {
            continue;
        }
        for (size_t f = 0; f < frames; ++f)
        {
            const float absSample = std::fabs(samples[c][f]);
            if (absSample > peak)
            {
                peak = absSample;
            }
        }
    }
    return peak;
}

float refApplyRampedGain(
    const std::vector<std::vector<float>> &inSamples,
    const std::vector<bool> &inNonNull,
    size_t inCh,
    size_t inFrames,
    std::vector<std::vector<float>> &outSamples,
    const std::vector<bool> &outNonNull,
    size_t outCh,
    size_t outFrames,
    float &gain,
    float targetGain,
    float rampStep
) noexcept
{
    const size_t frames = std::min(inFrames, outFrames);
    const size_t copyCh = std::min(inCh, outCh);
    float peak = 0.0f;
    for (size_t f = 0; f < frames; ++f)
    {
        const float diff = targetGain - gain;
        if (std::fabs(diff) <= rampStep)
        {
            gain = targetGain;
        }
        else
        {
            gain = gain + ((diff > 0.0f) ? rampStep : -rampStep);
        }
        for (size_t c = 0; c < copyCh; ++c)
        {
            if (inNonNull[c] && outNonNull[c])
            {
                const float s = inSamples[c][f] * gain;
                outSamples[c][f] = s;
                const float absS = std::fabs(s);
                if (absS > peak)
                {
                    peak = absS;
                }
            }
        }
        if (inCh == 1 && outCh >= 2 && outNonNull[0] && outNonNull[1])
        {
            outSamples[1][f] = outSamples[0][f];
        }
    }
    return peak;
}

void buildPlanarIn(
    const std::vector<std::vector<float>> &samples,
    const std::vector<bool> &nonNull,
    size_t frames,
    std::vector<std::vector<float>> &storage,
    vmx::dsp::AudioBufferView &view
)
{
    const size_t ch = samples.size();
    storage.assign(ch, {});
    view = vmx::dsp::AudioBufferView{};
    view.channelCount = ch;
    view.frameCount = frames;
    view.stride = 1;
    for (size_t c = 0; c < ch; ++c)
    {
        if (nonNull[c])
        {
            storage[c].assign(samples[c].begin(), samples[c].begin() + static_cast<std::ptrdiff_t>(frames));
            view.readPtrs[c] = storage[c].data();
        }
    }
}

void buildInterleavedIn(
    const std::vector<std::vector<float>> &samples,
    const std::vector<bool> &nonNull,
    size_t frames,
    std::vector<float> &storage,
    vmx::dsp::AudioBufferView &view
)
{
    const size_t ch = samples.size();
    storage.assign(ch * frames, 0.0f);
    for (size_t f = 0; f < frames; ++f)
    {
        for (size_t c = 0; c < ch; ++c)
        {
            if (nonNull[c])
            {
                storage[f * ch + c] = samples[c][f];
            }
        }
    }
    view = vmx::dsp::AudioBufferView{};
    view.channelCount = ch;
    view.frameCount = frames;
    view.stride = std::max<size_t>(1, ch);
    for (size_t c = 0; c < ch; ++c)
    {
        if (frames > 0 && nonNull[c])
        {
            view.readPtrs[c] = storage.data() + c;
        }
    }
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    vmx::fuzz::FuzzInput input(data, size);

    // 1. Check stepGain properties on finite inputs.
    {
        const float cur = input.unitFloat() * 2.0f;
        const float target = input.unitFloat() * 2.0f;
        const float step = input.unitFloat() * 2.0f;
        const float next = vmx::dsp::stepGain(cur, target, step);
        if (std::fabs(target - cur) <= step)
        {
            FUZZ_CHECK(next == target);
        }
        else
        {
            FUZZ_CHECK(std::fabs(next - cur) <= step + 1e-5f);
            FUZZ_CHECK(std::fabs(target - next) <= std::fabs(target - cur) + 1e-5f);
        }
    }

    const size_t inCh = input.range<size_t>(0, vmx::dsp::AudioBufferView::kMaxChannels);
    const size_t outCh = input.range<size_t>(0, vmx::dsp::AudioBufferView::kMaxChannels);
    const size_t inFrames = input.range<size_t>(0, 48);
    const size_t outFrames = input.range<size_t>(0, 48);
    const size_t splitFrame = input.range<size_t>(0, std::min(inFrames, outFrames));

    const float initGain = input.unitFloat();
    const float targetGain = input.unitFloat();
    const float rampStep = 0.001f + input.unitFloat() * 0.5f;
    const bool allowNonFinite = input.bit();

    std::vector<bool> inNonNull(inCh, false);
    std::vector<bool> outNonNull(outCh, false);
    for (size_t c = 0; c < inCh; ++c)
    {
        inNonNull[c] = (input.u8() % 8u) != 0u;
    }
    for (size_t c = 0; c < outCh; ++c)
    {
        outNonNull[c] = (input.u8() % 8u) != 0u;
    }

    std::vector<std::vector<float>> inSamples(inCh, std::vector<float>(inFrames, 0.0f));
    for (size_t c = 0; c < inCh; ++c)
    {
        for (size_t f = 0; f < inFrames; ++f)
        {
            inSamples[c][f] = allowNonFinite ? input.levelFloat() : (input.unitFloat() * 4.0f - 2.0f);
        }
    }

    std::vector<std::vector<float>> planarInStorage;
    vmx::dsp::AudioBufferView planarInView{};
    buildPlanarIn(inSamples, inNonNull, inFrames, planarInStorage, planarInView);

    std::vector<float> interleavedInStorage;
    vmx::dsp::AudioBufferView interleavedInView{};
    buildInterleavedIn(inSamples, inNonNull, inFrames, interleavedInStorage, interleavedInView);

    // 2. Check measurePeak against reference and across planar/interleaved.
    const float refPeak = refMeasurePeak(inSamples, inNonNull, inFrames);
    const float planarPeak = vmx::dsp::measurePeak(planarInView);
    const float interleavedPeak = vmx::dsp::measurePeak(interleavedInView);
    FUZZ_CHECK(floatBitEqualOrBothNaN(planarPeak, refPeak));
    FUZZ_CHECK(floatBitEqualOrBothNaN(interleavedPeak, refPeak));

    // 3. Check applyRampedGain across planar/interleaved and single-block/multi-block.
    std::vector<std::vector<float>> refOut(outCh, std::vector<float>(outFrames, 0.0f));
    float refGain = initGain;
    const float refBlockPeak = refApplyRampedGain(
        inSamples, inNonNull, inCh, inFrames,
        refOut, outNonNull, outCh, outFrames,
        refGain, targetGain, rampStep
    );

    // Case A: planar -> planar (single block)
    std::vector<std::vector<float>> pOutStorage(outCh);
    vmx::dsp::AudioBufferView pOutView{};
    pOutView.channelCount = outCh;
    pOutView.frameCount = outFrames;
    pOutView.stride = 1;
    for (size_t c = 0; c < outCh; ++c)
    {
        if (outNonNull[c])
        {
            pOutStorage[c].assign(outFrames, 0.0f);
            pOutView.writePtrs[c] = pOutStorage[c].data();
        }
    }
    float pGain = initGain;
    const float pBlockPeak = vmx::dsp::applyRampedGain(planarInView, pOutView, pGain, targetGain, rampStep);
    FUZZ_CHECK(floatBitEqualOrBothNaN(pGain, refGain));
    FUZZ_CHECK(floatBitEqualOrBothNaN(pBlockPeak, refBlockPeak));

    // Case B: interleaved -> interleaved (single block)
    std::vector<float> iOutStorage(outCh * outFrames, 0.0f);
    vmx::dsp::AudioBufferView iOutView{};
    iOutView.channelCount = outCh;
    iOutView.frameCount = outFrames;
    iOutView.stride = std::max<size_t>(1, outCh);
    for (size_t c = 0; c < outCh; ++c)
    {
        if (outFrames > 0 && outNonNull[c])
        {
            iOutView.writePtrs[c] = iOutStorage.data() + c;
        }
    }
    float iGain = initGain;
    const float iBlockPeak = vmx::dsp::applyRampedGain(interleavedInView, iOutView, iGain, targetGain, rampStep);
    FUZZ_CHECK(floatBitEqualOrBothNaN(iGain, refGain));
    FUZZ_CHECK(floatBitEqualOrBothNaN(iBlockPeak, refBlockPeak));

    const size_t processedFrames = std::min(inFrames, outFrames);
    for (size_t c = 0; c < outCh; ++c)
    {
        if (!outNonNull[c])
        {
            continue;
        }
        for (size_t f = 0; f < processedFrames; ++f)
        {
            FUZZ_CHECK(floatBitEqualOrBothNaN(pOutStorage[c][f], refOut[c][f]));
            FUZZ_CHECK(floatBitEqualOrBothNaN(iOutStorage[f * iOutView.stride + c], refOut[c][f]));
        }
    }

    // Case C: split into two consecutive blocks, planar -> planar
    std::vector<std::vector<float>> splitOut(outCh, std::vector<float>(outFrames, 0.0f));
    float splitGain = initGain;
    {
        std::vector<std::vector<float>> in1Storage;
        vmx::dsp::AudioBufferView in1{};
        buildPlanarIn(inSamples, inNonNull, splitFrame, in1Storage, in1);

        vmx::dsp::AudioBufferView out1{};
        out1.channelCount = outCh;
        out1.frameCount = splitFrame;
        out1.stride = 1;
        for (size_t c = 0; c < outCh; ++c)
        {
            if (outNonNull[c])
            {
                out1.writePtrs[c] = splitOut[c].data();
            }
        }
        (void)vmx::dsp::applyRampedGain(in1, out1, splitGain, targetGain, rampStep);

        const size_t remIn = inFrames - splitFrame;
        const size_t remOut = outFrames - splitFrame;
        std::vector<std::vector<float>> in2Samples(inCh);
        for (size_t c = 0; c < inCh; ++c)
        {
            in2Samples[c].assign(
                inSamples[c].begin() + static_cast<std::ptrdiff_t>(splitFrame),
                inSamples[c].end()
            );
        }
        std::vector<std::vector<float>> in2Storage;
        vmx::dsp::AudioBufferView in2{};
        buildPlanarIn(in2Samples, inNonNull, remIn, in2Storage, in2);

        vmx::dsp::AudioBufferView out2{};
        out2.channelCount = outCh;
        out2.frameCount = remOut;
        out2.stride = 1;
        for (size_t c = 0; c < outCh; ++c)
        {
            if (outNonNull[c])
            {
                out2.writePtrs[c] = splitOut[c].data() + splitFrame;
            }
        }
        (void)vmx::dsp::applyRampedGain(in2, out2, splitGain, targetGain, rampStep);
    }

    FUZZ_CHECK(floatBitEqualOrBothNaN(splitGain, refGain));
    for (size_t c = 0; c < outCh; ++c)
    {
        if (!outNonNull[c])
        {
            continue;
        }
        for (size_t f = 0; f < processedFrames; ++f)
        {
            FUZZ_CHECK(floatBitEqualOrBothNaN(splitOut[c][f], pOutStorage[c][f]));
        }
    }

    return 0;
}
