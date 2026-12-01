#include "AudioDsp.h"

#include <gtest/gtest.h>

using vmx::dsp::AudioBufferView;
using vmx::dsp::applyRampedGain;
using vmx::dsp::measurePeak;
using vmx::dsp::stepGain;

TEST(AudioDspTest, StepGainRampsAndSnapsToTarget)
{
    EXPECT_NEAR(stepGain(0.0f, 1.0f, 0.25f), 0.25f, 1e-6f);
    EXPECT_NEAR(stepGain(1.0f, 0.0f, 0.25f), 0.75f, 1e-6f);
    EXPECT_NEAR(stepGain(0.9f, 1.0f, 0.25f), 1.0f, 1e-6f);
    EXPECT_NEAR(stepGain(0.1f, 0.0f, 0.25f), 0.0f, 1e-6f);
}

TEST(AudioDspTest, MeasurePeakSupportsInterleavedAndPlanar)
{
    const float interleaved[6] = { 0.1f, -0.7f, 0.4f, 0.2f, -0.3f, 0.5f };
    AudioBufferView interleavedView{};
    interleavedView.channelCount = 2;
    interleavedView.frameCount = 3;
    interleavedView.stride = 2;
    interleavedView.readPtrs[0] = interleaved;
    interleavedView.readPtrs[1] = interleaved + 1;
    EXPECT_NEAR(measurePeak(interleavedView), 0.7f, 1e-6f);

    const float planarL[3] = { 0.2f, -0.4f, 0.1f };
    const float planarR[3] = { 0.3f, 0.85f, -0.2f };
    AudioBufferView planarView{};
    planarView.channelCount = 2;
    planarView.frameCount = 3;
    planarView.stride = 1;
    planarView.readPtrs[0] = planarL;
    planarView.readPtrs[1] = planarR;
    EXPECT_NEAR(measurePeak(planarView), 0.85f, 1e-6f);
}

TEST(AudioDspTest, InterleavedMonoUpmixesToInterleavedStereo)
{
    const float inData[4] = { 0.4f, -0.8f, 0.2f, 0.6f };
    float outData[8] = {};

    AudioBufferView inView{};
    inView.channelCount = 1;
    inView.frameCount = 4;
    inView.stride = 1;
    inView.readPtrs[0] = inData;

    AudioBufferView outView{};
    outView.channelCount = 2;
    outView.frameCount = 4;
    outView.stride = 2;
    outView.writePtrs[0] = outData;
    outView.writePtrs[1] = outData + 1;

    float gain = 0.5f;
    const float peak = applyRampedGain(inView, outView, gain, 0.5f, 0.25f);
    EXPECT_NEAR(peak, 0.4f, 1e-6f);
    EXPECT_NEAR(gain, 0.5f, 1e-6f);
    for (size_t f = 0; f < 4; ++f)
    {
        EXPECT_NEAR(outData[f * 2], inData[f] * 0.5f, 1e-6f);
        EXPECT_NEAR(outData[f * 2 + 1], inData[f] * 0.5f, 1e-6f);
    }
}

TEST(AudioDspTest, PlanarStereoRampsSmoothlyToMute)
{
    const float inL[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
    const float inR[4] = { -1.0f, -1.0f, -1.0f, -1.0f };
    float outL[4] = {};
    float outR[4] = {};

    AudioBufferView inView{};
    inView.channelCount = 2;
    inView.frameCount = 4;
    inView.stride = 1;
    inView.readPtrs[0] = inL;
    inView.readPtrs[1] = inR;

    AudioBufferView outView{};
    outView.channelCount = 2;
    outView.frameCount = 4;
    outView.stride = 1;
    outView.writePtrs[0] = outL;
    outView.writePtrs[1] = outR;

    float gain = 1.0f;
    const float peak = applyRampedGain(inView, outView, gain, 0.0f, 0.25f);
    EXPECT_NEAR(gain, 0.0f, 1e-6f);
    EXPECT_NEAR(peak, 0.75f, 1e-6f);
    EXPECT_NEAR(outL[0], 0.75f, 1e-6f);
    EXPECT_NEAR(outL[1], 0.50f, 1e-6f);
    EXPECT_NEAR(outL[2], 0.25f, 1e-6f);
    EXPECT_NEAR(outL[3], 0.00f, 1e-6f);
    EXPECT_NEAR(outR[0], -0.75f, 1e-6f);
    EXPECT_NEAR(outR[3], 0.00f, 1e-6f);
}

TEST(AudioDspTest, InterleavedStereoToPlanarStereo)
{
    const float inData[6] = { 0.2f, 0.4f, 0.6f, 0.8f, -0.5f, 1.0f };
    float outL[3] = {};
    float outR[3] = {};

    AudioBufferView inView{};
    inView.channelCount = 2;
    inView.frameCount = 3;
    inView.stride = 2;
    inView.readPtrs[0] = inData;
    inView.readPtrs[1] = inData + 1;

    AudioBufferView outView{};
    outView.channelCount = 2;
    outView.frameCount = 3;
    outView.stride = 1;
    outView.writePtrs[0] = outL;
    outView.writePtrs[1] = outR;

    float gain = 1.0f;
    const float peak = applyRampedGain(inView, outView, gain, 1.0f);
    EXPECT_NEAR(peak, 1.0f, 1e-6f);
    EXPECT_NEAR(outL[0], 0.2f, 1e-6f);
    EXPECT_NEAR(outR[0], 0.4f, 1e-6f);
    EXPECT_NEAR(outL[1], 0.6f, 1e-6f);
    EXPECT_NEAR(outR[1], 0.8f, 1e-6f);
    EXPECT_NEAR(outL[2], -0.5f, 1e-6f);
    EXPECT_NEAR(outR[2], 1.0f, 1e-6f);
}

TEST(AudioDspTest, PlanarStereoToInterleavedStereo)
{
    const float inL[2] = { 0.25f, -0.75f };
    const float inR[2] = { 0.50f,  0.10f };
    float outData[4] = {};

    AudioBufferView inView{};
    inView.channelCount = 2;
    inView.frameCount = 2;
    inView.stride = 1;
    inView.readPtrs[0] = inL;
    inView.readPtrs[1] = inR;

    AudioBufferView outView{};
    outView.channelCount = 2;
    outView.frameCount = 2;
    outView.stride = 2;
    outView.writePtrs[0] = outData;
    outView.writePtrs[1] = outData + 1;

    float gain = 0.5f;
    const float peak = applyRampedGain(inView, outView, gain, 0.5f);
    EXPECT_NEAR(peak, 0.375f, 1e-6f);
    EXPECT_NEAR(outData[0], 0.125f, 1e-6f);
    EXPECT_NEAR(outData[1], 0.250f, 1e-6f);
    EXPECT_NEAR(outData[2], -0.375f, 1e-6f);
    EXPECT_NEAR(outData[3], 0.050f, 1e-6f);
}
