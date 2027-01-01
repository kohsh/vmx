/* ==== Test Includes ====================================================== */
#include "MacOSAudioSession.h"
#include "MacOSFakeCoreAudio.h"
#include "MacOSProcessPolicy.h"
#include "SystemSounds.h"
#include "TestHelpers.h"
#include <vmx/Log.h>

/* ==== GoogleTest Includes ================================================ */
#include <gmock/gmock.h>
#include <gtest/gtest.h>

/* ==== Standard Library Includes ========================================== */
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <limits>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

/* ==== Operating System Includes ========================================== */
#include <unistd.h>

namespace
{

using ::testing::_;
using ::testing::NiceMock;
using vmx::AudioSession;
using vmx::LogLevel;
using vmx::MacOSAudioSession;
using vmx::MacOSProcessTap;
using vmx::MacOSSessionStateCache;
using vmx::VolumeMemory;
using vmx::test::FakeCoreAudio;
using vmx::test::LogCounter;
using vmx::test::MockSessionObserver;
using vmx::test::flushDispatcher;

constexpr AudioDeviceID kDevId = 10;
constexpr AudioObjectID kProcId = 100;

struct ScopedLogHandler
{
    explicit ScopedLogHandler(vmx::LogHandler handler) { vmx::setLogHandler(std::move(handler)); }
    ~ScopedLogHandler() { vmx::setLogHandler(nullptr); }
};

struct TempVolumeFile
{
    std::filesystem::path path;

    TempVolumeFile()
      : path(std::filesystem::temp_directory_path() /
             (std::string("vmx-macos-session-") +
              ::testing::UnitTest::GetInstance()->current_test_info()->name() +
              "-" + std::to_string(getpid()) + ".txt"))
    {
        std::error_code ec;
        std::filesystem::remove(path, ec);
    }

