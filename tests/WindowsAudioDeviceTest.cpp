/* ==== Application Includes =============================================== */
#include "TestHelpers.h"
#include "WindowsAudioDevice.h"
#include "WindowsFakeAudio.h"

/* ==== Standard Library Includes ========================================== */
#include <limits>
#include <functional>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

using ::testing::_;
using ::testing::FloatNear;
using ::testing::InSequence;
using ::testing::NiceMock;
using vmx::AudioDevice;
using vmx::AudioSession;
using vmx::LogLevel;
using vmx::WindowsAudioDevice;
using vmx::test::FakeAudioSessionControl;
using vmx::test::FakeDevice;
using vmx::test::MockDeviceObserver;
using vmx::test::ScopedLogCapture;
using vmx::test::flushDispatcher;
using vmx::test::makeFake;
using vmx::test::waitUntil;

/* ==== Construction & Initial State ======================================= */

TEST(WindowsAudioDeviceTest, ReadsInitialPropertiesSessionsAndRestoresRefCountsOnDestroy)
{
    auto fakeDev = makeFake<FakeDevice>(
        L"{0.0.0.00000000}.{speakers}",
        L"Desk Speakers",
        eRender,
        DEVICE_STATE_ACTIVE);
    fakeDev->endpointVolume()->setVolume(0.7f);
    fakeDev->endpointVolume()->setMuted(true);
    fakeDev->meter()->setPeak(0.35f);

    auto fakeSess1 = makeFake<FakeAudioSessionControl>(L"sess-1", L"Browser");
    auto fakeSess2 = makeFake<FakeAudioSessionControl>(L"sess-2", L"Player");
    fakeDev->addSession(fakeSess1);
    fakeDev->addSession(fakeSess2);

    const LONG devStartRef = fakeDev->refCount();
    const LONG sess1StartRef = fakeSess1->refCount();
    const LONG sess2StartRef = fakeSess2->refCount();

    {
        auto device = std::make_shared<WindowsAudioDevice>(fakeDev.get(), true);

        EXPECT_GT(fakeDev->refCount(), devStartRef);
        EXPECT_EQ(fakeDev->endpointVolume()->callbackCount(), 1u);
        EXPECT_EQ(fakeDev->sessionManager()->notificationCount(), 1u);
        // Each session has both CAudioSessionEvents and CAudioSessionLifetimeObserver registered.
        EXPECT_EQ(fakeSess1->listenerCount(), 2u);
        EXPECT_EQ(fakeSess2->listenerCount(), 2u);

        EXPECT_EQ(device->getId(), "{0.0.0.00000000}.{speakers}");
        EXPECT_EQ(device->getName(), "Desk Speakers");
        EXPECT_EQ(device->getState(), AudioDevice::State::Active);
        EXPECT_TRUE(device->isDefault());
        EXPECT_FLOAT_EQ(device->getVolume(), 0.7f);
        EXPECT_TRUE(device->isMuted());
        EXPECT_FLOAT_EQ(device->getPeak(), 0.35f);

        const auto sessions = device->getSessions();
        ASSERT_EQ(sessions.size(), 2u);
        auto s1 = sessions.at("sess-1").lock();
        auto s2 = sessions.at("sess-2").lock();
        ASSERT_NE(s1, nullptr);
        ASSERT_NE(s2, nullptr);
        EXPECT_EQ(s1->getName(), "Browser");
        EXPECT_EQ(s2->getName(), "Player");
    }

    EXPECT_EQ(fakeDev->refCount(), devStartRef);
    EXPECT_EQ(fakeSess1->refCount(), sess1StartRef);
    EXPECT_EQ(fakeSess2->refCount(), sess2StartRef);
    EXPECT_TRUE(fakeDev->allRefCountsAtBaseline());
    EXPECT_TRUE(fakeDev->allCallbacksUnregistered());
}

