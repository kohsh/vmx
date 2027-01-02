#include "MacOSProcessPolicy.h"

#include <gtest/gtest.h>

using vmx::isMacOSTransientSystemProcess;
using vmx::isMacOSWebKitHelperProcess;
using vmx::resolveMacOSProcessIdentity;

namespace
{

constexpr const char* kCryptexWebKitGpuPath =
    "/System/Volumes/Preboot/Cryptexes/OS/System/Library/Frameworks/WebKit.framework/"
    "Versions/A/XPCServices/com.apple.WebKit.GPU.xpc/Contents/MacOS/com.apple.WebKit.GPU";

constexpr const char* kCryptexSafariPath =
    "/System/Volumes/Preboot/Cryptexes/App/System/Applications/Safari.app/Contents/MacOS/Safari";

} // namespace

TEST(MacOSProcessPolicyTest, RecognizesWebKitHelperProcesses)
{
    EXPECT_TRUE(isMacOSWebKitHelperProcess(kCryptexWebKitGpuPath, "com.apple.WebKit.GPU"));
    EXPECT_TRUE(isMacOSWebKitHelperProcess(kCryptexWebKitGpuPath, ""));
    EXPECT_TRUE(isMacOSWebKitHelperProcess("", "com.apple.WebKit.GPU"));
    EXPECT_TRUE(isMacOSWebKitHelperProcess("", "com.apple.WebKit.WebContent"));

    EXPECT_FALSE(isMacOSWebKitHelperProcess(kCryptexSafariPath, "com.apple.Safari"));
    EXPECT_FALSE(isMacOSWebKitHelperProcess("/Applications/Spotify.app/Contents/MacOS/Spotify", "com.spotify.client"));
    EXPECT_FALSE(isMacOSWebKitHelperProcess("/usr/sbin/systemsoundserverd", ""));
}

TEST(MacOSProcessPolicyTest, ClassifiesBuiltInTransientSystemProcesses)
{
    EXPECT_TRUE(isMacOSTransientSystemProcess(
        "/System/Library/CoreServices/PowerChime.app/Contents/MacOS/PowerChime",
        "com.apple.PowerChime"));
    EXPECT_TRUE(isMacOSTransientSystemProcess(
        "/System/Library/CoreServices/NotificationCenter.app/Contents/MacOS/NotificationCenter",
        "com.apple.notificationcenterui"));
    EXPECT_TRUE(isMacOSTransientSystemProcess(
        "/System/Library/CoreServices/ControlCenter.app/Contents/MacOS/ControlCenter",
        "com.apple.controlcenter"));
    EXPECT_TRUE(isMacOSTransientSystemProcess(
        "/System/Library/CoreServices/Finder.app/Contents/MacOS/Finder",
        "com.apple.finder"));
    EXPECT_TRUE(isMacOSTransientSystemProcess(
        "/System/Library/Frameworks/QuickLookUI.framework/Versions/A/XPCServices/"
        "QuickLookUIService.xpc/Contents/MacOS/QuickLookUIService",
        "com.apple.quicklook.QuickLookUIService"));
    EXPECT_TRUE(isMacOSTransientSystemProcess(
        "/System/Library/PrivateFrameworks/CoreSpeech.framework/corespeechd",
        "com.apple.corespeechd"));
    EXPECT_TRUE(isMacOSTransientSystemProcess(
        "/System/Volumes/Preboot/Cryptexes/Incoming/OS/System/Library/PrivateFrameworks/"
        "CoreSpeech.framework/corespeechd",
        "com.apple.corespeechd"));
    EXPECT_TRUE(isMacOSTransientSystemProcess("/usr/libexec/avconferenced", ""));
    EXPECT_TRUE(isMacOSTransientSystemProcess("/usr/libexec/heard", "com.apple.accessibility.heard"));
    EXPECT_TRUE(isMacOSTransientSystemProcess("/usr/libexec/AirPlayXPCHelper", ""));
    EXPECT_TRUE(isMacOSTransientSystemProcess("/usr/sbin/screencapture", ""));
    EXPECT_TRUE(isMacOSTransientSystemProcess("/usr/bin/afplay", ""));
    EXPECT_TRUE(isMacOSTransientSystemProcess("/usr/bin/say", ""));

    // Fallback when proc_pidpath() is unavailable.
    EXPECT_TRUE(isMacOSTransientSystemProcess("", "com.apple.PowerChime"));
    EXPECT_TRUE(isMacOSTransientSystemProcess("", "com.apple.notificationcenterui"));
    EXPECT_TRUE(isMacOSTransientSystemProcess("", "com.apple.accessibility.heard"));
}

