#include "CoreAudioBufferList.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <cstring>
#include <vector>

using vmx::macos::detail::AudioBufferListSummary;
using vmx::macos::detail::PortableAudioBuffer;
using vmx::macos::detail::PortableAudioBufferList;
using vmx::macos::detail::checkedPropertyArrayCount;
using vmx::macos::detail::parseAudioBufferList;

namespace
{

std::vector<uint8_t> makeBufferListBytes(uint32_t declaredBuffers, const std::vector<uint32_t> &channelsPerBuffer)
{
    const size_t totalBytes =
        offsetof(PortableAudioBufferList, mBuffers) +
        channelsPerBuffer.size() * sizeof(PortableAudioBuffer);
    std::vector<uint8_t> bytes(totalBytes, 0u);
    std::memcpy(bytes.data(), &declaredBuffers, sizeof(declaredBuffers));
    for (size_t i = 0; i < channelsPerBuffer.size(); ++i)
    {
        PortableAudioBuffer buf{};
        buf.mNumberChannels = channelsPerBuffer[i];
        buf.mDataByteSize = 128u;
        std::memcpy(
            bytes.data() + offsetof(PortableAudioBufferList, mBuffers) + i * sizeof(PortableAudioBuffer),
            &buf,
            sizeof(buf)
        );
    }
    return bytes;
}

} // namespace

TEST(CoreAudioBufferListTest, ParsesValidEmptyAndNonEmptyBufferLists)
{
    uint32_t zero = 0u;
    std::vector<uint8_t> fourBytes(sizeof(zero), 0u);
    std::memcpy(fourBytes.data(), &zero, sizeof(zero));
    const auto empty = parseAudioBufferList(fourBytes.data(), fourBytes.size());
    ASSERT_TRUE(empty.has_value());
    EXPECT_EQ(empty->bufferCount, 0u);
    EXPECT_EQ(empty->totalChannels, 0u);

    const auto stereoBytes = makeBufferListBytes(2u, { 2u, 4u });
    const auto stereo = parseAudioBufferList(stereoBytes.data(), stereoBytes.size());
    ASSERT_TRUE(stereo.has_value());
    EXPECT_EQ(stereo->bufferCount, 2u);
    EXPECT_EQ(stereo->totalChannels, 6u);
}

TEST(CoreAudioBufferListTest, RejectsNullTruncatedAndOverflowingBufferCounts)
{
    EXPECT_FALSE(parseAudioBufferList(nullptr, 16u).has_value());

    const std::vector<uint8_t> tooSmall(3u, 0u);
    EXPECT_FALSE(parseAudioBufferList(tooSmall.data(), tooSmall.size()).has_value());

    const auto truncated = makeBufferListBytes(3u, { 2u, 2u });
    EXPECT_FALSE(parseAudioBufferList(truncated.data(), truncated.size()).has_value());

    const auto oneByteShort = makeBufferListBytes(1u, { 2u });
    EXPECT_FALSE(parseAudioBufferList(oneByteShort.data(), oneByteShort.size() - 1u).has_value());

    const auto hugeCount = makeBufferListBytes(0xFFFFFFFFu, { 2u });
    EXPECT_FALSE(parseAudioBufferList(hugeCount.data(), hugeCount.size()).has_value());
}

TEST(CoreAudioBufferListTest, CheckedPropertyArrayCountClampsReturnedBytes)
{
    EXPECT_EQ(checkedPropertyArrayCount(16u, 12u, 4u), 3u);
    EXPECT_EQ(checkedPropertyArrayCount(16u, 32u, 4u), 4u);
    EXPECT_EQ(checkedPropertyArrayCount(15u, 15u, 4u), 3u);
    EXPECT_EQ(checkedPropertyArrayCount(16u, 16u, 0u), 0u);
}

TEST(CoreAudioBufferListTest, RejectsLayoutsThatDoNotFitAndClampsTheChannelSum)
{
    const auto one = makeBufferListBytes(1u, { 2u });
    EXPECT_FALSE(parseAudioBufferList(one.data(), sizeof(uint32_t) - 1u).has_value());
    EXPECT_FALSE(parseAudioBufferList(one.data(), sizeof(uint32_t)).has_value()) << "a buffer is declared, none follows";
    EXPECT_FALSE(parseAudioBufferList(one.data(), one.size(), 8u, 2u, 0u).has_value()) << "a stride without room for a count";
    EXPECT_FALSE(parseAudioBufferList(one.data(), one.size(), 8u, 16u, 13u).has_value()) << "a count beyond its buffer";

    const auto huge = makeBufferListBytes(2u, { 0xFFFFFFFFu, 2u });
    const auto summary = parseAudioBufferList(huge.data(), huge.size());
    ASSERT_TRUE(summary.has_value());
    EXPECT_EQ(summary->bufferCount, 2u);
    EXPECT_EQ(summary->totalChannels, 0xFFFFFFFFu);
}