TEST(WindowsAudioDeviceTest, LogsInfoWhenDescriptionPropertyIsNotStringAndHandlesNullId)
{
    ScopedLogCapture logs;
    auto fakeDev = makeFake<FakeDevice>(L"dev-empty-desc", L"Ignored");
    fakeDev->propertyStore()->setEmpty(PKEY_Device_DeviceDesc);
    fakeDev->setReturnNullId(true);

    const LONG startRef = fakeDev->refCount();
    {
        WindowsAudioDevice device(fakeDev.get(), false);
        EXPECT_EQ(device.getId(), "");
        EXPECT_EQ(device.getName(), "");
        EXPECT_FALSE(device.isDefault());
    }
    EXPECT_EQ(fakeDev->refCount(), startRef);
    EXPECT_TRUE(fakeDev->allRefCountsAtBaseline());
    EXPECT_TRUE(logs.contains(LogLevel::Info, "WindowsAudioDevice", "did not provide a string description"));
}

TEST(WindowsAudioDeviceTest, MapsAllDeviceStatesIncludingUnknown)
{
    ScopedLogCapture logs;
    const std::vector<std::pair<DWORD, AudioDevice::State>> cases = {
        { DEVICE_STATE_ACTIVE, AudioDevice::State::Active },
        { DEVICE_STATE_DISABLED, AudioDevice::State::Disabled },
        { DEVICE_STATE_NOTPRESENT, AudioDevice::State::NotPresent },
        { DEVICE_STATE_UNPLUGGED, AudioDevice::State::Unplugged },
        { 0x1234u, AudioDevice::State::Unknown },
    };

    for (const auto &[winState, expectedState] : cases)
    {
        auto fakeDev = makeFake<FakeDevice>(L"dev-state", L"Device", eRender, winState);
        const LONG startRef = fakeDev->refCount();
        {
            WindowsAudioDevice device(fakeDev.get(), false);
            EXPECT_EQ(device.getState(), expectedState);
        }
        EXPECT_EQ(fakeDev->refCount(), startRef);
        EXPECT_TRUE(fakeDev->allRefCountsAtBaseline());
    }

    EXPECT_TRUE(logs.contains(LogLevel::Info, "WindowsUtils", "unknown Windows device state"));
}

/* ==== Volume & Mute Controls & Callbacks ================================= */

TEST(WindowsAudioDeviceTest, ChangeVolumeAndMuteClampUpdateComAndNotifyObservers)
{
    auto fakeDev = makeFake<FakeDevice>(L"dev-vol", L"Headphones");
    fakeDev->endpointVolume()->setVolume(0.5f);
    fakeDev->endpointVolume()->setMuted(false);

    const LONG startRef = fakeDev->refCount();
    {
        auto device = std::make_shared<WindowsAudioDevice>(fakeDev.get(), false);
        auto obs = std::make_shared<NiceMock<MockDeviceObserver>>();
        {
            InSequence seq;
            EXPECT_CALL(*obs, onVolumeChange(FloatNear(0.85f, 1e-6f)));
            EXPECT_CALL(*obs, onVolumeChange(FloatNear(1.0f, 1e-6f)));
            EXPECT_CALL(*obs, onVolumeChange(FloatNear(0.0f, 1e-6f)));
            EXPECT_CALL(*obs, onMuteChange(true));
            EXPECT_CALL(*obs, onMuteChange(false));
        }
        device->addObserver(obs, false);

        EXPECT_TRUE(device->changeVolume(0.85f));
        EXPECT_FLOAT_EQ(fakeDev->endpointVolume()->volume(), 0.85f);
        EXPECT_FLOAT_EQ(device->getVolume(), 0.85f);

        EXPECT_TRUE(device->changeVolume(4.0f));
        EXPECT_FLOAT_EQ(fakeDev->endpointVolume()->volume(), 1.0f);
        EXPECT_FLOAT_EQ(device->getVolume(), 1.0f);

        EXPECT_TRUE(device->changeVolume(-1.0f));
        EXPECT_FLOAT_EQ(fakeDev->endpointVolume()->volume(), 0.0f);
        EXPECT_FLOAT_EQ(device->getVolume(), 0.0f);

        EXPECT_TRUE(device->changeMute(true));
        EXPECT_TRUE(fakeDev->endpointVolume()->muted());
        EXPECT_TRUE(device->isMuted());

        EXPECT_TRUE(device->changeMute(false));
        EXPECT_FALSE(fakeDev->endpointVolume()->muted());
        EXPECT_FALSE(device->isMuted());

        flushDispatcher();
    }

    EXPECT_EQ(fakeDev->refCount(), startRef);
    EXPECT_TRUE(fakeDev->allRefCountsAtBaseline());
}

