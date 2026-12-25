#include "FuzzInput.h"
#include "MacOSProcessPolicy.h"
#include "SystemSounds.h"

#include <array>
#include <cstdint>
#include <string>
#include <string_view>

namespace
{

constexpr std::array<const char *, 18> kSamplePaths = {
    "",
    "/usr/sbin/systemsoundserverd",
    "systemsoundserverd",
    "/System/Library/CoreServices/PowerChime.app/Contents/MacOS/PowerChime",
    "/System/Library/CoreServices/Applications/DVD Player.app/Contents/MacOS/DVD Player",
    "/System/Cryptexes/OS/System/Library/Frameworks/WebKit.framework/Versions/A/XPCServices/com.apple.WebKit.GPU.xpc/Contents/MacOS/com.apple.WebKit.GPU",
    "/System/Cryptexes/Incoming/OS/System/Library/PrivateFrameworks/CoreSpeech.framework/corespeechd",
    "/System/Volumes/Preboot/Cryptexes/OS/System/Library/Frameworks/WebKit.framework/Versions/A/XPCServices/com.apple.WebKit.WebContent.xpc/Contents/MacOS/com.apple.WebKit.WebContent",
    "/System/Volumes/Preboot/Cryptexes/Incoming/OS/System/Library/CoreServices/ControlCenter.app/Contents/MacOS/ControlCenter",
    "/Library/Apple/System/Library/CoreServices/XProtect.app/Contents/MacOS/XProtect",
    "/usr/libexec/avconferenced",
    "/usr/sbin/screencapture",
    "/usr/bin/afplay",
    "/System/Applications/Music.app/Contents/MacOS/Music",
    "/System/Volumes/Preboot/Cryptexes/App/System/Applications/Safari.app/Contents/MacOS/Safari",
    "/Applications/Google Chrome.app/Contents/Frameworks/Google Chrome Framework.framework/Versions/130/Helpers/Google Chrome Helper.app/Contents/MacOS/Google Chrome Helper",
    "/Users/kyle/Applications/YouTube.app/Contents/MacOS/WebApp",
    "/opt/homebrew/bin/mpv",
};

constexpr std::array<const char *, 16> kSampleBundleIds = {
    "",
    "systemsoundserverd",
    "com.apple.systemsoundserverd",
    "com.apple.WebKit.GPU",
    "com.apple.WebKit.WebContent",
    "com.apple.Safari",
    "com.apple.PowerChime",
    "com.apple.notificationcenterui",
    "com.apple.controlcenter",
    "com.apple.accessibility.heard",
    "com.apple.avconferenced",
    "com.apple.corespeechd",
    "com.apple.quicklook.QuickLookUIService",
    "com.apple.Music",
    "com.google.Chrome.helper",
    "com.spotify.client",
};

std::string buildMutatedString(
    vmx::fuzz::FuzzInput &input,
    const char *dictChoice
)
{
    std::string base(dictChoice);
    const uint8_t mode = input.u8() % 5u;
    if (mode == 0u)
    {
        return base;
    }
    if (mode == 1u)
    {
        return input.bytes(48);
    }
    if (mode == 2u)
    {
        return base + input.bytes(16);
    }
    if (mode == 3u)
    {
        return input.bytes(16) + base;
    }
    if (!base.empty())
    {
        const size_t cut = input.range<size_t>(0, base.size());
        return base.substr(0, cut) + input.bytes(12);
    }
    return base;
}

bool refIsSystemSounds(std::string_view exe, std::string_view bundleId)
{
    const size_t slash = exe.rfind('/');
    const std::string_view base = (slash == std::string_view::npos) ? exe : exe.substr(slash + 1);
    return base == "systemsoundserverd" ||
           bundleId == "systemsoundserverd" ||
           bundleId == "com.apple.systemsoundserverd";
}

bool refIsWebKit(std::string_view exe, std::string_view bundleId)
{
    if (bundleId.starts_with("com.apple.WebKit."))
    {
        return true;
    }
    const size_t slash = exe.rfind('/');
    const std::string_view base = (slash == std::string_view::npos) ? exe : exe.substr(slash + 1);
    if (base.starts_with("com.apple.WebKit."))
    {
        return true;
    }
    return exe.find("/WebKit.framework/") != std::string_view::npos &&
           exe.find(".xpc/") != std::string_view::npos;
}

bool refIsTransient(std::string_view exe, std::string_view bundleId, std::string_view resp)
{
    if (refIsSystemSounds(exe, bundleId))
    {
        return false;
    }
    const bool webkit = refIsWebKit(exe, bundleId);
    if (webkit && resp.empty())
    {
        return false;
    }
    const std::string_view path = webkit ? resp : exe;
    if (!path.empty())
    {
        if (path.starts_with("/System/Library/CoreServices/Applications/"))
        {
            return false;
        }
        static constexpr std::array<std::string_view, 9> kPrefixes = {
            "/System/Library/",
            "/System/Cryptexes/OS/System/Library/",
            "/System/Cryptexes/Incoming/OS/System/Library/",
            "/System/Volumes/Preboot/Cryptexes/OS/System/Library/",
            "/System/Volumes/Preboot/Cryptexes/Incoming/OS/System/Library/",
            "/Library/Apple/System/Library/",
            "/usr/libexec/",
            "/usr/sbin/",
            "/usr/bin/",
        };
        for (const auto p : kPrefixes)
        {
            if (path.starts_with(p))
            {
                return true;
            }
        }
        return false;
    }
    static constexpr std::array<std::string_view, 17> kIds = {
        "com.apple.PowerChime",
        "com.apple.notificationcenterui",
        "com.apple.controlcenter",
        "com.apple.Siri",
        "com.apple.VoiceOver",
        "com.apple.finder",
        "com.apple.dock",
        "com.apple.accessibility.heard",
        "com.apple.avconferenced",
        "com.apple.CoreSpeech",
        "com.apple.corespeechd",
        "com.apple.sirittsd",
        "com.apple.assistantd",
        "com.apple.speech.speechsynthesisd",
        "com.apple.AirPlayXPCHelper",
        "com.apple.callservicesd",
        "com.apple.quicklook.QuickLookUIService",
    };
    for (const auto id : kIds)
    {
        if (bundleId == id)
        {
            return true;
        }
    }
    return false;
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    vmx::fuzz::FuzzInput input(data, size);

    const std::string exePath = buildMutatedString(input, kSamplePaths[input.u8() % kSamplePaths.size()]);
    const std::string bundleId = buildMutatedString(input, kSampleBundleIds[input.u8() % kSampleBundleIds.size()]);
    const std::string respPath = buildMutatedString(input, kSamplePaths[input.u8() % kSamplePaths.size()]);
    const uint32_t pid = input.u32();

    const bool sysSounds = vmx::isMacOSSystemSoundsProcess(exePath, bundleId);
    const bool webkit = vmx::isMacOSWebKitHelperProcess(exePath, bundleId);
    const bool transient = vmx::isMacOSTransientSystemProcess(exePath, bundleId, respPath);
    const auto identity = vmx::resolveMacOSProcessIdentity(exePath, bundleId, pid, respPath);

    FUZZ_CHECK(sysSounds == refIsSystemSounds(exePath, bundleId));
    FUZZ_CHECK(webkit == refIsWebKit(exePath, bundleId));
    FUZZ_CHECK(transient == refIsTransient(exePath, bundleId, respPath));

    if (sysSounds)
    {
        FUZZ_CHECK(!transient);
    }

    FUZZ_CHECK(!identity.name.empty());
    if (!identity.iconPath.empty())
    {
        FUZZ_CHECK(exePath.starts_with(identity.iconPath) || respPath.starts_with(identity.iconPath));
        FUZZ_CHECK(identity.iconPath.ends_with(".app"));
    }
    if (identity.bResolvedFromResponsibleApp)
    {
        FUZZ_CHECK(webkit);
        FUZZ_CHECK(!respPath.empty());
        FUZZ_CHECK(respPath.starts_with(identity.iconPath));
    }

    return 0;
}
