/* ==== Application Includes =============================================== */
#include "TestHelpers.h"
#include "WindowsAudioSession.h"
#include "WindowsFakeAudio.h"

/* ==== Standard Library Includes ========================================== */
#include <limits>
#include <atomic>
#include <functional>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

using ::testing::_;
using ::testing::FloatNear;
using ::testing::InSequence;
using ::testing::NiceMock;
using vmx::AudioSession;
using vmx::LogLevel;
using vmx::WindowsAudioSession;
using vmx::test::ComRef;
using vmx::test::FakeAudioSessionControl;
using vmx::test::MockSessionObserver;
using vmx::test::ScopedLogCapture;
using vmx::test::flushDispatcher;
using vmx::test::makeFake;

namespace
{

struct SuspendedChildProcess
{
    PROCESS_INFORMATION pi{};
    bool created = false;

    explicit SuspendedChildProcess(const std::wstring &exePath)
    {
        STARTUPINFOW si{};
        si.cb = sizeof(si);
        std::wstring cmdLine = L"\"" + exePath + L"\"";
        created = CreateProcessW(
            exePath.c_str(),
            cmdLine.data(),
            nullptr,
            nullptr,
            FALSE,
            CREATE_SUSPENDED | CREATE_NO_WINDOW,
            nullptr,
            nullptr,
            &si,
            &pi) != FALSE;
    }

    ~SuspendedChildProcess()
    {
        if (created)
        {
            TerminateProcess(pi.hProcess, 0);
            WaitForSingleObject(pi.hProcess, 5000);
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
        }
    }

    SuspendedChildProcess(const SuspendedChildProcess &) = delete;
    SuspendedChildProcess &operator=(const SuspendedChildProcess &) = delete;
};

} // namespace

/* ==== Construction & Initial Metadata ==================================== */

TEST(WindowsAudioSessionTest, ReadsInitialPropertiesAndRestoresRefCountsOnDestroy)
{
    auto fakeControl = makeFake<FakeAudioSessionControl>(
        L"sess-inst-1", L"Music Player", 4242, false);
    fakeControl->setIconPath(L"C:\\Apps\\music.ico");
    fakeControl->setState(AudioSessionStateActive);
    fakeControl->simpleVolume()->setVolume(0.65f);
    fakeControl->simpleVolume()->setMuted(true);
    fakeControl->meter()->setPeak(0.42f);

    const LONG startRef = fakeControl->refCount();
    {
        auto session = std::make_shared<WindowsAudioSession>(fakeControl.get());

        EXPECT_GT(fakeControl->refCount(), startRef);
        EXPECT_EQ(fakeControl->listenerCount(), 1u);

        EXPECT_EQ(session->getId(), "sess-inst-1");
        EXPECT_EQ(session->getName(), "Music Player");
        EXPECT_EQ(session->getIconPath(), "C:\\Apps\\music.ico");
        EXPECT_EQ(session->getState(), AudioSession::State::Active);
        EXPECT_FLOAT_EQ(session->getVolume(), 0.65f);
        EXPECT_TRUE(session->isMuted());
        EXPECT_FLOAT_EQ(session->getPeak(), 0.42f);
        EXPECT_EQ(session->getProcessId(), 4242u);
        EXPECT_FALSE(session->isSystemSounds());
        EXPECT_EQ(session->getControlCapability(), AudioSession::ControlCapability::Full);
        EXPECT_TRUE(session->canControlVolume());
    }

    EXPECT_EQ(fakeControl->refCount(), startRef);
    EXPECT_TRUE(fakeControl->allRefCountsAtBaseline());
    EXPECT_TRUE(fakeControl->allCallbacksUnregistered());
}

TEST(WindowsAudioSessionTest, MapsAllAudioSessionStatesIncludingUnknown)
{
    ScopedLogCapture logs;
    const std::vector<std::pair<AudioSessionState, AudioSession::State>> cases = {
        { AudioSessionStateInactive, AudioSession::State::Inactive },
        { AudioSessionStateActive, AudioSession::State::Active },
        { AudioSessionStateExpired, AudioSession::State::Expired },
        { static_cast<AudioSessionState>(99), AudioSession::State::Unknown },
    };

    for (const auto &[wasapiState, expectedState] : cases)
    {
        auto fakeControl = makeFake<FakeAudioSessionControl>(L"sess-state", L"App");
        fakeControl->setState(wasapiState);
        const LONG startRef = fakeControl->refCount();
        {
            WindowsAudioSession session(fakeControl.get());
            EXPECT_EQ(session.getState(), expectedState);
        }
        EXPECT_EQ(fakeControl->refCount(), startRef);
        EXPECT_TRUE(fakeControl->allRefCountsAtBaseline());
    }

    EXPECT_TRUE(logs.contains(LogLevel::Info, "WindowsUtils", "unknown Windows AudioSessionState"));
}

