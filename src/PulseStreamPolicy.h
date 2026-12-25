/**
 * @file PulseStreamPolicy.h
 * @brief Decides which app a PulseAudio stream belongs to and converts its volumes.
 * @ingroup internal_linux
 *
 * Free of libpulse and of Linux, so its tests and fuzz target run on every platform.
 */

#pragma once

/* ==== Application Includes =============================================== */
#include "SystemSounds.h"

/* ==== Standard Library Includes ========================================== */
#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace vmx::pulse
{

/** @brief 100 % on libpulse's volume scale (`PA_VOLUME_NORM`). @ingroup internal_linux */
inline constexpr uint32_t kVolumeNorm = 0x10000U;
/** @brief The highest volume libpulse accepts (`PA_VOLUME_MAX`). @ingroup internal_linux */
inline constexpr uint32_t kVolumeMax = UINT32_MAX / 2U;
/** @brief What VolumeMixer::maxVolume() returns on Linux: 150 %, as in GNOME's and KDE's volume controls. @ingroup internal_linux */
inline constexpr float kMaxVolume = 1.5f;
/** @brief The highest volume that can be reported: `kVolumeMax` on vmx's scale. @ingroup internal_linux */
inline constexpr float kReportedVolumeLimit = static_cast<float>(kVolumeMax) / static_cast<float>(kVolumeNorm);

/** @brief What a stream says about itself; every field may be empty. @ingroup internal_linux */
struct StreamProperties
{
    std::string applicationName; ///< `application.name`
    std::string binary;          ///< `application.process.binary`
    std::string processId;       ///< `application.process.id`: the app's word, and a sandbox's own number inside one
    std::string peerProcessId;   ///< `pipewire.sec.pid`: PipeWire's word, set for its native clients
    std::string sandboxAppId;    ///< The Flatpak or Snap app ID
    std::string mediaRole;       ///< `media.role`
    std::string mediaName;       ///< The stream's own name, often the title being played
    std::string iconName;        ///< `application.icon_name`
};

/** @brief The app a stream belongs to. @ingroup internal_linux */
struct AppIdentity
{
    std::string key;      ///< Streams of one device with equal keys form one session; never empty
    std::string name;     ///< Display name; never empty
    std::string iconName; ///< Name of an icon from the desktop's theme, or empty
    uint32_t processId = 0;
    bool bSystemSounds = false;

    bool operator==(const AppIdentity &) const = default;
};

/** @brief Parses a whole string as a process ID; 0 if it isn't one. @ingroup internal_linux */
inline uint32_t
parseProcessId(std::string_view text)
{
    uint32_t pid = 0;
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), pid);
    return (error == std::errc() && end == text.data() + text.size() && pid <= INT32_MAX) ? pid : 0U;
}

/** @brief The program's name from `ALSA plug-in [name]`, which ALSA programs all report; other names as they are. @ingroup internal_linux */
inline std::string_view
stripAlsaPluginName(std::string_view name)
{
    constexpr std::string_view kPrefix = "ALSA plug-in [";
    if (name.starts_with(kPrefix) && name.ends_with(']') && name.size() > kPrefix.size() + 1U)
    {
        return name.substr(kPrefix.size(), name.size() - kPrefix.size() - 1U);
    }
    return name;
}

/**
 * @brief Identifies the app behind a stream.
 * @ingroup internal_linux
 *
 * Streams share a key if they share the first of these that exists: being an event
 * sound, the sandbox's app ID, the process, or the program and app name. The process
 * ID is paired with the program's name, since two sandboxes can both call theirs 2.
 */
inline AppIdentity
identifyApp(const StreamProperties &properties)
{
    AppIdentity app;
    app.iconName = properties.iconName;
    if (properties.mediaRole == "event")
    {
        app.key = "system-sounds";
        app.name = kSystemSoundsName;
        app.bSystemSounds = true;
        return app;
    }

    const std::string_view applicationName = stripAlsaPluginName(properties.applicationName);
    for (const std::string_view candidate :
         { applicationName, std::string_view(properties.binary), std::string_view(properties.sandboxAppId), std::string_view(properties.mediaName) })
    {
        if (!candidate.empty())
        {
            app.name = candidate;
            break;
        }
    }

    if (!properties.sandboxAppId.empty())
    {
        app.key = "app:" + properties.sandboxAppId;
    }
    else
    {
        app.processId = parseProcessId(properties.processId);
        if (app.processId == 0U)
        {
            app.processId = parseProcessId(properties.peerProcessId);
        }
        app.key = app.processId != 0U ? "pid:" + std::to_string(app.processId) + ":" + properties.binary
                                      : "name:" + properties.binary + ":" + app.name;
    }
    if (app.name.empty())
    {
        app.name = app.processId != 0U ? "PID " + std::to_string(app.processId) : "Unknown app";
    }
    return app;
}

/** @brief The loudest channel, as libpulse volume; 0 without channels. @ingroup internal_linux */
inline uint32_t
loudestChannel(const std::vector<uint32_t> &channels)
{
    return channels.empty() ? 0U : *std::max_element(channels.begin(), channels.end());
}

/** @brief A libpulse volume on vmx's scale, where 1.0 is 100 %. @ingroup internal_linux */
inline float
toVmxVolume(uint32_t volume)
{
    return static_cast<float>(static_cast<double>(std::min(volume, kVolumeMax)) / kVolumeNorm);
}

/** @brief A vmx volume from 0 to `kMaxVolume` on libpulse's scale; out of range values are clamped. @ingroup internal_linux */
inline uint32_t
toPulseVolume(float volume)
{
    return static_cast<uint32_t>(std::lround(static_cast<double>(std::clamp(volume, 0.0f, kMaxVolume)) * kVolumeNorm));
}

/**
 * @brief Scales @p channels so that a channel at @p loudest ends up at @p target.
 * @ingroup internal_linux
 *
 * Keeps the balance between channels and, with one @p loudest for all streams of an
 * app, between streams. From silence there is no balance to keep: all become @p target.
 */
inline std::vector<uint32_t>
scaleChannels(std::vector<uint32_t> channels, uint32_t loudest, uint32_t target)
{
    for (uint32_t &channel : channels)
    {
        channel = loudest == 0U
            ? target
            : static_cast<uint32_t>(std::min<uint64_t>((static_cast<uint64_t>(channel) * target + loudest / 2U) / loudest, kVolumeMax));
    }
    return channels;
}

} // namespace vmx::pulse
