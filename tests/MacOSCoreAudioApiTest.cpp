#include <gtest/gtest.h>

#include "MacOSCoreAudioApi.h"

using vmx::MacOSCoreAudioApi;

TEST(MacOSCoreAudioApiTest, SystemTableHoldsTheSystemsFunctions)
{
    const MacOSCoreAudioApi &api = MacOSCoreAudioApi::system();

#define VMX_EXPECT_SYSTEM(function) EXPECT_EQ(api.function, &::function) << #function;
    VMX_COREAUDIO_FUNCTIONS(VMX_EXPECT_SYSTEM)
#undef VMX_EXPECT_SYSTEM
    EXPECT_NE(api.AudioHardwareCreateProcessTap, nullptr);
    EXPECT_NE(api.AudioHardwareDestroyProcessTap, nullptr);
    EXPECT_EQ(&api, &MacOSCoreAudioApi::system());
}
