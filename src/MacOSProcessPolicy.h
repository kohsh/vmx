/**
 * @file MacOSProcessPolicy.h
 * @brief Pure C++ classification and identity resolution for macOS CoreAudio processes.
 * @ingroup internal_core
 */

#pragma once

/* ==== Application Includes =============================================== */
#include "SystemSounds.h"

/* ==== Standard Library Includes ========================================== */
#include <array>
#include <cstdint>
#include <string>
#include <string_view>

namespace vmx
{

/**
 * @brief Resolved user-facing name and icon bundle path for a macOS CoreAudio process.
 * @ingroup internal_core
 */
struct MacOSProcessIdentity
{
    std::string name;
    std::string iconPath;
    bool bResolvedFromResponsibleApp = false;
};

namespace detail
{

inline std::string_view executableBasename(std::string_view executablePath)
{
    const size_t slash = executablePath.rfind('/');
    return slash == std::string_view::npos ? executablePath : executablePath.substr(slash + 1);
}

inline bool extractAppBundleIdentity(std::string_view fullPath, std::string &outName, std::string &outAppPath)
{
    const size_t appPos = fullPath.find(".app/");
    if (appPos == std::string_view::npos)
    {
        return false;
    }

    outAppPath = std::string(fullPath.substr(0, appPos + 4));
    const size_t slashPos = fullPath.rfind('/', appPos);
    if (slashPos != std::string_view::npos && appPos > slashPos + 1)
    {
        outName = std::string(fullPath.substr(slashPos + 1, appPos - slashPos - 1));
        return true;
    }
    return false;
}

} // namespace detail

/**
 * @brief Returns true if a CoreAudio process is a WebKit XPC helper (e.g. `com.apple.WebKit.GPU`).
 * @ingroup internal_core
 *
 * Safari, Safari Web Apps, Mail, and third-party WKWebView apps emit audio from a shared
 * system `WebKit.framework` XPC service rather than their own `.app` executable. Resolving
 * the helper's responsible PID attributes that session back to its host application.
 */
inline bool isMacOSWebKitHelperProcess(std::string_view executablePath, std::string_view bundleId)
{
    constexpr std::string_view kWebKitPrefix = "com.apple.WebKit.";
    if (bundleId.starts_with(kWebKitPrefix))
    {
        return true;
    }

    const std::string_view exeName = detail::executableBasename(executablePath);
    if (exeName.starts_with(kWebKitPrefix))
    {
        return true;
    }

    return executablePath.find("/WebKit.framework/") != std::string_view::npos &&
           executablePath.find(".xpc/") != std::string_view::npos;
}

/**
 * @brief Returns true if a macOS CoreAudio process is a built-in transient system daemon/agent
 *        (e.g. `PowerChime`, `NotificationCenter`, `ControlCenter`, `avconferenced`, `heard`,
 *        `QuickLookUIService`, Siri/speech daemons) that should not appear in the session list.
 * @ingroup internal_core
 *
 * Transient processes are excluded from the visible session list and dropped immediately when
 * they stop outputting audio, while still contributing to the device's peak meter via hidden
 * monitor-only taps.
 *
 * `systemsoundserverd` is intentionally excluded (it is pinned as `"System Sounds"`).
 *
 * @param executablePath     Executable path of the CoreAudio process (`proc_pidpath`).
 * @param bundleId           CoreAudio's `kAudioProcessPropertyBundleID` for the process.
 * @param responsibleAppPath Optional executable path of the responsible host app for WebKit XPC helpers.
 */
inline bool isMacOSTransientSystemProcess(
    std::string_view executablePath,
    std::string_view bundleId,
    std::string_view responsibleAppPath = ""
)
{
    if (isMacOSSystemSoundsProcess(executablePath, bundleId))
    {
        return false;
    }

    const bool bWebKitHelper = isMacOSWebKitHelperProcess(executablePath, bundleId);
    const std::string_view effectivePath =
        (bWebKitHelper && !responsibleAppPath.empty()) ? responsibleAppPath : executablePath;

    // If a WebKit helper could not be attributed to a responsible host process, keep it
    // non-transient rather than risking hiding Safari or a WKWebView app.
    if (bWebKitHelper && responsibleAppPath.empty())
    {
        return false;
    }

    if (!effectivePath.empty())
    {
        // User-launched utilities under CoreServices/Applications (e.g. DVD Player.app)
        // behave like regular apps.
        if (effectivePath.starts_with("/System/Library/CoreServices/Applications/"))
        {
            return false;
        }

        constexpr std::array<std::string_view, 9> kTransientPathPrefixes = {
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
        for (const std::string_view prefix : kTransientPathPrefixes)
        {
            if (effectivePath.starts_with(prefix))
            {
                return true;
            }
        }
        return false;
    }

    if (bundleId.empty())
    {
        return false;
    }

    // Fallback when proc_pidpath() is unavailable.
    constexpr std::array<std::string_view, 17> kTransientBundleIds = {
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
    for (const std::string_view knownId : kTransientBundleIds)
    {
        if (bundleId == knownId)
        {
            return true;
        }
    }
    return false;
}

/**
 * @brief Resolves a display name and `.app` icon path for a non-System-Sounds macOS process.
 * @ingroup internal_core
 *
 * When @p executablePath / @p bundleId identifies a WebKit XPC helper and @p responsibleAppPath
 * points inside a `.app` bundle (such as Safari or a WKWebView app), the helper is attributed
 * to that host application.
 */
inline MacOSProcessIdentity resolveMacOSProcessIdentity(
    std::string_view executablePath,
    std::string_view bundleId,
    uint32_t pid,
    std::string_view responsibleAppPath = ""
)
{
    MacOSProcessIdentity identity;

    if (isMacOSWebKitHelperProcess(executablePath, bundleId) && !responsibleAppPath.empty())
    {
        if (detail::extractAppBundleIdentity(responsibleAppPath, identity.name, identity.iconPath))
        {
            identity.bResolvedFromResponsibleApp = true;
            return identity;
        }
    }

    if (!executablePath.empty())
    {
        if (detail::extractAppBundleIdentity(executablePath, identity.name, identity.iconPath))
        {
            return identity;
        }

        const std::string_view base = detail::executableBasename(executablePath);
        if (!base.empty())
        {
            identity.name = std::string(base);
            return identity;
        }
        identity.name = std::string(executablePath);
        return identity;
    }

    if (!bundleId.empty())
    {
        const size_t dotPos = bundleId.rfind('.');
        if (dotPos != std::string_view::npos && dotPos + 1 < bundleId.size())
        {
            identity.name = std::string(bundleId.substr(dotPos + 1));
            return identity;
        }
        identity.name = std::string(bundleId);
        return identity;
    }

    identity.name = "PID " + std::to_string(pid);
    return identity;
}

} // namespace vmx
