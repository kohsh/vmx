#include "SessionStateCache.h"

#include <gtest/gtest.h>

#include <atomic>
#include <string>
#include <thread>
#include <vector>

using vmx::SessionSettings;
using vmx::SessionStateCache;

TEST(SessionStateCacheTest, ReturnsDefaultSettingsWhenAbsent)
{
    SessionStateCache cache;
    const SessionSettings s = cache.lookup(1234, "com.example.app");
    EXPECT_FLOAT_EQ(s.volume, 1.0f);
    EXPECT_FALSE(s.bMuted);
}

TEST(SessionStateCacheTest, PrefersPidMatchOverAppKeyFallback)
{
    SessionStateCache cache;
    cache.updateVolume(100, "com.example.browser", 0.3f);
    cache.updateVolume(200, "com.example.browser", 0.8f);

    EXPECT_FLOAT_EQ(cache.lookup(100, "com.example.browser").volume, 0.3f);
    EXPECT_FLOAT_EQ(cache.lookup(200, "com.example.browser").volume, 0.8f);
}

TEST(SessionStateCacheTest, FallsBackToAppKeyWhenNewPidAppears)
{
    SessionStateCache cache;
    cache.updateVolume(100, "com.example.music", 0.45f);
    cache.updateMute(100, "com.example.music", true);

    const SessionSettings inherited = cache.lookup(999, "com.example.music");
    EXPECT_FLOAT_EQ(inherited.volume, 0.45f);
    EXPECT_TRUE(inherited.bMuted);
}

TEST(SessionStateCacheTest, IndependentVolumeAndMuteUpdatesPreserveOtherField)
{
    SessionStateCache cache;
    cache.updateVolume(42, "com.example.chat", 0.6f);
    cache.updateMute(42, "com.example.chat", true);
    cache.updateVolume(42, "com.example.chat", 0.25f);

    const SessionSettings s = cache.lookup(42, "com.example.chat");
    EXPECT_FLOAT_EQ(s.volume, 0.25f);
    EXPECT_TRUE(s.bMuted);
}

TEST(SessionStateCacheTest, ConcurrentReadsAndWritesAreThreadSafe)
{
    SessionStateCache cache;
    std::atomic<bool> stop{false};

    std::vector<std::thread> threads;
    for (uint32_t t = 0; t < 4; ++t)
    {
        threads.emplace_back([&, t]()
        {
            const std::string key = "com.example.worker." + std::to_string(t);
            for (int i = 0; i < 500; ++i)
            {
                cache.updateVolume(1000 + t, key, static_cast<float>(i % 100) / 100.0f);
                cache.updateMute(1000 + t, key, (i % 2) == 0);
            }
        });
    }

    std::thread reader([&]()
    {
        while (!stop.load(std::memory_order_relaxed))
        {
            for (uint32_t t = 0; t < 4; ++t)
            {
                const auto s = cache.lookup(1000 + t, "com.example.worker." + std::to_string(t));
                EXPECT_GE(s.volume, 0.0f);
                EXPECT_LE(s.volume, 1.0f);
            }
        }
    });

    for (auto &th : threads)
    {
        th.join();
    }
    stop.store(true, std::memory_order_relaxed);
    reader.join();
}

TEST(SessionStateCacheTest, WorksWithOnlyOneOfTheTwoKeys)
{
    SessionStateCache cache;
    cache.updateVolume(0U, "app", 0.3F);
    cache.updateMute(0U, "app", true);
    cache.updateVolume(7U, "", 0.6F);
    cache.updateMute(7U, "", true);

    EXPECT_FLOAT_EQ(cache.lookup(0U, "app").volume, 0.3F);
    EXPECT_TRUE(cache.lookup(0U, "app").bMuted);
    EXPECT_FLOAT_EQ(cache.lookup(7U, "").volume, 0.6F);
    EXPECT_TRUE(cache.lookup(7U, "").bMuted);
    EXPECT_FALSE(cache.find(0U, "").has_value()) << "no key, nothing stored under it";
}
