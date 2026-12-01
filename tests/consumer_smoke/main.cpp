#include <vmx/AudioDevice.h>
#include <vmx/AudioSession.h>
#include <vmx/VolumeMixer.h>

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

    std::cout << "vmx downstream find_package smoke test passed.\n";
    return 0;
}
