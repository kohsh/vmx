/**
 * @file VolumeMixerOptions.h
 * @brief Options for createVolumeMixer().
 * @ingroup public_api
 */

#pragma once

/* ==== Standard Library Includes ========================================== */
#include <filesystem>

namespace vmx
{

/**
 * @brief Opt-in behaviours of the mixer createVolumeMixer() makes.
 * @ingroup public_api
 *
 * Every platform accepts every option, so callers need no platform code; an
 * option a platform already provides, or cannot, does nothing there.
 */
struct VolumeMixerOptions
{
    /**
     * @brief Where to remember each app's volume; empty (the default) turns
     *        volume memory off.
     *
     * With a file, the mixer remembers each app's session volume whenever it
     * changes and gives the app that volume when its session next appears,
     * also after either the app or this process restarts. The file is
     * written a moment after a change and when the mixer is destroyed, and
     * its folder is created if needed. Mute is not remembered.
     *
     * Only macOS acts on it: Windows and Linux remember app volumes themselves.
     * See VolumeMixer::volumeMemoryError() for problems with the file.
     */
    std::filesystem::path volumeMemoryFile;
};

} // namespace vmx
