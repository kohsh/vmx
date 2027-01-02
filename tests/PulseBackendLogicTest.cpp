/**
 * @file PulseBackendLogicTest.cpp
 * @brief Unit tests for the parts of the Linux backend that need no sound server.
 */

#include "PulseMeterBuffer.h"
#include "PulseObjectTracker.h"
#include "PulseStreamPolicy.h"

#include <gtest/gtest.h>

#include <initializer_list>
#include <limits>

using namespace std::chrono_literals;
using namespace vmx::pulse;

namespace
{

StreamInfo
stream(uint32_t index, uint32_t sink, const std::string &pid, uint32_t percent = 100U)
{
    StreamInfo info;
    info.index = index;
    info.sinkIndex = sink;
    info.properties.applicationName = "App " + pid;
    info.properties.processId = pid;
    info.channels = { kVolumeNorm * percent / 100U, kVolumeNorm * percent / 100U };
    return info;
}

SinkInfo
sink(uint32_t index, const std::string &name)
{
    SinkInfo info;
    info.index = index;
    info.name = name;
    info.description = "The " + name;
    info.channels = { kVolumeNorm };
    return info;
}

} // namespace

TEST(PulseStreamPolicyTest, IdentifiesAppsByTheirStrongestProperty)
{
    StreamProperties p;
    EXPECT_EQ(identifyApp(p).name, "Unknown app");
    EXPECT_FALSE(identifyApp(p).key.empty());

    p.mediaName = "Some song";
    EXPECT_EQ(identifyApp(p).name, "Some song");
    p.binary = "player";
    EXPECT_EQ(identifyApp(p).name, "player");
    p.applicationName = "ALSA plug-in [mpg123]";
    EXPECT_EQ(identifyApp(p).name, "mpg123");
    p.applicationName = "Player";
    EXPECT_EQ(identifyApp(p).name, "Player");
    EXPECT_EQ(identifyApp(p).processId, 0U);

    p.peerProcessId = "77";
    EXPECT_EQ(identifyApp(p).processId, 77U);
    p.processId = "42";
    EXPECT_EQ(identifyApp(p).processId, 42U);
    EXPECT_FALSE(identifyApp(p).bSystemSounds);

    // Two sandboxes can both think they are process 2
    p.processId = "2";
    p.sandboxAppId = "org.mozilla.firefox";
    const AppIdentity firefox = identifyApp(p);
    EXPECT_EQ(firefox.processId, 0U);
    p.sandboxAppId = "com.spotify.Client";
    EXPECT_NE(identifyApp(p).key, firefox.key);

    p.mediaRole = "event";
    EXPECT_TRUE(identifyApp(p).bSystemSounds);
    EXPECT_EQ(identifyApp(p).name, "System Sounds");
}

TEST(PulseStreamPolicyTest, ParsesOnlyWholeProcessIds)
{
    EXPECT_EQ(parseProcessId("1965"), 1965U);
    EXPECT_EQ(parseProcessId("2147483647"), 2147483647U);
    for (const char *bad : { "", "-1", "12x", " 12", "2147483648", "99999999999999999999" })
    {
        EXPECT_EQ(parseProcessId(bad), 0U) << bad;
    }
}

TEST(PulseStreamPolicyTest, ConvertsAndScalesVolumes)
{
    EXPECT_EQ(toPulseVolume(1.0f), kVolumeNorm);
    EXPECT_EQ(toPulseVolume(9.0f), kVolumeNorm * 3U / 2U);
    EXPECT_EQ(toPulseVolume(-1.0f), 0U);
    EXPECT_FLOAT_EQ(toVmxVolume(kVolumeNorm / 2U), 0.5f);
    EXPECT_FLOAT_EQ(toVmxVolume(UINT32_MAX), kReportedVolumeLimit);

    EXPECT_EQ(scaleChannels({ 100U, 50U }, 100U, 200U), (std::vector<uint32_t>{ 200U, 100U }));
    EXPECT_EQ(scaleChannels({ 0U, 0U }, 0U, 200U), (std::vector<uint32_t>{ 200U, 200U }));
    EXPECT_EQ(scaleChannels({ 100U, 50U }, 100U, 0U), (std::vector<uint32_t>{ 0U, 0U }));
}

