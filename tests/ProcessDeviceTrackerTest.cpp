#include "ProcessDeviceTracker.h"

#include <gtest/gtest.h>

#include <cstdint>

using vmx::ProcessDeviceTracker;

TEST(ProcessDeviceTrackerTest, IgnoresIdleProcessesThatNeverAttachedToADevice)
{
    ProcessDeviceTracker<uint32_t, uint32_t> tracker;

    const auto result = tracker.resolve(
        /*activeProcesses=*/{ 100u, 200u },
        /*currentProcessDevices=*/{},
        /*knownDevices=*/{ 1u },
        /*defaultDeviceId=*/1u
    );

    EXPECT_TRUE(result.empty());
}

TEST(ProcessDeviceTrackerTest, RetainsLastDeviceWhenPausedProcessDetaches)
{
    ProcessDeviceTracker<uint32_t, uint32_t> tracker;

    // Playing on device 1
    auto result = tracker.resolve(
        /*activeProcesses=*/{ 100u },
        /*currentProcessDevices=*/{ { 100u, { 1u } } },
        /*knownDevices=*/{ 1u, 2u },
        /*defaultDeviceId=*/1u
    );
    ASSERT_EQ(result.size(), 1u);
    EXPECT_EQ(result.at(1u), (std::set<uint32_t>{ 100u }));

    // Paused: process still alive in process list, but output device list is empty
    result = tracker.resolve(
        /*activeProcesses=*/{ 100u },
        /*currentProcessDevices=*/{},
        /*knownDevices=*/{ 1u, 2u },
        /*defaultDeviceId=*/1u
    );
    ASSERT_EQ(result.size(), 1u);
    EXPECT_EQ(result.at(1u), (std::set<uint32_t>{ 100u }));

    // Unpaused: resumes on device 1
    result = tracker.resolve(
        /*activeProcesses=*/{ 100u },
        /*currentProcessDevices=*/{ { 100u, { 1u } } },
        /*knownDevices=*/{ 1u, 2u },
        /*defaultDeviceId=*/1u
    );
    ASSERT_EQ(result.size(), 1u);
    EXPECT_EQ(result.at(1u), (std::set<uint32_t>{ 100u }));
}

TEST(ProcessDeviceTrackerTest, DropsProcessWhenItExits)
{
    ProcessDeviceTracker<uint32_t, uint32_t> tracker;

    (void)tracker.resolve(
        { 100u },
        { { 100u, { 1u } } },
        { 1u },
        1u
    );

    // Process exits (no longer in activeProcesses)
    const auto result = tracker.resolve(
        {},
        {},
        { 1u },
        1u
    );
    EXPECT_TRUE(result.empty());

    // If the same ID ever reappears without attaching to a device, it is not retained
    const auto reopenedIdle = tracker.resolve(
        { 100u },
        {},
        { 1u },
        1u
    );
    EXPECT_TRUE(reopenedIdle.empty());
}

TEST(ProcessDeviceTrackerTest, MigratesRetainedPausedProcessWhenDefaultDeviceChanges)
{
    ProcessDeviceTracker<uint32_t, uint32_t> tracker;

    // Proc 100 plays on default device 1; proc 200 plays on non-default device 3
    (void)tracker.resolve(
        { 100u, 200u },
        { { 100u, { 1u } }, { 200u, { 3u } } },
        { 1u, 2u, 3u },
        1u
    );

    // Both pause and detach, while system default switches from device 1 -> device 2
    const auto result = tracker.resolve(
        { 100u, 200u },
        {},
        { 1u, 2u, 3u },
        2u
    );

    EXPECT_FALSE(result.contains(1u));
    ASSERT_TRUE(result.contains(2u));
    EXPECT_EQ(result.at(2u), (std::set<uint32_t>{ 100u }));
    ASSERT_TRUE(result.contains(3u));
    EXPECT_EQ(result.at(3u), (std::set<uint32_t>{ 200u }));
}