TEST(WindowsAudioDeviceTest, ChangeVolumeAndMuteReturnFalseAndLogOnComFailure)
{
    ScopedLogCapture logs;
    auto fakeDev = makeFake<FakeDevice>(L"dev-vol-fail", L"Headphones");
    fakeDev->endpointVolume()->setVolume(0.6f);
    fakeDev->endpointVolume()->setMuted(false);

    const LONG startRef = fakeDev->refCount();
    {
        auto device = std::make_shared<WindowsAudioDevice>(fakeDev.get(), false);
        fakeDev->endpointVolume()->faults().fail("SetMasterVolumeLevelScalar", E_FAIL);
        fakeDev->endpointVolume()->faults().fail("SetMute", AUDCLNT_E_DEVICE_INVALIDATED);

        EXPECT_FALSE(device->changeVolume(0.2f));
        EXPECT_FLOAT_EQ(device->getVolume(), 0.6f);

        EXPECT_FALSE(device->changeMute(true));
        EXPECT_FALSE(device->isMuted());
    }

    EXPECT_EQ(fakeDev->refCount(), startRef);
    EXPECT_TRUE(fakeDev->allRefCountsAtBaseline());
    EXPECT_TRUE(logs.contains(LogLevel::Error, "WindowsAudioDevice", "SetMasterVolumeLevelScalar failed"));
    EXPECT_TRUE(logs.contains(LogLevel::Error, "WindowsAudioDevice", "SetMute failed"));
}

TEST(WindowsAudioDeviceTest, EndpointVolumeCallbackUpdatesStateHandlesNullAndSupportsQueryInterface)
{
    auto fakeDev = makeFake<FakeDevice>(L"dev-cb", L"Monitors");
    fakeDev->endpointVolume()->setVolume(0.4f);
    fakeDev->endpointVolume()->setMuted(false);

    const LONG startRef = fakeDev->refCount();
    {
        auto device = std::make_shared<WindowsAudioDevice>(fakeDev.get(), false);
        auto obs = std::make_shared<NiceMock<MockDeviceObserver>>();
        {
            InSequence seq;
            EXPECT_CALL(*obs, onVolumeChange(FloatNear(0.9f, 1e-6f)));
            EXPECT_CALL(*obs, onMuteChange(true));
        }
        device->addObserver(obs, false);

        // Verify QueryInterface on CAudioEndpointVolumeCallback.
        auto cbs = fakeDev->endpointVolume()->callbacks();
        ASSERT_EQ(cbs.size(), 1u);
        void *qiPtr = nullptr;
        EXPECT_EQ(cbs[0]->QueryInterface(IID_IUnknown, &qiPtr), S_OK);
        ASSERT_NE(qiPtr, nullptr);
        static_cast<IUnknown *>(qiPtr)->Release();

        qiPtr = nullptr;
        EXPECT_EQ(cbs[0]->QueryInterface(__uuidof(IAudioEndpointVolumeCallback), &qiPtr), S_OK);
        ASSERT_NE(qiPtr, nullptr);
        static_cast<IUnknown *>(qiPtr)->Release();

        qiPtr = reinterpret_cast<void *>(0x1);
        EXPECT_EQ(cbs[0]->QueryInterface(__uuidof(IMMDevice), &qiPtr), E_NOINTERFACE);
        EXPECT_EQ(qiPtr, nullptr);
        cbs.clear();

        EXPECT_EQ(fakeDev->endpointVolume()->fireRawNotify(nullptr)[0], S_OK);
        EXPECT_EQ(fakeDev->endpointVolume()->fireVolumeChanged(0.9f, true)[0], S_OK);
        flushDispatcher();

        EXPECT_FLOAT_EQ(device->getVolume(), 0.9f);
        EXPECT_TRUE(device->isMuted());
    }

    EXPECT_EQ(fakeDev->refCount(), startRef);
    EXPECT_TRUE(fakeDev->allRefCountsAtBaseline());
}