TEST(WindowsAudioSessionTest, HandlesNullOptionalStringsFromComGetters)
{
    auto fakeControl = makeFake<FakeAudioSessionControl>(L"sess-null", L"Ignored");
    fakeControl->setReturnNullInstanceId(true);
    fakeControl->setReturnNullDisplayName(true);
    fakeControl->setReturnNullIconPath(true);

    const LONG startRef = fakeControl->refCount();
    {
        WindowsAudioSession session(fakeControl.get());
        EXPECT_EQ(session.getId(), "");
        EXPECT_EQ(session.getName(), "");
        EXPECT_EQ(session.getIconPath(), "");
    }
    EXPECT_EQ(fakeControl->refCount(), startRef);
    EXPECT_TRUE(fakeControl->allRefCountsAtBaseline());
}

/* ==== Process Name Resolution & System Sounds ============================ */

TEST(WindowsAudioSessionTest, NormalizesSystemSoundsSessionName)
{
    auto fakeControl = makeFake<FakeAudioSessionControl>(
        L"sys-sounds-id",
        L"@%SystemRoot%\\System32\\AudioSrv.Dll,-202",
        0,
        true);

    const LONG startRef = fakeControl->refCount();
    {
        WindowsAudioSession session(fakeControl.get());
        EXPECT_TRUE(session.isSystemSounds());
        EXPECT_EQ(session.getName(), "System Sounds");

        // Even if Windows later fires a resource-string display name update,
        // system sounds keeps its normalized name.
        const auto results = fakeControl->fireDisplayNameChanged(L"@%SystemRoot%\\System32\\AudioSrv.Dll,-999");
        ASSERT_EQ(results.size(), 1u);
        EXPECT_EQ(results[0], S_OK);
        EXPECT_EQ(session.getName(), "System Sounds");
    }
    EXPECT_EQ(fakeControl->refCount(), startRef);
    EXPECT_TRUE(fakeControl->allRefCountsAtBaseline());
}

TEST(WindowsAudioSessionTest, ResolvesCurrentProcessImagePathWhenDisplayNameIsEmpty)
{
    auto fakeControl = makeFake<FakeAudioSessionControl>(
        L"sess-current-proc",
        L"",
        GetCurrentProcessId(),
        false);

    const LONG startRef = fakeControl->refCount();
    {
        WindowsAudioSession session(fakeControl.get());
        const std::string resolved = session.getName();
        EXPECT_FALSE(resolved.empty());
        EXPECT_NE(resolved, "sess-current-proc");
        EXPECT_NE(resolved.find("vmx_tests"), std::string::npos);
    }
    EXPECT_EQ(fakeControl->refCount(), startRef);
    EXPECT_TRUE(fakeControl->allRefCountsAtBaseline());
}

TEST(WindowsAudioSessionTest, ResolvesPeFileDescriptionFromProcessWithVersionInfo)
{
    wchar_t sysDir[MAX_PATH] = {};
    const UINT sysLen = GetSystemDirectoryW(sysDir, MAX_PATH);
    ASSERT_GT(sysLen, 0u);
    ASSERT_LT(sysLen, MAX_PATH);
    const std::wstring cmdPath = std::wstring(sysDir, sysLen) + L"\\cmd.exe";

    SuspendedChildProcess child(cmdPath);
    ASSERT_TRUE(child.created);

    auto fakeControl = makeFake<FakeAudioSessionControl>(
        L"sess-cmd-proc",
        L"",
        child.pi.dwProcessId,
        false);

    const LONG startRef = fakeControl->refCount();
    {
        WindowsAudioSession session(fakeControl.get());
        const std::string resolved = session.getName();
        EXPECT_FALSE(resolved.empty());
        EXPECT_NE(resolved, "sess-cmd-proc");
        // cmd.exe ships with a PE FileDescription ("Windows Command Processor"),
        // not the raw path.
        EXPECT_EQ(resolved.find('\\'), std::string::npos) << "expected FileDescription, got: " << resolved;
    }
    EXPECT_EQ(fakeControl->refCount(), startRef);
    EXPECT_TRUE(fakeControl->allRefCountsAtBaseline());
}