TEST(ProcessDeviceTrackerTest, PrunesUnpluggedNonDefaultDeviceForPausedProcess)
{
    ProcessDeviceTracker<uint32_t, uint32_t> tracker;

    (void)tracker.resolve(
        { 100u },
        { { 100u, { 3u } } },
        { 1u, 3u },
        1u
    );

    // Process pauses and device 3 is unplugged
    const auto result = tracker.resolve(
        { 100u },
        {},
        { 1u },
        1u
    );
    EXPECT_TRUE(result.empty());
}

TEST(ProcessDeviceTrackerTest, MovesProcessWhenItExplicitlySwitchesOutputDevice)
{
    ProcessDeviceTracker<uint32_t, uint32_t> tracker;

    (void)tracker.resolve(
        { 100u },
        { { 100u, { 1u } } },
        { 1u, 2u },
        1u
    );

    const auto result = tracker.resolve(
        { 100u },
        { { 100u, { 2u } } },
        { 1u, 2u },
        1u
    );
    EXPECT_FALSE(result.contains(1u));
    ASSERT_TRUE(result.contains(2u));
    EXPECT_EQ(result.at(2u), (std::set<uint32_t>{ 100u }));
}

TEST(ProcessDeviceTrackerTest, PinnedIdleProcessSitsOnItsPinnedDevice)
{
    ProcessDeviceTracker<uint32_t, uint32_t> tracker;

    // Never attached to any device, but pinned to device 2: present anyway.
    auto result = tracker.resolve(
        /*activeProcesses=*/{ 100u, 200u },
        /*currentProcessDevices=*/{},
        /*knownDevices=*/{ 1u, 2u },
        /*defaultDeviceId=*/1u,
        /*pinnedProcesses=*/{ { 100u, 2u } }
    );
    ASSERT_EQ(result.size(), 1u);
    EXPECT_EQ(result.at(2u), (std::set<uint32_t>{ 100u }));

    // The pin moves (sound effects now play on device 1): so does the process.
    result = tracker.resolve({ 100u }, {}, { 1u, 2u }, 1u, { { 100u, 1u } });
    ASSERT_EQ(result.size(), 1u);
    EXPECT_EQ(result.at(1u), (std::set<uint32_t>{ 100u }));
}

TEST(ProcessDeviceTrackerTest, PinnedProcessFollowsTheDevicesItActuallyUses)
{
    ProcessDeviceTracker<uint32_t, uint32_t> tracker;

    // Playing on device 1 while pinned to device 2: it is on device 1.
    auto result = tracker.resolve({ 100u }, { { 100u, { 1u } } }, { 1u, 2u }, 1u, { { 100u, 2u } });
    ASSERT_EQ(result.size(), 1u);
    EXPECT_EQ(result.at(1u), (std::set<uint32_t>{ 100u }));

    // Idle again: back on its pinned device.
    result = tracker.resolve({ 100u }, {}, { 1u, 2u }, 1u, { { 100u, 2u } });
    ASSERT_EQ(result.size(), 1u);
    EXPECT_EQ(result.at(2u), (std::set<uint32_t>{ 100u }));
}

TEST(ProcessDeviceTrackerTest, PinToAnUnknownDeviceIsIgnored)
{
    ProcessDeviceTracker<uint32_t, uint32_t> tracker;

    const auto result = tracker.resolve({ 100u }, {}, { 1u }, 1u, { { 100u, 9u } });
    EXPECT_TRUE(result.empty());
}

TEST(ProcessDeviceTrackerTest, APausedProcessStaysWhenTheDefaultDeviceIsNotInTheList)
{
    ProcessDeviceTracker<uint32_t, uint32_t> tracker;
    ASSERT_TRUE(tracker.resolve({ 1U }, { { 1U, { 10U } } }, { 10U, 20U }, 10U).contains(10U));

    // The system names a default that isn't among the devices (yet), then none at all.
    EXPECT_TRUE(tracker.resolve({ 1U }, {}, { 10U, 20U }, 99U).at(10U).contains(1U));
    EXPECT_TRUE(tracker.resolve({ 1U }, {}, { 10U, 20U }, std::nullopt).at(10U).contains(1U));
}