/* ==== Dynamic Session Arrival & Two-Phase Dormant Expiration ============= */

TEST(WindowsAudioDeviceTest, SessionNotificationAddsSessionHandlesNullAndCatchesBadSession)
{
    ScopedLogCapture logs;
    auto fakeDev = makeFake<FakeDevice>(L"dev-sess-notif", L"Speakers");
    auto newSess = makeFake<FakeAudioSessionControl>(L"sess-dynamic", L"New App");
    auto brokenSess = makeFake<FakeAudioSessionControl>(L"sess-broken", L"Broken App");
    brokenSess->faults().fail("GetProcessId", E_FAIL);

    const LONG devStartRef = fakeDev->refCount();
    const LONG newSessStartRef = newSess->refCount();
    const LONG brokenSessStartRef = brokenSess->refCount();

    {
        auto device = std::make_shared<WindowsAudioDevice>(fakeDev.get(), false);
        auto obs = std::make_shared<NiceMock<MockDeviceObserver>>();
        EXPECT_CALL(*obs, onAudioSessionAdded("sess-dynamic", _)).Times(1);
        device->addObserver(obs, false);

        // Verify QueryInterface on CAudioSessionNotification.
        auto notifs = fakeDev->sessionManager()->notifications();
        ASSERT_EQ(notifs.size(), 1u);
        void *qiPtr = nullptr;
        EXPECT_EQ(notifs[0]->QueryInterface(IID_IUnknown, &qiPtr), S_OK);
        ASSERT_NE(qiPtr, nullptr);
        static_cast<IUnknown *>(qiPtr)->Release();

        qiPtr = nullptr;
        EXPECT_EQ(notifs[0]->QueryInterface(__uuidof(IAudioSessionNotification), &qiPtr), S_OK);
        ASSERT_NE(qiPtr, nullptr);
        static_cast<IUnknown *>(qiPtr)->Release();

        qiPtr = reinterpret_cast<void *>(0x1);
        EXPECT_EQ(notifs[0]->QueryInterface(__uuidof(IMMDevice), &qiPtr), E_NOINTERFACE);
        EXPECT_EQ(qiPtr, nullptr);
        notifs.clear();

        // Null session pointer returns E_POINTER.
        EXPECT_EQ(fakeDev->sessionManager()->fireSessionCreated(nullptr)[0], E_POINTER);

        // Failing session construction is caught across the COM boundary and returns E_FAIL.
        EXPECT_EQ(fakeDev->sessionManager()->fireSessionCreated(brokenSess.get())[0], E_FAIL);
        EXPECT_TRUE(device->getSessions().empty());

        // Valid session is added and observed.
        EXPECT_EQ(fakeDev->sessionManager()->fireSessionCreated(newSess.get())[0], S_OK);
        flushDispatcher();

        const auto sessions = device->getSessions();
        ASSERT_EQ(sessions.size(), 1u);
        auto locked = sessions.at("sess-dynamic").lock();
        ASSERT_NE(locked, nullptr);
        EXPECT_EQ(locked->getName(), "New App");
    }

    EXPECT_EQ(fakeDev->refCount(), devStartRef);
    EXPECT_EQ(newSess->refCount(), newSessStartRef);
    EXPECT_EQ(brokenSess->refCount(), brokenSessStartRef);
    EXPECT_TRUE(fakeDev->allRefCountsAtBaseline());
    EXPECT_TRUE(fakeDev->allCallbacksUnregistered());
    EXPECT_TRUE(newSess->allRefCountsAtBaseline());
    EXPECT_TRUE(newSess->allCallbacksUnregistered());
    EXPECT_TRUE(brokenSess->allRefCountsAtBaseline());
    EXPECT_TRUE(logs.contains(LogLevel::Info, "WindowsAudioDevice", "OnSessionCreated"));
}

