#include <vmx/AudioDevice.h>
#include <vmx/AudioSession.h>
#include <vmx/VolumeMixer.h>
#include <vmx/mock/FakeVolumeMixer.h>
#include <vmx/mock/MockVolumeMixer.h>

#include <iostream>
#include <memory>

namespace
{

class SmokeSession : public vmx::AudioSession
{
public:
    SmokeSession()
    {
        updateName("SmokeSession");
        updateVolume(0.5f);
        updateProcessId(1234);
    }

    bool changeVolume(float volume) override { updateVolume(volume); return true; }
    bool changeMute(bool bMuted) override { updateMute(bMuted); return true; }
};

} // namespace

int main()
{
    // Verify factory symbol links cleanly against exported vmx::core and OS libs
    auto factoryPtr = &vmx::createVolumeMixer;
    if (factoryPtr == nullptr)
    {
        return 1;
    }

    SmokeSession session;
    if (session.getName() != "SmokeSession" || session.getProcessId() != 1234u)
    {
        return 1;
    }

    // Verify the exported vmx::mock target links and its headers install
    vmx::mock::MockVolumeMixer mockMixer;
    if (mockMixer.getDevices().size() != 2u)
    {
        return 1;
    }
    vmx::mock::FakeVolumeMixer fakeMixer;
    fakeMixer.addFakeDevice("fake", std::make_shared<vmx::mock::FakeAudioDevice>("Fake"));
    if (fakeMixer.getDevices().size() != 1u)
    {
        return 1;
    }

    std::cout << "vmx downstream find_package smoke test passed.\n";
    return 0;
}