    ~TempVolumeFile()
    {
        std::error_code ec;
        std::filesystem::remove(path, ec);
        std::filesystem::remove(path.string() + ".tmp", ec);
    }
};

TEST(MacOSAudioSessionTest, IdentityFromPidBundleIdAndMissingPid)
{
    FakeCoreAudio fake;
    fake.addOutputDevice(kDevId, "uid-1", "Speakers", 2);
    fake.addProcess(kProcId, 1054321, "com.example.MusicPlayer", { kDevId }, 1);

    {
        auto session = std::make_shared<MacOSAudioSession>(kProcId, kDevId, "uid-1", nullptr, nullptr, fake.api());
        EXPECT_EQ(session->getId(), "100");
        EXPECT_EQ(session->getObjectId(), kProcId);
        EXPECT_EQ(session->getProcessId(), 1054321u);
        EXPECT_EQ(session->getName(), "MusicPlayer");
        EXPECT_FALSE(session->isSystemSounds());
    }

    // Missing PID and missing bundle ID fall back to "PID 0"
    constexpr AudioObjectID kUnknownProc = 101;
    {
        auto session = std::make_shared<MacOSAudioSession>(kUnknownProc, kDevId, "uid-1", nullptr, nullptr, fake.api());
        EXPECT_EQ(session->getProcessId(), 0u);
        EXPECT_EQ(session->getName(), "PID 0");
    }

    // Current test process resolves its real executable basename
    constexpr AudioObjectID kSelfProc = 102;
    const pid_t selfPid = getpid();
    fake.addProcess(kSelfProc, selfPid, "", { kDevId }, 1);
    {
        auto session = std::make_shared<MacOSAudioSession>(kSelfProc, kDevId, "uid-1", nullptr, nullptr, fake.api());
        const auto expected = vmx::resolveMacOSProcessIdentity(
            vmx::macos::getProcessExecutablePath(selfPid), "", static_cast<uint32_t>(selfPid));
        EXPECT_EQ(session->getProcessId(), static_cast<uint32_t>(selfPid));
        EXPECT_EQ(session->getName(), expected.name);
        EXPECT_EQ(session->getIconPath(), expected.iconPath);
    }

    EXPECT_EQ(fake.listenerCount(), 0u);
    EXPECT_EQ(fake.liveTapCount(), 0u);
}

TEST(MacOSAudioSessionTest, RecognizesSystemSoundsDaemon)
{
    FakeCoreAudio fake;
    fake.addOutputDevice(kDevId, "uid-1", "Speakers", 2);
    fake.addProcess(kProcId, 1054322, "com.apple.systemsoundserverd", { kDevId }, 0);

    {
        auto session = std::make_shared<MacOSAudioSession>(kProcId, kDevId, "uid-1", nullptr, nullptr, fake.api());
        EXPECT_TRUE(session->isSystemSounds());
        EXPECT_EQ(session->getName(), std::string(vmx::kSystemSoundsName));

        std::error_code ec;
        const std::string expectedIcon = std::filesystem::exists(vmx::kMacOSSystemSoundsIconPath, ec)
            ? std::string(vmx::kMacOSSystemSoundsIconPath)
            : std::string();
        EXPECT_EQ(session->getIconPath(), expectedIcon);
    }

    EXPECT_EQ(fake.listenerCount(), 0u);
    EXPECT_EQ(fake.liveTapCount(), 0u);
}

TEST(MacOSAudioSessionTest, ResolvesWebKitHelperBundleId)
{
    FakeCoreAudio fake;
    fake.addOutputDevice(kDevId, "uid-1", "Speakers", 2);

    // WebKit helper with no resolvable responsible host falls back to bundle ID suffix
    fake.addProcess(kProcId, 1054323, "com.apple.WebKit.WebContent", { kDevId }, 1);
    {
        auto session = std::make_shared<MacOSAudioSession>(kProcId, kDevId, "uid-1", nullptr, nullptr, fake.api());
        EXPECT_EQ(session->getName(), "WebContent");
        EXPECT_EQ(session->getProcessId(), 1054323u);
    }

    // WebKit helper using the current test process PID exercises responsible-process lookup
    constexpr AudioObjectID kWebKitSelf = 101;
    const pid_t selfPid = getpid();
    fake.addProcess(kWebKitSelf, selfPid, "com.apple.WebKit.GPU", { kDevId }, 1);
    {
        auto session = std::make_shared<MacOSAudioSession>(kWebKitSelf, kDevId, "uid-1", nullptr, nullptr, fake.api());
        const auto responsible = vmx::macos::getResponsibleProcess(selfPid);
        const std::string responsiblePath = responsible ? responsible->second : std::string();
        const auto expected = vmx::resolveMacOSProcessIdentity(
            vmx::macos::getProcessExecutablePath(selfPid),
            "com.apple.WebKit.GPU",
            static_cast<uint32_t>(selfPid),
            responsiblePath
        );
        EXPECT_EQ(session->getName(), expected.name);
        EXPECT_EQ(session->getIconPath(), expected.iconPath);
        if (expected.bResolvedFromResponsibleApp && responsible && responsible->first > 0)
        {
            EXPECT_EQ(session->getProcessId(), static_cast<uint32_t>(responsible->first));
        }
        else
        {
            EXPECT_EQ(session->getProcessId(), static_cast<uint32_t>(selfPid));
        }
    }

    EXPECT_EQ(fake.listenerCount(), 0u);
    EXPECT_EQ(fake.liveTapCount(), 0u);
}

TEST(MacOSAudioSessionTest, StateFromIsRunningOutputIsRunningOrNeither)
{
    FakeCoreAudio fake;
    fake.addOutputDevice(kDevId, "uid-1", "Speakers", 2);

    // IsRunningOutput present and takes precedence over IsRunning
    fake.addProcess(100, 1001001, "com.example.App", { kDevId }, 1);
    fake.setProperty<UInt32>(100, kAudioProcessPropertyIsRunning, kAudioObjectPropertyScopeGlobal, 0u,
        kAudioObjectPropertyElementMain, false);
    {
        auto session = std::make_shared<MacOSAudioSession>(100, kDevId, "uid-1", nullptr, nullptr, fake.api());
        EXPECT_EQ(session->getState(), AudioSession::State::Active);

        fake.setProperty<UInt32>(100, kAudioProcessPropertyIsRunningOutput, kAudioObjectPropertyScopeGlobal, 0u,
            kAudioObjectPropertyElementMain, false);
        fake.setProperty<UInt32>(100, kAudioProcessPropertyIsRunning, kAudioObjectPropertyScopeGlobal, 1u,
            kAudioObjectPropertyElementMain, false);
        session->refreshState();
        EXPECT_EQ(session->getState(), AudioSession::State::Inactive);
    }

    // Only IsRunning present
    fake.setProperty<pid_t>(101, kAudioProcessPropertyPID, kAudioObjectPropertyScopeGlobal, 1001002,
        kAudioObjectPropertyElementMain, false);
    fake.setProperty<UInt32>(101, kAudioProcessPropertyIsRunning, kAudioObjectPropertyScopeGlobal, 1u,
        kAudioObjectPropertyElementMain, false);
    {
        auto session = std::make_shared<MacOSAudioSession>(101, kDevId, "uid-1", nullptr, nullptr, fake.api());
        EXPECT_EQ(session->getState(), AudioSession::State::Active);

        fake.setProperty<UInt32>(101, kAudioProcessPropertyIsRunning, kAudioObjectPropertyScopeGlobal, 0u,
            kAudioObjectPropertyElementMain, false);
        session->refreshState();
        EXPECT_EQ(session->getState(), AudioSession::State::Inactive);
    }

    // Neither property present -> State::Unknown
    fake.setProperty<pid_t>(102, kAudioProcessPropertyPID, kAudioObjectPropertyScopeGlobal, 1001003,
        kAudioObjectPropertyElementMain, false);
    {
        auto session = std::make_shared<MacOSAudioSession>(102, kDevId, "uid-1", nullptr, nullptr, fake.api());
        EXPECT_EQ(session->getState(), AudioSession::State::Unknown);
    }

    EXPECT_EQ(fake.listenerCount(), 0u);
    EXPECT_EQ(fake.liveTapCount(), 0u);
}

TEST(MacOSAudioSessionTest, VolumeAndMuteWithoutTapAndWithLiveTap)
{
    // Tap creation failure -> Unsupported, read-only
    {
        FakeCoreAudio fake;
        fake.addOutputDevice(kDevId, "uid-1", "Speakers", 2);
        fake.addProcess(kProcId, 1001001, "com.example.App", { kDevId }, 1);
        fake.setCreateTapError(kAudioHardwareUnspecifiedError);

        auto session = std::make_shared<MacOSAudioSession>(kProcId, kDevId, "uid-1", nullptr, nullptr, fake.api());
        EXPECT_EQ(session->getControlCapability(), AudioSession::ControlCapability::Unsupported);
        EXPECT_FALSE(session->canControlVolume());
        EXPECT_FALSE(session->changeVolume(0.5f));
        EXPECT_FALSE(session->changeMute(true));
        EXPECT_FLOAT_EQ(session->peakSample(), 0.0f);
    }

    // Aggregate device creation failure -> Unsupported and tap cleaned up without leaking
    {
        FakeCoreAudio fake;
        fake.addOutputDevice(kDevId, "uid-1", "Speakers", 2);
        fake.addProcess(kProcId, 1001001, "com.example.App", { kDevId }, 1);
        fake.setCreateAggregateError(kAudioHardwareUnspecifiedError);

        {
            auto session = std::make_shared<MacOSAudioSession>(kProcId, kDevId, "uid-1", nullptr, nullptr, fake.api());
            EXPECT_EQ(session->getControlCapability(), AudioSession::ControlCapability::Unsupported);
            EXPECT_EQ(fake.liveTapCount(), 0u);
            EXPECT_EQ(fake.liveAggregateCount(), 0u);
        }
        EXPECT_EQ(fake.listenerCount(), 0u);
    }

    // Live tap: volume and mute scale processed audio and peak
    {
        FakeCoreAudio fake;
        fake.addOutputDevice(kDevId, "uid-1", "Speakers", 2);
        fake.addProcess(kProcId, 1001001, "com.example.App", { kDevId }, 1);

        {
            auto session = std::make_shared<MacOSAudioSession>(kProcId, kDevId, "uid-1", nullptr, nullptr, fake.api());
            ASSERT_EQ(fake.liveTapCount(), 1u);
            ASSERT_EQ(fake.liveAggregateCount(), 1u);
            const AudioDeviceID aggId = fake.liveAggregateIds().front();

            // Prime process-wide authorization if needed, then clear initial peak.
            if (!MacOSProcessTap::isProcessAuthorized())
            {
                ASSERT_TRUE(fake.runIOProc(aggId, { 0.1f, 0.1f }));
                (void)session->peakSample();
            }

            EXPECT_TRUE(session->changeVolume(0.5f));
            EXPECT_FLOAT_EQ(session->getVolume(), 0.5f);
            EXPECT_TRUE(session->changeVolume(1.5f));
            EXPECT_FLOAT_EQ(session->getVolume(), 1.0f);
            EXPECT_TRUE(session->changeVolume(0.5f));

            // Feed enough frames for the 128-frame gain ramper to settle at 0.5.
            std::vector<float> output;
            ASSERT_TRUE(fake.runIOProc(aggId, std::vector<float>(512, 0.8f), 2, &output));
            ASSERT_FALSE(output.empty());
            EXPECT_NEAR(output.back(), 0.4f, 1e-4f);
            EXPECT_NEAR(session->peakSample(), 0.4f, 1e-4f);

            // Mute ramps gain to 0; subsequent buffer produces 0 peak
            EXPECT_TRUE(session->changeMute(true));
            EXPECT_TRUE(session->isMuted());
            ASSERT_TRUE(fake.runIOProc(aggId, std::vector<float>(512, 0.8f), 2));
            (void)session->peakSample(); // drain ramp transition block
            ASSERT_TRUE(fake.runIOProc(aggId, std::vector<float>(512, 0.8f), 2, &output));
            EXPECT_FLOAT_EQ(output.back(), 0.0f);
            EXPECT_FLOAT_EQ(session->peakSample(), 0.0f);

            EXPECT_TRUE(session->changeMute(false));
            EXPECT_FALSE(session->isMuted());
        }

        EXPECT_EQ(fake.listenerCount(), 0u);
        EXPECT_EQ(fake.liveTapCount(), 0u);
        EXPECT_EQ(fake.liveAggregateCount(), 0u);
        EXPECT_EQ(fake.liveIOProcCount(), 0u);
    }
}

TEST(MacOSAudioSessionTest, IgnoresNonFiniteVolume)
{
    TempVolumeFile tempFile;
    auto memory = std::make_shared<VolumeMemory>(tempFile.path);
    auto cache = std::make_shared<MacOSSessionStateCache>();
    FakeCoreAudio fake;
    fake.addOutputDevice(kDevId, "uid-1", "Speakers", 2);
    fake.addProcess(kProcId, 1001001, "com.example.Player", { kDevId }, 1);
    auto session = std::make_shared<MacOSAudioSession>(kProcId, kDevId, "uid-1", cache, memory, fake.api());
    ASSERT_TRUE(session->changeVolume(0.35f));

    constexpr float kInfinity = std::numeric_limits<float>::infinity();
    for (const float volume : { std::numeric_limits<float>::quiet_NaN(), kInfinity, -kInfinity })
    {
        EXPECT_FALSE(session->changeVolume(volume)) << volume;
        EXPECT_FLOAT_EQ(session->getVolume(), 0.35f) << volume;
        const auto cached = cache->find(1001001u, "com.example.Player");
        ASSERT_TRUE(cached.has_value());
        EXPECT_FLOAT_EQ(cached->volume, 0.35f) << volume;
        const auto remembered = memory->recall("name:Player");
        ASSERT_TRUE(remembered.has_value());
        EXPECT_NEAR(*remembered, 0.35f, 1e-4f) << volume;
    }
}

TEST(MacOSAudioSessionTest, PendingAuthorizationPromotesToFullWhenAudioArrives)
{
    if (MacOSProcessTap::isProcessAuthorized())
    {
        GTEST_SKIP() << "Process-wide tap authorization is already set";
    }

    FakeCoreAudio fake;
    fake.addOutputDevice(kDevId, "uid-1", "Speakers", 2);
    fake.addProcess(kProcId, 1001001, "com.example.App", { kDevId }, 1);

    {
        auto session = std::make_shared<MacOSAudioSession>(kProcId, kDevId, "uid-1", nullptr, nullptr, fake.api());
        EXPECT_EQ(session->getControlCapability(), AudioSession::ControlCapability::PendingAuthorization);
        EXPECT_FALSE(session->canControlVolume());

        // Volume and mute changes are accepted while pending authorization.
        EXPECT_TRUE(session->changeVolume(0.6f));
        EXPECT_TRUE(session->changeMute(false));
        EXPECT_EQ(session->getControlCapability(), AudioSession::ControlCapability::PendingAuthorization);

        std::mutex cvMutex;
        std::condition_variable cv;
        bool bAuthorizedNotified = false;

        auto obs = std::make_shared<NiceMock<MockSessionObserver>>();
        EXPECT_CALL(*obs, onControlCapabilityChange(AudioSession::ControlCapability::Full))
            .WillOnce([&](AudioSession::ControlCapability)
            {
                std::lock_guard<std::mutex> lock(cvMutex);
                bAuthorizedNotified = true;
                cv.notify_one();
            });
        session->addObserver(obs, false);

        ASSERT_EQ(fake.liveAggregateCount(), 1u);
        const AudioDeviceID aggId = fake.liveAggregateIds().front();

        // Silence does not authorize the tap.
        ASSERT_TRUE(fake.runIOProc(aggId, std::vector<float>(64, 0.0f)));
        EXPECT_EQ(session->getControlCapability(), AudioSession::ControlCapability::PendingAuthorization);

        // Non-zero audio triggers authorization on the tap's recovery GCD queue.
        ASSERT_TRUE(fake.runIOProc(aggId, std::vector<float>(64, 0.5f)));
        {
            std::unique_lock<std::mutex> lock(cvMutex);
            ASSERT_TRUE(cv.wait_for(lock, std::chrono::seconds(5), [&]() { return bAuthorizedNotified; }));
        }

        EXPECT_EQ(session->getControlCapability(), AudioSession::ControlCapability::Full);
        EXPECT_TRUE(session->canControlVolume());
        EXPECT_TRUE(MacOSProcessTap::isProcessAuthorized());

        // A new session created once process-wide authorization is set starts in Full immediately.
        fake.addProcess(kProcId + 1, 1001002, "com.example.SecondApp", { kDevId }, 1);
        auto second = std::make_shared<MacOSAudioSession>(kProcId + 1, kDevId, "uid-1", nullptr, nullptr, fake.api());
        EXPECT_EQ(second->getControlCapability(), AudioSession::ControlCapability::Full);
        EXPECT_TRUE(second->canControlVolume());
    }

    EXPECT_EQ(fake.listenerCount(), 0u);
    EXPECT_EQ(fake.liveTapCount(), 0u);
    EXPECT_EQ(fake.liveAggregateCount(), 0u);
    EXPECT_EQ(fake.liveIOProcCount(), 0u);
}

TEST(MacOSAudioSessionTest, LogsHintOnceAfterEightSilentActivePolls)
{
    if (MacOSProcessTap::isProcessAuthorized())
    {
        GTEST_SKIP() << "Process-wide tap authorization is already set";
    }

    std::mutex logMutex;
    int hintCount = 0;
    ScopedLogHandler logGuard([&](LogLevel level, const std::string &component, const std::string &message)
    {
        if (level == LogLevel::Info && component == "MacOSAudioSession" &&
            message.find("System Audio Recording") != std::string::npos &&
            message.find("receiving only silence") != std::string::npos)
        {
            std::lock_guard<std::mutex> lock(logMutex);
            ++hintCount;
        }
    });

    FakeCoreAudio fake;
    fake.addOutputDevice(kDevId, "uid-1", "Speakers", 2);
    fake.addProcess(kProcId, 1001001, "com.example.App", { kDevId }, 1);

    auto session = std::make_shared<MacOSAudioSession>(kProcId, kDevId, "uid-1", nullptr, nullptr, fake.api());
    ASSERT_EQ(session->getState(), AudioSession::State::Active);

    // 3 silent polls while active, then an inactive poll resets the streak.
    for (int i = 0; i < 3; ++i)
    {
        EXPECT_FLOAT_EQ(session->peakSample(), 0.0f);
    }
    fake.setProperty<UInt32>(kProcId, kAudioProcessPropertyIsRunningOutput, kAudioObjectPropertyScopeGlobal, 0u,
        kAudioObjectPropertyElementMain, false);
    session->refreshState();
    ASSERT_EQ(session->getState(), AudioSession::State::Inactive);
    EXPECT_FLOAT_EQ(session->peakSample(), 0.0f);

    // Become active again: 7 silent polls must not log the hint yet; the 8th logs it once.
    fake.setProperty<UInt32>(kProcId, kAudioProcessPropertyIsRunningOutput, kAudioObjectPropertyScopeGlobal, 1u,
        kAudioObjectPropertyElementMain, false);
    session->refreshState();
    ASSERT_EQ(session->getState(), AudioSession::State::Active);

    for (int i = 0; i < 7; ++i)
    {
        EXPECT_FLOAT_EQ(session->peakSample(), 0.0f);
    }
    {
        std::lock_guard<std::mutex> lock(logMutex);
        EXPECT_EQ(hintCount, 0);
    }

    EXPECT_FLOAT_EQ(session->peakSample(), 0.0f);
    {
        std::lock_guard<std::mutex> lock(logMutex);
        EXPECT_EQ(hintCount, 1);
    }

    // Further silent polls do not repeat the one-shot hint.
    EXPECT_FLOAT_EQ(session->peakSample(), 0.0f);
    {
        std::lock_guard<std::mutex> lock(logMutex);
        EXPECT_EQ(hintCount, 1);
    }
}

TEST(MacOSAudioSessionTest, RestoresFromSessionStateCacheAndVolumeMemory)
{
    TempVolumeFile tempFile;
    auto memory = std::make_shared<VolumeMemory>(tempFile.path);
    memory->remember("name:Player", 0.35f);
    memory->flush();

    FakeCoreAudio fake;
    fake.addOutputDevice(kDevId, "uid-1", "Speakers", 2);
    fake.addProcess(kProcId, 1002001, "com.example.Player", { kDevId }, 1);

    auto cache = std::make_shared<MacOSSessionStateCache>();

    // Empty cache: restores remembered volume from VolumeMemory.
    {
        auto session = std::make_shared<MacOSAudioSession>(kProcId, kDevId, "uid-1", cache, memory, fake.api());
        EXPECT_NEAR(session->getVolume(), 0.35f, 1e-4f);
        EXPECT_FALSE(session->isMuted());

        EXPECT_TRUE(session->changeVolume(0.6f));
        EXPECT_TRUE(session->changeMute(true));
    }

    // New PID with the same bundle ID: SessionStateCache wins (restores both volume and mute).
    fake.addProcess(101, 1002002, "com.example.Player", { kDevId }, 1);
    {
        auto session = std::make_shared<MacOSAudioSession>(101, kDevId, "uid-1", cache, memory, fake.api());
        EXPECT_NEAR(session->getVolume(), 0.6f, 1e-4f);
        EXPECT_TRUE(session->isMuted());
    }

    // Fresh cache (simulating a new run): VolumeMemory restores volume, not mute.
    memory->flush();
    auto freshCache = std::make_shared<MacOSSessionStateCache>();
    {
        auto session = std::make_shared<MacOSAudioSession>(101, kDevId, "uid-1", freshCache, memory, fake.api());
        EXPECT_NEAR(session->getVolume(), 0.6f, 1e-4f);
        EXPECT_FALSE(session->isMuted());
    }

    EXPECT_EQ(fake.listenerCount(), 0u);
    EXPECT_EQ(fake.liveTapCount(), 0u);
}

TEST(MacOSAudioSessionTest, ListenersUpdateStateAndUnregisterOnDestruction)
{
    FakeCoreAudio fake;
    fake.addOutputDevice(kDevId, "uid-1", "Speakers", 2);
    fake.addProcess(kProcId, 1003001, "com.example.App", { kDevId }, 1);
    fake.setProperty<UInt32>(kProcId, kAudioProcessPropertyIsRunning, kAudioObjectPropertyScopeGlobal, 1u,
        kAudioObjectPropertyElementMain, false);
    // Inject a listener registration error on IsRunning while IsRunningOutput registers cleanly.
    fake.setPropertyError(kProcId, kAudioProcessPropertyIsRunning, kAudioObjectPropertyScopeGlobal,
        FakeCoreAudio::ErrorOp::AddListener, kAudioHardwareUnspecifiedError);

    {
        auto session = std::make_shared<MacOSAudioSession>(kProcId, kDevId, "uid-1", nullptr, nullptr, fake.api());
        auto obs = std::make_shared<NiceMock<MockSessionObserver>>();
        session->addObserver(obs, false);

        EXPECT_CALL(*obs, onStateChange(AudioSession::State::Inactive)).Times(1);
        EXPECT_CALL(*obs, onStateChange(AudioSession::State::Active)).Times(1);

        fake.setProperty<UInt32>(kProcId, kAudioProcessPropertyIsRunningOutput, kAudioObjectPropertyScopeGlobal, 0u,
            kAudioObjectPropertyElementMain, false);
        fake.fire(kProcId, kAudioProcessPropertyIsRunningOutput, kAudioObjectPropertyScopeGlobal);

        fake.setProperty<UInt32>(kProcId, kAudioProcessPropertyIsRunningOutput, kAudioObjectPropertyScopeGlobal, 1u,
            kAudioObjectPropertyElementMain, false);
        fake.fire(kProcId, kAudioProcessPropertyIsRunningOutput, kAudioObjectPropertyScopeGlobal);

        flushDispatcher();
        EXPECT_EQ(session->getState(), AudioSession::State::Active);
    }

    EXPECT_EQ(fake.listenerCount(), 0u);
    EXPECT_EQ(fake.liveTapCount(), 0u);
    EXPECT_EQ(fake.liveAggregateCount(), 0u);
    EXPECT_EQ(fake.liveIOProcCount(), 0u);
}

TEST(MacOSAudioSessionTest, MutingWhilePermissionIsPendingIsExplainedOnce)
{
    if (MacOSProcessTap::isProcessAuthorized())
    {
        GTEST_SKIP() << "Process-wide tap authorization is already set";
    }

    FakeCoreAudio fake;
    fake.addOutputDevice(kDevId, "uid-1", "Speakers", 2);
    fake.addProcess(kProcId, 1001001, "com.example.App", { kDevId }, 1);
    auto session = std::make_shared<MacOSAudioSession>(kProcId, kDevId, "uid-1", nullptr, nullptr, fake.api());

    const LogCounter log("is pending macOS System Audio Recording permission");
    EXPECT_TRUE(session->changeMute(true));
    EXPECT_TRUE(session->isMuted());
    EXPECT_EQ(log.count(), 1);
    EXPECT_TRUE(session->changeMute(false));
    EXPECT_TRUE(session->changeVolume(0.5f));
    EXPECT_EQ(log.count(), 1);
}

} // namespace
