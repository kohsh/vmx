/**
 * @file SystemSounds.h
 * @brief Recognizes the OS system sounds session and names it the same way on every platform.
 * @ingroup internal_core
 */

#pragma once

/* ==== Standard Library Includes ========================================== */
#include <string_view>

namespace vmx
{

/** @brief Display name of the OS system sounds session (alerts, UI sound effects) on every platform. @ingroup internal_core */
inline constexpr std::string_view kSystemSoundsName = "System Sounds";

/**
 * @brief Icon for the macOS system sounds session: the System Settings Sound pane's
 *        extension, whose Finder icon is the speaker icon macOS shows for Sound.
 *        `systemsoundserverd` is a daemon without an icon of its own.
 * @ingroup internal_core
 */
inline constexpr std::string_view kMacOSSystemSoundsIconPath = "/System/Library/ExtensionKit/Extensions/Sound.appex";

/**
 * @brief Returns true if a CoreAudio process is `systemsoundserverd`, the macOS daemon that
 *        plays alerts and UI sound effects (the counterpart of Windows' System Sounds session).
 * @ingroup internal_core
 *
 * Platform-independent so `tests/SystemSoundsTest.cpp` checks it on every platform.
 *
 * @param executablePath Full executable path of the process (from `proc_pidpath()`), or empty.
 * @param bundleId       CoreAudio's `kAudioProcessPropertyBundleID` for the process, or empty.
 */
inline bool isMacOSSystemSoundsProcess(std::string_view executablePath, std::string_view bundleId)
{
    constexpr std::string_view kDaemon = "systemsoundserverd";
    const size_t slash = executablePath.rfind('/');
    const std::string_view exeName =
        slash == std::string_view::npos ? executablePath : executablePath.substr(slash + 1);
    return exeName == kDaemon || bundleId == kDaemon || bundleId == "com.apple.systemsoundserverd";
}

} // namespace vmx