TEST(WindowsAudioSessionTest, FallsBackToSessionIdWhenProcessCannotBeOpened)
{
    ScopedLogCapture logs;
    // PID 0 (System Idle Process) cannot be opened with PROCESS_QUERY_LIMITED_INFORMATION.
    auto fakeControl = makeFake<FakeAudioSessionControl>(
        L"sess-fallback-id",
        L"",
        0,
        false);

    const LONG startRef = fakeControl->refCount();
    {
        WindowsAudioSession session(fakeControl.get());
        EXPECT_EQ(session.getName(), "sess-fallback-id");
    }
    EXPECT_EQ(fakeControl->refCount(), startRef);
    EXPECT_TRUE(fakeControl->allRefCountsAtBaseline());
    EXPECT_TRUE(logs.contains(LogLevel::Info, "WindowsAudioSession", "Could not open process"));
}

/* ==== Volume & Mute Controls ============================================= */

TEST(WindowsAudioSessionTest, ChangeVolumeAndMuteUpdateComAndNotifyObservers)
{
    auto fakeControl = makeFake<FakeAudioSessionControl>(L"sess-ctrl", L"Browser");
    fakeControl->simpleVolume()->setVolume(0.5f);
    fakeControl->simpleVolume()->setMuted(false);

    const LONG startRef = fakeControl->refCount();
    {
        auto session = std::make_shared<WindowsAudioSession>(fakeControl.get());
        auto obs = std::make_shared<NiceMock<MockSessionObserver>>();
        {
            InSequence seq;
            EXPECT_CALL(*obs, onVolumeChange(FloatNear(0.8f, 1e-6f)));
            EXPECT_CALL(*obs, onVolumeChange(FloatNear(1.0f, 1e-6f)));
            EXPECT_CALL(*obs, onVolumeChange(FloatNear(0.0f, 1e-6f)));
            EXPECT_CALL(*obs, onMuteChange(true));
            EXPECT_CALL(*obs, onMuteChange(false));
        }
        session->addObserver(obs, false);

        EXPECT_TRUE(session->changeVolume(0.8f));
        EXPECT_FLOAT_EQ(fakeControl->simpleVolume()->volume(), 0.8f);
        EXPECT_FLOAT_EQ(session->getVolume(), 0.8f);

        // Out-of-range values are clamped to [0.0, 1.0].
        EXPECT_TRUE(session->changeVolume(2.5f));
        EXPECT_FLOAT_EQ(fakeControl->simpleVolume()->volume(), 1.0f);
        EXPECT_FLOAT_EQ(session->getVolume(), 1.0f);

        EXPECT_TRUE(session->changeVolume(-0.25f));
        EXPECT_FLOAT_EQ(fakeControl->simpleVolume()->volume(), 0.0f);
        EXPECT_FLOAT_EQ(session->getVolume(), 0.0f);

        EXPECT_TRUE(session->changeMute(true));
        EXPECT_TRUE(fakeControl->simpleVolume()->muted());
        EXPECT_TRUE(session->isMuted());

        EXPECT_TRUE(session->changeMute(false));
        EXPECT_FALSE(fakeControl->simpleVolume()->muted());
        EXPECT_FALSE(session->isMuted());

        flushDispatcher();
    }

    EXPECT_EQ(fakeControl->refCount(), startRef);
    EXPECT_TRUE(fakeControl->allRefCountsAtBaseline());
}

TEST(WindowsAudioSessionTest, ChangeVolumeAndMuteReturnFalseAndLogOnComFailure)
{
    ScopedLogCapture logs;
    auto fakeControl = makeFake<FakeAudioSessionControl>(L"sess-fail-ctrl", L"Game");
    fakeControl->simpleVolume()->setVolume(0.4f);
    fakeControl->simpleVolume()->setMuted(false);

    const LONG startRef = fakeControl->refCount();
    {
        auto session = std::make_shared<WindowsAudioSession>(fakeControl.get());
        fakeControl->simpleVolume()->faults().fail("SetMasterVolume", AUDCLNT_E_DEVICE_INVALIDATED);
        fakeControl->simpleVolume()->faults().fail("SetMute", E_FAIL);

        EXPECT_FALSE(session->changeVolume(0.9f));
        EXPECT_FLOAT_EQ(session->getVolume(), 0.4f);

        EXPECT_FALSE(session->changeMute(true));
        EXPECT_FALSE(session->isMuted());
    }

    EXPECT_EQ(fakeControl->refCount(), startRef);
    EXPECT_TRUE(fakeControl->allRefCountsAtBaseline());
    EXPECT_TRUE(logs.contains(LogLevel::Error, "WindowsAudioSession", "SetMasterVolume failed"));
    EXPECT_TRUE(logs.contains(LogLevel::Error, "WindowsAudioSession", "SetMute failed"));
}