TEST(WindowsAudioDeviceTest, ExpiringSessionsUseTwoPhaseDormantTeardownAndSweepCleanly)
{
    auto fakeDev = makeFake<FakeDevice>(L"dev-expire", L"Speakers");
    auto fakeSess1 = makeFake<FakeAudioSessionControl>(L"sess-exp-1", L"App 1");
    auto fakeSess2 = makeFake<FakeAudioSessionControl>(L"sess-exp-2", L"App 2");
    fakeDev->addSession(fakeSess1);
    fakeDev->addSession(fakeSess2);

    const LONG devStartRef = fakeDev->refCount();
    const LONG sess1StartRef = fakeSess1->refCount();
    const LONG sess2StartRef = fakeSess2->refCount();

    {
        auto device = std::make_shared<WindowsAudioDevice>(fakeDev.get(), false);
        auto obs = std::make_shared<NiceMock<MockDeviceObserver>>();
        {
            InSequence seq;
            EXPECT_CALL(*obs, onAudioSessionRemoved("sess-exp-1"));
            EXPECT_CALL(*obs, onAudioSessionRemoved("sess-exp-2"));
        }
        device->addObserver(obs, false);

        // Verify QueryInterface and no-op IAudioSessionEvents methods on both listeners
        // (CAudioSessionEvents and CAudioSessionLifetimeObserver).
        auto listeners = fakeSess1->listeners();
        ASSERT_EQ(listeners.size(), 2u);
        for (const auto &listener : listeners)
        {
            void *qiPtr = nullptr;
            EXPECT_EQ(listener->QueryInterface(IID_IUnknown, &qiPtr), S_OK);
            ASSERT_NE(qiPtr, nullptr);
            static_cast<IUnknown *>(qiPtr)->Release();

            qiPtr = nullptr;
            EXPECT_EQ(listener->QueryInterface(__uuidof(IAudioSessionEvents), &qiPtr), S_OK);
            ASSERT_NE(qiPtr, nullptr);
            static_cast<IUnknown *>(qiPtr)->Release();

            qiPtr = reinterpret_cast<void *>(0x1);
            EXPECT_EQ(listener->QueryInterface(__uuidof(IMMDevice), &qiPtr), E_NOINTERFACE);
            EXPECT_EQ(qiPtr, nullptr);
        }
        listeners.clear();

        float channels[2] = { 0.5f, 0.5f };
        for (HRESULT hr : fakeSess1->fireDisplayNameChanged(L"App 1 Renamed")) { EXPECT_EQ(hr, S_OK); }
        for (HRESULT hr : fakeSess1->fireIconPathChanged(L"C:\\icon.ico")) { EXPECT_EQ(hr, S_OK); }
        for (HRESULT hr : fakeSess1->fireSimpleVolumeChanged(0.6f, FALSE)) { EXPECT_EQ(hr, S_OK); }
        for (HRESULT hr : fakeSess1->fireChannelVolumeChanged(2, channels, 0)) { EXPECT_EQ(hr, S_OK); }
        for (HRESULT hr : fakeSess1->fireGroupingParamChanged(&GUID_NULL)) { EXPECT_EQ(hr, S_OK); }
        for (HRESULT hr : fakeSess1->fireSessionDisconnected(DisconnectReasonSessionLogoff)) { EXPECT_EQ(hr, S_OK); }

        // Non-expired state transitions do not remove the session.
        for (HRESULT hr : fakeSess1->fireStateChanged(AudioSessionStateInactive)) { EXPECT_EQ(hr, S_OK); }
        EXPECT_EQ(device->getSessions().size(), 2u);

        // Expire session 1: QueuedWorkThread removes it asynchronously. Its CAudioSessionEvents
        // is unregistered, while its CAudioSessionLifetimeObserver stays dormant (1 listener left).
        for (HRESULT hr : fakeSess1->fireStateChanged(AudioSessionStateExpired)) { EXPECT_EQ(hr, S_OK); }
        // The session leaves the map before the worker thread drops its last reference, which
        // is what unregisters its callbacks: wait for both.
        ASSERT_TRUE(waitUntil([&] {
            return device->getSessions().size() == 1u && fakeSess1->listenerCount() == 1u;
        }));
        EXPECT_FALSE(device->getSessions().contains("sess-exp-1"));

        // Expire session 2: killSession sweeps session 1's dormant lifetime observer first,
        // then removes session 2 and marks session 2's lifetime observer dormant.
        for (HRESULT hr : fakeSess2->fireStateChanged(AudioSessionStateExpired)) { EXPECT_EQ(hr, S_OK); }
        ASSERT_TRUE(waitUntil([&] {
            return device->getSessions().empty() && fakeSess1->listenerCount() == 0u &&
                   fakeSess1->refCount() == sess1StartRef && fakeSess2->listenerCount() == 1u;
        }));
        EXPECT_TRUE(fakeSess1->allRefCountsAtBaseline());

        flushDispatcher();
    }

    // Device destruction sweeps session 2's dormant observer and restores every refcount.
    EXPECT_EQ(fakeDev->refCount(), devStartRef);
    EXPECT_EQ(fakeSess1->refCount(), sess1StartRef);
    EXPECT_EQ(fakeSess2->refCount(), sess2StartRef);
    EXPECT_TRUE(fakeDev->allRefCountsAtBaseline());
    EXPECT_TRUE(fakeDev->allCallbacksUnregistered());
}

