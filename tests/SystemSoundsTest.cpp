#include "SystemSounds.h"

#include <gtest/gtest.h>

using vmx::isMacOSSystemSoundsProcess;

TEST(SystemSoundsTest, RecognizesTheMacOSSystemSoundsDaemon)
{
    EXPECT_TRUE(isMacOSSystemSoundsProcess("/usr/sbin/systemsoundserverd", ""));
    EXPECT_TRUE(isMacOSSystemSoundsProcess("", "systemsoundserverd"));
    EXPECT_TRUE(isMacOSSystemSoundsProcess("", "com.apple.systemsoundserverd"));
    EXPECT_TRUE(isMacOSSystemSoundsProcess("systemsoundserverd", ""));
}

TEST(SystemSoundsTest, IgnoresOtherProcesses)
{
    EXPECT_FALSE(isMacOSSystemSoundsProcess("", ""));
    EXPECT_FALSE(isMacOSSystemSoundsProcess("/Applications/Safari.app/Contents/MacOS/Safari", "com.apple.Safari"));
    EXPECT_FALSE(isMacOSSystemSoundsProcess("/usr/sbin/systemsoundserverd-helper", ""));
    EXPECT_FALSE(isMacOSSystemSoundsProcess("/opt/systemsoundserverd/bin/other", "other"));
}