TEST(PulseObjectTrackerTest, GroupsStreamsByAppAndDevice)
{
    PulseObjectTracker tracker;
    tracker.updateStream(stream(10U, 1U, "42", 40U)); // Before its sink is known
    EXPECT_TRUE(tracker.view().empty());
    tracker.updateSink(sink(1U, "speakers"));
    tracker.updateSink(sink(2U, "headset"));
    tracker.setDefaultSink("headset");
    auto second = stream(11U, 1U, "42", 80U);
    second.bMuted = true;
    second.bCorked = true;
    tracker.updateStream(second);
    tracker.updateStream(stream(12U, 2U, "42"));

    const MixerView view = tracker.view();
    ASSERT_EQ(view.size(), 2U);
    EXPECT_TRUE(view.at("headset").bDefault);
    EXPECT_FALSE(view.at("speakers").bDefault);
    ASSERT_EQ(view.at("speakers").sessions.size(), 1U);
    ASSERT_EQ(view.at("headset").sessions.size(), 1U);
    const SessionView &session = view.at("speakers").sessions.begin()->second;
    EXPECT_EQ(session.streams, (std::vector<uint32_t>{ 10U, 11U }));
    EXPECT_NEAR(session.volume, 0.8f, 0.001f);
    EXPECT_FALSE(session.bMuted) << "one stream still sounds";
    EXPECT_TRUE(session.bActive);
}

TEST(PulseObjectTrackerTest, RemovalBeatsAnAnswerUnderWay)
{
    PulseObjectTracker tracker;
    tracker.updateSink(sink(1U, "speakers"));
    tracker.updateStream(stream(10U, 1U, "42"));
    tracker.removeStream(10U);
    tracker.updateStream(stream(10U, 1U, "42"));
    EXPECT_TRUE(tracker.view().at("speakers").sessions.empty());
    tracker.streamAnnounced(10U); // The index is used again
    tracker.updateStream(stream(10U, 1U, "42"));
    EXPECT_EQ(tracker.view().at("speakers").sessions.size(), 1U);
    tracker.removeSink(1U);
    tracker.updateSink(sink(1U, "speakers"));
    EXPECT_TRUE(tracker.view().empty());
}

TEST(PulseObjectTrackerTest, RemembersOnlyRecentRemovals)
{
    PulseObjectTracker tracker;
    tracker.updateSink(sink(1U, "speakers"));
    for (uint32_t index = 10U; index < 1010U; index++)
    {
        tracker.removeStream(index);
    }
    tracker.updateStream(stream(1009U, 1U, "42")); // Just removed: a late answer
    EXPECT_TRUE(tracker.view().at("speakers").sessions.empty());
    tracker.updateStream(stream(10U, 1U, "42")); // Long forgotten
    EXPECT_EQ(tracker.view().at("speakers").sessions.size(), 1U);
}

TEST(PulseObjectTrackerTest, KeepsDevicesWithTheSameNameApart)
{
    PulseObjectTracker tracker;
    tracker.updateSink(sink(1U, "speakers"));
    tracker.updateSink(sink(2U, "speakers"));
    tracker.setDefaultSink("speakers");
    const MixerView view = tracker.view();
    ASSERT_EQ(view.size(), 2U);
    EXPECT_TRUE(view.at("speakers").bDefault);
    EXPECT_FALSE(view.at("speakers#2").bDefault);
}

namespace
{

void
pushSteps(PulseMeterBuffer &buffer, std::initializer_list<float> levels)
{
    for (const float level : levels)
    {
        for (size_t i = 0; i < kMeterValuesPerStep; i++)
        {
            buffer.push(i == 2U ? level : 0.0f);
        }
    }
}

} // namespace

