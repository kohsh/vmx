// Windows' endpoint notifications arrive on a thread of the audio service's that must not block:
// a callback that released a removed endpoint's audio objects there waited for itself, and the
// next UnregisterEndpointNotificationCallback (quitting VMX Deck) waited for it forever. Each
// callback must queue its event and return, whatever the mixer is doing.

#include "WindowsVolumeMixer.h"

#include <functiondiscoverykeys_devpkey.h>
#include <gtest/gtest.h>

#include <chrono>
#include <exception>
#include <functional>
#include <future>
#include <mutex>
#include <string>
#include <vector>

namespace vmx
{
struct WindowsVolumeMixerTestAccess
{
    static std::mutex &mutex(WindowsVolumeMixer &mixer) { return mixer.m_mutex; }
    static void drain(WindowsVolumeMixer &mixer) { mixer.m_deviceEvents.drain(); }
};
} // namespace vmx

using namespace std::chrono_literals;

TEST(WindowsNotificationClientTest, CallbacksQueueTheirEventWithoutWaitingOnTheMixer)
{
    std::unique_ptr<vmx::WindowsVolumeMixer> pMixer;
    try
    {
        pMixer = std::make_unique<vmx::WindowsVolumeMixer>();
    }
    catch (const std::exception &e)
    {
        GTEST_SKIP() << "no Windows audio service here: " << e.what();
    }
    auto *pClient = new vmx::CMMNotificationClient(*pMixer);
    const size_t devicesBefore = pMixer->getDevices().size();

    const wchar_t *id = L"{0.0.0.00000000}.{vmx-test-not-a-device}";
    const std::vector<std::pair<const char *, std::function<HRESULT()>>> callbacks = {
        {"OnDefaultDeviceChanged", [&] { return pClient->OnDefaultDeviceChanged(eRender, eConsole, id); }},
        {"OnDeviceAdded", [&] { return pClient->OnDeviceAdded(id); }},
        {"OnDeviceRemoved", [&] { return pClient->OnDeviceRemoved(id); }},
        {"OnDeviceStateChanged(active)", [&] { return pClient->OnDeviceStateChanged(id, DEVICE_STATE_ACTIVE); }},
        {"OnDeviceStateChanged(unplugged)", [&] { return pClient->OnDeviceStateChanged(id, DEVICE_STATE_UNPLUGGED); }},
        {"OnPropertyValueChanged(name)", [&] { return pClient->OnPropertyValueChanged(id, PKEY_Device_DeviceDesc); }},
    };

    std::vector<std::future<HRESULT>> calls;
    std::vector<bool> returned;
    {
        // The mixer is busy (its lock held, as while it opens or closes a device): a callback that
        // does the work itself waits here.
        std::unique_lock<std::mutex> busy(vmx::WindowsVolumeMixerTestAccess::mutex(*pMixer));
        for (const auto &callback : callbacks)
        {
            calls.push_back(std::async(std::launch::async, callback.second));
        }
        for (auto &call : calls)
        {
            returned.push_back(call.wait_for(5s) == std::future_status::ready);
        }
    }
    for (size_t i = 0; i < calls.size(); ++i)
    {
        EXPECT_TRUE(returned[i]) << callbacks[i].first << " waited for the mixer";
        EXPECT_EQ(calls[i].get(), S_OK) << callbacks[i].first;
    }

    // The queued events run once the mixer is free; none of them names a real device.
    vmx::WindowsVolumeMixerTestAccess::drain(*pMixer);
    EXPECT_EQ(pMixer->getDevices().size(), devicesBefore);
    pClient->Release();
}
