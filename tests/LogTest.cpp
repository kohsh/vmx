#include "TestHelpers.h"
#include <vmx/Log.h>

#if defined(__APPLE__)
#include "MacOSAudioSession.h"
#include "MacOSProcessTap.h"
#endif

#include <mutex>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

using ::testing::_;
using ::testing::NiceMock;
using ::testing::Throw;
using vmx::LogLevel;
using vmx::logMessage;
using vmx::setLogHandler;
using vmx::test::FakeAudioDevice;
using vmx::test::FakeAudioSession;
using vmx::test::FakeVolumeMixer;
using vmx::test::MockSessionObserver;
using vmx::test::flushDispatcher;

namespace
{

struct ScopedLogReset
{
    ~ScopedLogReset() { setLogHandler(nullptr); }
};

} // namespace

TEST(LogTest, DeliversMessagesWhenHandlerIsRegistered)
{
    ScopedLogReset reset;
    std::mutex mutex;
    struct Entry
    {
        LogLevel level;
        std::string component;
        std::string message;
    };
    std::vector<Entry> entries;

    setLogHandler([&](LogLevel level, const std::string &component, const std::string &message)
    {
        std::lock_guard<std::mutex> lock(mutex);
        entries.push_back({ level, component, message });
    });

    logMessage(LogLevel::Info, "TestComp", "hello");
    logMessage(LogLevel::Warning, "TestComp", "caution");

    ASSERT_EQ(entries.size(), 2u);
    EXPECT_EQ(entries[0].level, LogLevel::Info);
    EXPECT_EQ(entries[0].component, "TestComp");
    EXPECT_EQ(entries[0].message, "hello");
    EXPECT_EQ(entries[1].level, LogLevel::Warning);
    EXPECT_EQ(entries[1].message, "caution");

    setLogHandler(nullptr);
    logMessage(LogLevel::Error, "TestComp", "ignored");
    EXPECT_EQ(entries.size(), 2u);
}

TEST(LogTest, SwallowsExceptionsFromUserLogHandler)
{
    ScopedLogReset reset;
    setLogHandler([](LogLevel, const std::string &, const std::string &)
    {
        throw std::runtime_error("log sink failure");
    });

    EXPECT_NO_THROW(logMessage(LogLevel::Error, "TestComp", "msg"));
}

TEST(LogTest, LogsErrorWhenObserverCallbackThrows)
{
    ScopedLogReset reset;
    std::mutex mutex;
    std::vector<std::string> errors;

    setLogHandler([&](LogLevel level, const std::string &component, const std::string &message)
    {
        if (level == LogLevel::Error && component == "Observer")
        {
            std::lock_guard<std::mutex> lock(mutex);
            errors.push_back(message);
        }
    });

    auto session = std::make_shared<FakeAudioSession>();
    auto obs = std::make_shared<NiceMock<MockSessionObserver>>();
    EXPECT_CALL(*obs, onVolumeChange(_)).WillOnce(Throw(std::runtime_error("boom")));

    session->addObserver(obs, false);
    session->changeVolume(0.75f);
    flushDispatcher();

    std::lock_guard<std::mutex> lock(mutex);
    ASSERT_EQ(errors.size(), 1u);
    EXPECT_NE(errors[0].find("boom"), std::string::npos);
}

TEST(LogTest, LogsInfoWhenNullObserverIsRegistered)
{
    ScopedLogReset reset;
    std::mutex mutex;
    std::vector<std::pair<std::string, std::string>> infoLogs;

    setLogHandler([&](LogLevel level, const std::string &component, const std::string &message)
    {
        if (level == LogLevel::Info)
        {
            std::lock_guard<std::mutex> lock(mutex);
            infoLogs.emplace_back(component, message);
        }
    });

    auto session = std::make_shared<FakeAudioSession>();
    auto device = std::make_shared<FakeAudioDevice>();
    auto mixer = std::make_shared<FakeVolumeMixer>();

    session->addObserver(nullptr, true);
    device->addObserver(nullptr, true);
    mixer->addObserver(nullptr, true);

    std::lock_guard<std::mutex> lock(mutex);
    ASSERT_EQ(infoLogs.size(), 3u);
    EXPECT_EQ(infoLogs[0].first, "AudioSession");
    EXPECT_EQ(infoLogs[1].first, "AudioDevice");
    EXPECT_EQ(infoLogs[2].first, "VolumeMixer");
}

#if defined(__APPLE__)
TEST(LogTest, LogsInfoWhenMacOSProcessTapIsUnavailable)
{
    ScopedLogReset reset;
    std::mutex mutex;
    std::vector<std::pair<std::string, std::string>> infoLogs;

    setLogHandler([&](LogLevel level, const std::string &component, const std::string &message)
    {
        if (level == LogLevel::Info)
        {
            std::lock_guard<std::mutex> lock(mutex);
            infoLogs.emplace_back(component, message);
        }
    });

    auto session = std::make_shared<vmx::MacOSAudioSession>(
        kAudioObjectUnknown,
        kAudioObjectUnknown,
        "",
        nullptr
    );

    EXPECT_EQ(session->getControlCapability(), vmx::AudioSession::ControlCapability::Unsupported);
    EXPECT_FALSE(session->canControlVolume());

    std::lock_guard<std::mutex> lock(mutex);
    bool sawTapInfo = false;
    bool sawSessionUnavailableInfo = false;
    for (const auto &entry : infoLogs)
    {
        if (entry.first == "MacOSProcessTap")
        {
            sawTapInfo = true;
        }
        if (entry.first == "MacOSAudioSession" &&
            entry.second.find("Per-app process tap is unavailable") != std::string::npos)
        {
            sawSessionUnavailableInfo = true;
        }
    }
    EXPECT_TRUE(sawTapInfo);
    EXPECT_TRUE(sawSessionUnavailableInfo);
}
#endif
