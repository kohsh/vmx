/**
 * @file VolumeMemory.h
 * @brief Remembers each app's volume in a file, saving a moment after each change.
 * @ingroup internal_core
 */

#pragma once

/* ==== Library Includes =================================================== */
#include "AppVolumeStore.h"

/* ==== Standard Library Includes ========================================== */
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

namespace vmx
{

/**
 * @brief Thread-safe AppVolumeStore that writes its file in the background.
 * @ingroup internal_core
 *
 * A backend that acts on VolumeMixerOptions::volumeMemoryFile asks recall()
 * for a new session's volume and calls remember() whenever a session's
 * volume changes. A thread of its own writes the file `saveDelay` after the
 * first unsaved change, so a slider being dragged costs one write; the
 * destructor writes anything still unsaved.
 */
class VolumeMemory
{
public: /* Constants */
    /** @brief How long after a change the file is written, by default. */
    static constexpr std::chrono::milliseconds kDefaultSaveDelay{1000};

public: /* Methods */
    /** @brief Loads @p file and starts the saving thread. */
    explicit VolumeMemory(
        std::filesystem::path file,
        std::chrono::milliseconds saveDelay = kDefaultSaveDelay
    );

    /** @brief Stops the saving thread and writes any unsaved volumes. */
    ~VolumeMemory();

    VolumeMemory(const VolumeMemory &) = delete;
    VolumeMemory &operator=(const VolumeMemory &) = delete;

    /** @brief The volume remembered for @p key, if any. */
    std::optional<float> recall(const std::string &key) const;

    /** @brief Remembers @p volume for @p key (ignored when @p key is empty). */
    void remember(const std::string &key, float volume);

    /** @brief Writes any unsaved volumes now. */
    void flush();

    /** @brief The last problem reading or writing the file, or empty. */
    std::string lastError() const;

private: /* Methods */
    void run();
    void saveLocked(std::unique_lock<std::mutex> &lock);

private: /* Members */
    mutable std::mutex m_mutex;
    std::condition_variable m_cv;
    AppVolumeStore m_store;
    std::chrono::milliseconds m_saveDelay;
    std::string m_lastError;
    bool m_bDirty = false;
    bool m_bSaving = false;
    bool m_bStopping = false;
    std::thread m_thread;
};

} // namespace vmx