TEST(WindowsAudioSessionTest, CoInitializerToleratesStaThreadDuringRuntimeControl)
{
    ScopedLogCapture logs;
    auto fakeControl = makeFake<FakeAudioSessionControl>(L"sess-sta", L"STA App");
    auto session = std::make_shared<WindowsAudioSession>(fakeControl.get());

    std::atomic<bool> ok{false};
    std::thread staThread([&] {
        const HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        if (SUCCEEDED(hr))
        {
            ok.store(session->changeVolume(0.3f));
            CoUninitialize();
        }
    });
    staThread.join();

    EXPECT_TRUE(ok.load());
    EXPECT_FLOAT_EQ(session->getVolume(), 0.3f);
    EXPECT_EQ(logs.count(LogLevel::Info, "WindowsUtils", "CoInitializeEx"), 0u);

    session.reset();
    EXPECT_EQ(fakeControl->refCount(), 1);
    EXPECT_TRUE(fakeControl->allRefCountsAtBaseline());
}

/* ==== IAudioSessionEvents Callbacks & QueryInterface ===================== */

TEST(WindowsAudioSessionTest, SessionEventsUpdatePropertiesAndIgnoreUnsupportedCallbacks)
{
    auto fakeControl = makeFake<FakeAudioSessionControl>(L"sess-events-id", L"Initial", 0, false);
    fakeControl->setIconPath(L"C:\\old.ico");
    fakeControl->simpleVolume()->setVolume(0.5f);
    fakeControl->simpleVolume()->setMuted(false);

    const LONG startRef = fakeControl->refCount();
    {
        auto session = std::make_shared<WindowsAudioSession>(fakeControl.get());
        auto obs = std::make_shared<NiceMock<MockSessionObserver>>();
        {
            InSequence seq;
            EXPECT_CALL(*obs, onNameChange("Renamed"));
            EXPECT_CALL(*obs, onNameChange("sess-events-id"));
            EXPECT_CALL(*obs, onIconPathChange("C:\\new.ico"));
            EXPECT_CALL(*obs, onIconPathChange(""));
            EXPECT_CALL(*obs, onVolumeChange(FloatNear(0.25f, 1e-6f)));
            EXPECT_CALL(*obs, onMuteChange(true));
            EXPECT_CALL(*obs, onStateChange(AudioSession::State::Inactive));
            EXPECT_CALL(*obs, onStateChange(AudioSession::State::Expired));
        }
        session->addObserver(obs, false);

        // Verify QueryInterface on CAudioSessionEvents.
        auto registered = fakeControl->listeners();
        ASSERT_EQ(registered.size(), 1u);
        void *qiPtr = nullptr;
        EXPECT_EQ(registered[0]->QueryInterface(IID_IUnknown, &qiPtr), S_OK);
        ASSERT_NE(qiPtr, nullptr);
        static_cast<IUnknown *>(qiPtr)->Release();

        qiPtr = nullptr;
        EXPECT_EQ(registered[0]->QueryInterface(__uuidof(IAudioSessionEvents), &qiPtr), S_OK);
        ASSERT_NE(qiPtr, nullptr);
        static_cast<IUnknown *>(qiPtr)->Release();

        qiPtr = reinterpret_cast<void *>(0x1);
        EXPECT_EQ(registered[0]->QueryInterface(__uuidof(IMMDevice), &qiPtr), E_NOINTERFACE);
        EXPECT_EQ(qiPtr, nullptr);
        registered.clear();

        EXPECT_EQ(fakeControl->fireDisplayNameChanged(L"Renamed")[0], S_OK);
        // Empty / null display name re-runs windowName() -> invalid PID falls back to m_id.
        EXPECT_EQ(fakeControl->fireDisplayNameChanged(nullptr)[0], S_OK);

        EXPECT_EQ(fakeControl->fireIconPathChanged(L"C:\\new.ico")[0], S_OK);
        EXPECT_EQ(fakeControl->fireIconPathChanged(nullptr)[0], S_OK);

        EXPECT_EQ(fakeControl->fireSimpleVolumeChanged(0.25f, TRUE)[0], S_OK);

        float channels[2] = { 0.1f, 0.2f };
        EXPECT_EQ(fakeControl->fireChannelVolumeChanged(2, channels, 0)[0], S_OK);
        EXPECT_EQ(fakeControl->fireGroupingParamChanged(&GUID_NULL)[0], S_OK);
        EXPECT_EQ(fakeControl->fireSessionDisconnected(DisconnectReasonDeviceRemoval)[0], S_OK);

        EXPECT_EQ(fakeControl->fireStateChanged(AudioSessionStateInactive)[0], S_OK);
        EXPECT_EQ(fakeControl->fireStateChanged(AudioSessionStateExpired)[0], S_OK);

        flushDispatcher();

        EXPECT_EQ(session->getName(), "sess-events-id");
        EXPECT_EQ(session->getIconPath(), "");
        EXPECT_FLOAT_EQ(session->getVolume(), 0.25f);
        EXPECT_TRUE(session->isMuted());
        EXPECT_EQ(session->getState(), AudioSession::State::Expired);
    }

    EXPECT_EQ(fakeControl->refCount(), startRef);
    EXPECT_TRUE(fakeControl->allRefCountsAtBaseline());
    EXPECT_TRUE(fakeControl->allCallbacksUnregistered());
}