TEST(PulseMeterBufferTest, PlaysOutBurstsOneStepAtATime)
{
    PulseMeterBuffer buffer;
    pushSteps(buffer, { 0.1f, -0.2f });
    EXPECT_FLOAT_EQ(buffer.take(25ms), 0.1f);
    EXPECT_FLOAT_EQ(buffer.take(25ms), 0.2f);
    for (int i = 0; i < 60; i++)
    {
        EXPECT_FLOAT_EQ(buffer.take(25ms), 0.2f) << "a late burst doesn't make the meter flicker";
    }
    EXPECT_FLOAT_EQ(buffer.take(25ms), 0.0f) << "nothing for very long";
}

TEST(PulseMeterBufferTest, SlowReadersGetTheLoudestValue)
{
    PulseMeterBuffer buffer;
    pushSteps(buffer, { 0.1f, 0.9f, 0.2f, 0.3f });
    EXPECT_FLOAT_EQ(buffer.take(100ms), 0.9f);

    pushSteps(buffer, { 0.8f });
    for (int i = 0; i < 1000; i++)
    {
        pushSteps(buffer, { 0.1f });
    }
    EXPECT_FLOAT_EQ(buffer.take(25ms), 0.8f) << "nothing loud is lost, however late";
    const float nan = std::numeric_limits<float>::quiet_NaN();
    pushSteps(buffer, { nan, std::numeric_limits<float>::infinity() });
    for (int i = 0; i < 20; i++)
    {
        EXPECT_LE(buffer.take(25ms), 0.1f);
    }
}

TEST(PulseStreamPolicyTest, AnAppWithoutANameIsCalledAfterItsProcess)
{
    StreamProperties p;
    p.processId = "42";
    EXPECT_EQ(identifyApp(p).name, "PID 42");

    // Without the app's own word, PipeWire's counts.
    p.processId.clear();
    p.peerProcessId = "43";
    EXPECT_EQ(identifyApp(p).name, "PID 43");
    EXPECT_EQ(identifyApp(p).processId, 43U);
}

TEST(PulseStreamPolicyTest, OnlyAWholeAlsaPluginNameIsUnpacked)
{
    EXPECT_EQ(stripAlsaPluginName("ALSA plug-in [mpg123]"), "mpg123");
    EXPECT_EQ(stripAlsaPluginName("ALSA plug-in [mpg123"), "ALSA plug-in [mpg123");
    EXPECT_EQ(stripAlsaPluginName("ALSA plug-in []"), "ALSA plug-in []");
}

TEST(PulseObjectTrackerTest, NamesADeviceByWhatItKnows)
{
    PulseObjectTracker tracker;
    SinkInfo plain = sink(1U, "alsa_output");
    plain.description.clear();
    SinkInfo nameless = sink(2U, "");
    nameless.description.clear();
    tracker.updateSink(plain);
    tracker.updateSink(nameless);
    tracker.setDefaultSink("");

    const auto view = tracker.view();
    ASSERT_EQ(view.size(), 2U);
    EXPECT_EQ(view.at("alsa_output").name, "alsa_output");
    EXPECT_EQ(view.at("").name, "Unknown device");
    EXPECT_FALSE(view.at("").bDefault) << "no default sink, not one without a name";
}

TEST(PulseObjectTrackerTest, OneStreamWithAVolumeMakesAnAppsVolumeWritable)
{
    PulseObjectTracker tracker;
    tracker.updateSink(sink(1U, "out"));
    StreamInfo silent = stream(1U, 1U, "10");
    silent.channels.clear();
    tracker.updateStream(silent);
    EXPECT_FALSE(tracker.view().at("out").sessions.begin()->second.bWritable);

    StreamInfo fixed = stream(2U, 1U, "10");
    fixed.bVolumeWritable = false;
    tracker.updateStream(fixed);
    EXPECT_FALSE(tracker.view().at("out").sessions.begin()->second.bWritable);

    tracker.updateStream(stream(3U, 1U, "10"));
    const auto view = tracker.view();
    ASSERT_EQ(view.at("out").sessions.size(), 1U);
    EXPECT_TRUE(view.at("out").sessions.begin()->second.bWritable);
}
