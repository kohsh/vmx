#include "TestHelpers.h"
#include <vmx/Log.h>

#include <mutex>
#include <stdexcept>
#include <string>
#include <vector>

using ::testing::_;
using ::testing::NiceMock;
using ::testing::Throw;
using vmx::LogLevel;
using vmx::logMessage;
using vmx::setLogHandler;
using vmx::test::FakeAudioSession;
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
