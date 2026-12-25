#include "AudioBufferView.h"

#include <gtest/gtest.h>

#include <array>
#include <vector>

using vmx::dsp::AudioBufferDescriptor;
using vmx::dsp::AudioBufferView;
using vmx::dsp::makeInputView;
using vmx::dsp::makeOutputView;

TEST(AudioBufferViewTest, RejectsNullOrOutOfRangeOffset)
{
    EXPECT_EQ(makeInputView(nullptr, 2, 0).channelCount, 0u);
    EXPECT_EQ(makeOutputView(nullptr, 1).channelCount, 0u);

    std::array<float, 4> buf{};
    AudioBufferDescriptor desc{ 2u, static_cast<uint32_t>(buf.size() * sizeof(float)), buf.data() };
    EXPECT_EQ(makeInputView(&desc, 1, 1).channelCount, 0u);
    EXPECT_EQ(makeInputView(&desc, 1, 5).channelCount, 0u);
}

TEST(AudioBufferViewTest, BuildsInterleavedInputAndOutputViews)
{
    std::array<float, 8> inData{};
    std::array<float, 8> outData{};
    AudioBufferDescriptor inDesc{ 2u, 32u, inData.data() };
    AudioBufferDescriptor outDesc{ 2u, 32u, outData.data() };

    const AudioBufferView inView = makeInputView(&inDesc, 1, 0);
    EXPECT_EQ(inView.channelCount, 2u);
    EXPECT_EQ(inView.frameCount, 4u);
    EXPECT_EQ(inView.stride, 2u);
    EXPECT_EQ(inView.readPtrs[0], inData.data());
    EXPECT_EQ(inView.readPtrs[1], inData.data() + 1);

    const AudioBufferView outView = makeOutputView(&outDesc, 1);
    EXPECT_EQ(outView.channelCount, 2u);
    EXPECT_EQ(outView.frameCount, 4u);
    EXPECT_EQ(outView.stride, 2u);
    EXPECT_EQ(outView.writePtrs[0], outData.data());
    EXPECT_EQ(outView.writePtrs[1], outData.data() + 1);
}

TEST(AudioBufferViewTest, BuildsPlanarViewsWithOffsetAndMismatchedSizes)
{
    std::array<float, 6> hwInput{};
    std::array<float, 4> tapL{};
    std::array<float, 2> tapR{};
    std::array<AudioBufferDescriptor, 3> buffers{
        AudioBufferDescriptor{ 2u, 24u, hwInput.data() },
        AudioBufferDescriptor{ 1u, 16u, tapL.data() },
        AudioBufferDescriptor{ 1u, 8u, tapR.data() },
    };

    const AudioBufferView view = makeInputView(buffers.data(), buffers.size(), 1);
    EXPECT_EQ(view.channelCount, 2u);
    EXPECT_EQ(view.frameCount, 2u);
    EXPECT_EQ(view.stride, 1u);
    EXPECT_EQ(view.readPtrs[0], tapL.data());
    EXPECT_EQ(view.readPtrs[1], tapR.data());
}

TEST(AudioBufferViewTest, ClampsChannelsAtMaxChannelsAndHandlesZeroChannelsOrPartialFrames)
{
    std::vector<float> bigBuf(128, 0.0f);
    AudioBufferDescriptor manyChannels{ 64u, static_cast<uint32_t>(bigBuf.size() * sizeof(float)), bigBuf.data() };
    const AudioBufferView interleaved = makeInputView(&manyChannels, 1, 0);
    EXPECT_EQ(interleaved.channelCount, AudioBufferView::kMaxChannels);
    EXPECT_EQ(interleaved.stride, 64u);
    EXPECT_EQ(interleaved.frameCount, 2u);

    std::vector<AudioBufferDescriptor> planar(40, AudioBufferDescriptor{ 1u, 16u, bigBuf.data() });
    const AudioBufferView planarView = makeOutputView(planar.data(), planar.size());
    EXPECT_EQ(planarView.channelCount, AudioBufferView::kMaxChannels);
    EXPECT_EQ(planarView.stride, 1u);
    EXPECT_EQ(planarView.frameCount, 4u);

    AudioBufferDescriptor zeroChannels{ 0u, 16u, bigBuf.data() };
    EXPECT_EQ(makeInputView(&zeroChannels, 1, 0).channelCount, 0u);

    AudioBufferDescriptor partialFrame{ 4u, 8u, bigBuf.data() };
    EXPECT_EQ(makeInputView(&partialFrame, 1, 0).frameCount, 0u);
}
