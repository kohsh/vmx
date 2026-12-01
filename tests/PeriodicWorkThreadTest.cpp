#include "PeriodicWorkThread.h"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <thread>

TEST(PeriodicWorkThreadTest, ZeroPeriodRemainsPaused)
{
    std::atomic<int> ticks{0};
    vmx::PeriodicWorkThread worker(
        [&ticks]() { ticks.fetch_add(1, std::memory_order_relaxed); },
        std::chrono::milliseconds(0)
    );

    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    EXPECT_EQ(ticks.load(), 0);
}

TEST(PeriodicWorkThreadTest, NonZeroPeriodInvokesRepeatedlyAndCanPauseAgain)
{
    std::atomic<int> ticks{0};
    vmx::PeriodicWorkThread worker(
        [&ticks]() { ticks.fetch_add(1, std::memory_order_relaxed); },
        std::chrono::milliseconds(0)
    );

    worker.changePeriod(std::chrono::milliseconds(10));
    std::this_thread::sleep_for(std::chrono::milliseconds(65));
    EXPECT_GE(ticks.load(), 2);

    worker.changePeriod(std::chrono::milliseconds(0));
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    const int pausedCount = ticks.load();
    std::this_thread::sleep_for(std::chrono::milliseconds(40));
    EXPECT_EQ(ticks.load(), pausedCount);
}

TEST(PeriodicWorkThreadTest, StopPreventsFurtherInvocations)
{
    std::atomic<int> ticks{0};
    vmx::PeriodicWorkThread worker(
        [&ticks]() { ticks.fetch_add(1, std::memory_order_relaxed); },
        std::chrono::milliseconds(10)
    );

    std::this_thread::sleep_for(std::chrono::milliseconds(35));
    worker.stop();
    const int stoppedCount = ticks.load();
    std::this_thread::sleep_for(std::chrono::milliseconds(35));
    EXPECT_EQ(ticks.load(), stoppedCount);
}