/* ==== Constructor Failure Matrix ========================================= */

TEST(WindowsAudioDeviceTest, ConstructorThrowsAndReleasesComObjectsOnEveryHresultFailure)
{
    struct FailureCase
    {
        const char *label;
        bool withInitialSession;
        std::function<void(FakeDevice &, FakeAudioSessionControl *)> inject;
    };

    const std::vector<FailureCase> cases = {
        { "Activate(IAudioSessionManager2)", false, [](FakeDevice &d, FakeAudioSessionControl *) { d.faults().fail("Activate_IAudioSessionManager2", E_FAIL); } },
        { "GetSessionEnumerator", false, [](FakeDevice &d, FakeAudioSessionControl *) { d.sessionManager()->faults().fail("GetSessionEnumerator", E_FAIL); } },
        { "RegisterSessionNotification", false, [](FakeDevice &d, FakeAudioSessionControl *) { d.sessionManager()->faults().fail("RegisterSessionNotification", E_FAIL); } },
        { "GetCount", false, [](FakeDevice &d, FakeAudioSessionControl *) { d.sessionManager()->sessionEnumerator()->faults().fail("GetCount", E_FAIL); } },
        { "Activate(IAudioEndpointVolume)", false, [](FakeDevice &d, FakeAudioSessionControl *) { d.faults().fail("Activate_IAudioEndpointVolume", E_FAIL); } },
        { "Activate(IAudioMeterInformation)", false, [](FakeDevice &d, FakeAudioSessionControl *) { d.faults().fail("Activate_IAudioMeterInformation", E_FAIL); } },
        { "OpenPropertyStore", false, [](FakeDevice &d, FakeAudioSessionControl *) { d.faults().fail("OpenPropertyStore", E_FAIL); } },
        { "GetId", false, [](FakeDevice &d, FakeAudioSessionControl *) { d.faults().fail("GetId", E_FAIL); } },
        { "PropertyStore::GetValue", false, [](FakeDevice &d, FakeAudioSessionControl *) { d.propertyStore()->faults().fail("GetValue", E_FAIL); } },
        { "GetMasterVolumeLevelScalar", false, [](FakeDevice &d, FakeAudioSessionControl *) { d.endpointVolume()->faults().fail("GetMasterVolumeLevelScalar", E_FAIL); } },
        { "GetMute", false, [](FakeDevice &d, FakeAudioSessionControl *) { d.endpointVolume()->faults().fail("GetMute", E_FAIL); } },
        { "RegisterControlChangeNotify", false, [](FakeDevice &d, FakeAudioSessionControl *) { d.endpointVolume()->faults().fail("RegisterControlChangeNotify", E_FAIL); } },
        { "GetPeakValue", false, [](FakeDevice &d, FakeAudioSessionControl *) { d.meter()->faults().fail("GetPeakValue", E_FAIL); } },
        { "GetState", false, [](FakeDevice &d, FakeAudioSessionControl *) { d.faults().fail("GetState", E_FAIL); } },
        { "SessionEnumerator::GetSession", true, [](FakeDevice &d, FakeAudioSessionControl *) { d.sessionManager()->sessionEnumerator()->faults().fail("GetSession", E_FAIL); } },
        { "InitialSession::CtorFail", true, [](FakeDevice &, FakeAudioSessionControl *s) { s->faults().fail("GetProcessId", E_FAIL); } },
        { "LifetimeObserver::RegisterAudioSessionNotification", true, [](FakeDevice &, FakeAudioSessionControl *s) { s->faults().failOnce("RegisterAudioSessionNotification", E_FAIL, 1); } },
    };

    for (const auto &tc : cases)
    {
        SCOPED_TRACE(tc.label);
        auto fakeDev = makeFake<FakeDevice>(L"dev-fail", L"Broken Device");
        vmx::test::ComRef<FakeAudioSessionControl> fakeSess;
        if (tc.withInitialSession)
        {
            fakeSess = makeFake<FakeAudioSessionControl>(L"sess-init-fail", L"App");
            fakeDev->addSession(fakeSess);
        }

        tc.inject(*fakeDev, fakeSess.get());
        const LONG devStartRef = fakeDev->refCount();
        const LONG sessStartRef = fakeSess ? fakeSess->refCount() : 0;

        EXPECT_THROW((void)WindowsAudioDevice(fakeDev.get(), false), std::runtime_error);
        EXPECT_EQ(fakeDev->refCount(), devStartRef);
        if (fakeSess)
        {
            EXPECT_EQ(fakeSess->refCount(), sessStartRef);
            EXPECT_TRUE(fakeSess->allCallbacksUnregistered());
        }
        EXPECT_TRUE(fakeDev->allRefCountsAtBaseline());
        // A constructor that throws never runs the destructor: it must unregister itself.
        EXPECT_TRUE(fakeDev->allCallbacksUnregistered());
    }
}

/* ==== Non-Finite Volumes ================================================== */

TEST(WindowsAudioDeviceTest, ChangeVolumeIgnoresValuesThatAreNotFinite)
{
    auto fakeDev = makeFake<FakeDevice>(L"dev-nan", L"Speakers");
    {
        WindowsAudioDevice device(fakeDev.get(), false);
        ASSERT_TRUE(device.changeVolume(0.5f));

        for (float volume : { std::numeric_limits<float>::quiet_NaN(),
                              std::numeric_limits<float>::infinity(),
                              -std::numeric_limits<float>::infinity() })
        {
            SCOPED_TRACE(volume);
            EXPECT_FALSE(device.changeVolume(volume));
            EXPECT_FLOAT_EQ(fakeDev->endpointVolume()->volume(), 0.5f);
            EXPECT_FLOAT_EQ(device.getVolume(), 0.5f);
        }
    }
}