/* ==== Constructor Failure Matrix ========================================= */

TEST(WindowsAudioSessionTest, ConstructorThrowsAndReleasesComObjectsOnEveryHresultFailure)
{
    struct FailureCase
    {
        const char *label;
        std::function<void(FakeAudioSessionControl &)> inject;
    };

    const std::vector<FailureCase> cases = {
        { "QueryInterface(IAudioSessionControl2)", [](FakeAudioSessionControl &c) { c.faults().fail("QueryInterface_IAudioSessionControl2", E_NOINTERFACE); } },
        { "RegisterAudioSessionNotification", [](FakeAudioSessionControl &c) { c.faults().fail("RegisterAudioSessionNotification", E_FAIL); } },
        { "QueryInterface(ISimpleAudioVolume)", [](FakeAudioSessionControl &c) { c.faults().fail("QueryInterface_ISimpleAudioVolume", E_NOINTERFACE); } },
        { "QueryInterface(IAudioMeterInformation)", [](FakeAudioSessionControl &c) { c.faults().fail("QueryInterface_IAudioMeterInformation", E_NOINTERFACE); } },
        { "GetProcessId", [](FakeAudioSessionControl &c) { c.faults().fail("GetProcessId", E_FAIL); } },
        { "GetSessionInstanceIdentifier", [](FakeAudioSessionControl &c) { c.faults().fail("GetSessionInstanceIdentifier", E_FAIL); } },
        { "GetDisplayName", [](FakeAudioSessionControl &c) { c.faults().fail("GetDisplayName", E_FAIL); } },
        { "GetIconPath", [](FakeAudioSessionControl &c) { c.faults().fail("GetIconPath", E_FAIL); } },
        { "GetState", [](FakeAudioSessionControl &c) { c.faults().fail("GetState", E_FAIL); } },
        { "GetMasterVolume", [](FakeAudioSessionControl &c) { c.simpleVolume()->faults().fail("GetMasterVolume", E_FAIL); } },
        { "GetMute", [](FakeAudioSessionControl &c) { c.simpleVolume()->faults().fail("GetMute", E_FAIL); } },
        { "GetPeakValue", [](FakeAudioSessionControl &c) { c.meter()->faults().fail("GetPeakValue", E_FAIL); } },
    };

    for (const auto &tc : cases)
    {
        SCOPED_TRACE(tc.label);
        auto fakeControl = makeFake<FakeAudioSessionControl>(L"sess-fail", L"FailApp");
        tc.inject(*fakeControl);
        const LONG startRef = fakeControl->refCount();

        EXPECT_THROW((void)WindowsAudioSession(fakeControl.get()), std::runtime_error);
        EXPECT_EQ(fakeControl->refCount(), startRef);
        EXPECT_TRUE(fakeControl->allRefCountsAtBaseline());
        // A constructor that throws never runs the destructor: it must unregister itself.
        EXPECT_TRUE(fakeControl->allCallbacksUnregistered());
    }
}

/* ==== Non-Finite Volumes ================================================== */

TEST(WindowsAudioSessionTest, ChangeVolumeIgnoresValuesThatAreNotFinite)
{
    auto fakeControl = makeFake<FakeAudioSessionControl>(L"sess-nan", L"App");
    {
        WindowsAudioSession session(fakeControl.get());
        ASSERT_TRUE(session.changeVolume(0.5f));

        for (float volume : { std::numeric_limits<float>::quiet_NaN(),
                              std::numeric_limits<float>::infinity(),
                              -std::numeric_limits<float>::infinity() })
        {
            SCOPED_TRACE(volume);
            EXPECT_FALSE(session.changeVolume(volume));
            EXPECT_FLOAT_EQ(fakeControl->simpleVolume()->volume(), 0.5f);
            EXPECT_FLOAT_EQ(session.getVolume(), 0.5f);
        }
    }
}