TEST(MacOSProcessPolicyTest, KeepsSystemSoundsAndRegularAppsVisible)
{
    // System Sounds is pinned, not transient.
    EXPECT_FALSE(isMacOSTransientSystemProcess("/usr/sbin/systemsoundserverd", ""));
    EXPECT_FALSE(isMacOSTransientSystemProcess("", "com.apple.systemsoundserverd"));

    // User-facing macOS apps and third-party apps stay visible.
    EXPECT_FALSE(isMacOSTransientSystemProcess(
        "/System/Applications/Music.app/Contents/MacOS/Music", "com.apple.Music"));
    EXPECT_FALSE(isMacOSTransientSystemProcess(
        "/System/Applications/Utilities/Screen Sharing.app/Contents/MacOS/Screen Sharing",
        "com.apple.ScreenSharing"));
    EXPECT_FALSE(isMacOSTransientSystemProcess(
        "/System/Library/CoreServices/Applications/DVD Player.app/Contents/MacOS/DVD Player",
        "com.apple.DVDPlayer"));
    EXPECT_FALSE(isMacOSTransientSystemProcess(
        "/Applications/Google Chrome.app/Contents/Frameworks/Google Chrome Framework.framework/"
        "Versions/130/Helpers/Google Chrome Helper.app/Contents/MacOS/Google Chrome Helper",
        "com.google.Chrome.helper"));
    EXPECT_FALSE(isMacOSTransientSystemProcess(
        "/Users/kyle/Applications/YouTube.app/Contents/MacOS/WebApp", "com.apple.Safari.WebApp.123"));
    EXPECT_FALSE(isMacOSTransientSystemProcess("/opt/homebrew/bin/mpv", ""));
}

TEST(MacOSProcessPolicyTest, WebKitHelperFollowsResponsibleHostClassification)
{
    // Safari's WebKit.GPU is visible (Retained).
    EXPECT_FALSE(isMacOSTransientSystemProcess(
        kCryptexWebKitGpuPath, "com.apple.WebKit.GPU", kCryptexSafariPath));

    // If responsible PID lookup fails, do not hide WebKit.GPU (keep Safari visible).
    EXPECT_FALSE(isMacOSTransientSystemProcess(kCryptexWebKitGpuPath, "com.apple.WebKit.GPU", ""));
    EXPECT_FALSE(isMacOSTransientSystemProcess("", "com.apple.WebKit.GPU", ""));

    // A WebKit helper owned by a CoreServices agent stays transient.
    EXPECT_TRUE(isMacOSTransientSystemProcess(
        kCryptexWebKitGpuPath,
        "com.apple.WebKit.GPU",
        "/System/Library/CoreServices/CoreServicesUIAgent.app/Contents/MacOS/CoreServicesUIAgent"));
}

TEST(MacOSProcessPolicyTest, ResolvesSafariAndWebViewIdentityFromResponsibleApp)
{
    const auto safari = resolveMacOSProcessIdentity(
        kCryptexWebKitGpuPath, "com.apple.WebKit.GPU", 1234u, kCryptexSafariPath);
    EXPECT_EQ(safari.name, "Safari");
    EXPECT_EQ(safari.iconPath, "/System/Volumes/Preboot/Cryptexes/App/System/Applications/Safari.app");
    EXPECT_TRUE(safari.bResolvedFromResponsibleApp);

    const auto webApp = resolveMacOSProcessIdentity(
        kCryptexWebKitGpuPath,
        "com.apple.WebKit.GPU",
        2345u,
        "/Users/kyle/Applications/YouTube.app/Contents/MacOS/WebApp");
    EXPECT_EQ(webApp.name, "YouTube");
    EXPECT_EQ(webApp.iconPath, "/Users/kyle/Applications/YouTube.app");
    EXPECT_TRUE(webApp.bResolvedFromResponsibleApp);
}

TEST(MacOSProcessPolicyTest, ResolvesRegularAppsHelpersAndFallbacks)
{
    const auto chrome = resolveMacOSProcessIdentity(
        "/Applications/Google Chrome.app/Contents/Frameworks/Google Chrome Framework.framework/"
        "Versions/130/Helpers/Google Chrome Helper.app/Contents/MacOS/Google Chrome Helper",
        "com.google.Chrome.helper",
        3456u);
    EXPECT_EQ(chrome.name, "Google Chrome");
    EXPECT_EQ(chrome.iconPath, "/Applications/Google Chrome.app");
    EXPECT_FALSE(chrome.bResolvedFromResponsibleApp);

    const auto cli = resolveMacOSProcessIdentity("/opt/homebrew/bin/mpv", "", 4567u);
    EXPECT_EQ(cli.name, "mpv");
    EXPECT_TRUE(cli.iconPath.empty());
    EXPECT_FALSE(cli.bResolvedFromResponsibleApp);

    const auto byBundle = resolveMacOSProcessIdentity("", "com.apple.Music", 5678u);
    EXPECT_EQ(byBundle.name, "Music");
    EXPECT_TRUE(byBundle.iconPath.empty());

    const auto byPid = resolveMacOSProcessIdentity("", "", 6789u);
    EXPECT_EQ(byPid.name, "PID 6789");
    EXPECT_TRUE(byPid.iconPath.empty());
}

TEST(MacOSProcessPolicyTest, FallsBackWhenAPathOrBundleIdSaysLittle)
{
    // The responsible process isn't an app: the helper keeps its own name.
    const auto helper = resolveMacOSProcessIdentity(
        "/usr/libexec/com.apple.WebKit.GPU", "com.apple.WebKit.GPU", 10u, "/opt/homebrew/bin/browser");
    EXPECT_EQ(helper.name, "com.apple.WebKit.GPU");
    EXPECT_FALSE(helper.bResolvedFromResponsibleApp);

    // A bundle without a name of its own.
    EXPECT_EQ(resolveMacOSProcessIdentity("/opt/.app/Contents/MacOS/tool", "", 11u).name, "tool");
    EXPECT_EQ(resolveMacOSProcessIdentity("Player.app/Contents/MacOS/tool", "", 12u).name, "tool");
    EXPECT_EQ(resolveMacOSProcessIdentity("/opt/tools/", "", 13u).name, "/opt/tools/");

    // Bundle IDs without a last part to use.
    EXPECT_EQ(resolveMacOSProcessIdentity("", "player", 14u).name, "player");
    EXPECT_EQ(resolveMacOSProcessIdentity("", "com.example.", 15u).name, "com.example.");
}

TEST(MacOSProcessPolicyTest, AnXpcServiceInsideWebKitIsAHelperWhateverItsName)
{
    EXPECT_TRUE(isMacOSWebKitHelperProcess(
        "/System/Library/Frameworks/WebKit.framework/Versions/A/XPCServices/Other.xpc/Contents/MacOS/Other", ""));
    EXPECT_FALSE(isMacOSWebKitHelperProcess("/System/Library/Frameworks/WebKit.framework/Versions/A/tool", ""));
    EXPECT_FALSE(isMacOSWebKitHelperProcess("/Applications/Player.app/Contents/XPCServices/Other.xpc/Other", ""));
}

TEST(MacOSProcessPolicyTest, AnUnknownBundleIdWithoutAPathStaysVisible)
{
    EXPECT_FALSE(isMacOSTransientSystemProcess("", "com.example.player"));
    EXPECT_FALSE(isMacOSTransientSystemProcess("", ""));
}
