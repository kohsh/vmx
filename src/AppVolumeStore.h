/**
 * @file AppVolumeStore.h
 * @brief Each app's last volume, kept in a small text file.
 * @ingroup internal_core
 */

#pragma once

/* ==== Standard Library Includes ========================================== */
#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace vmx
{

/**
 * @brief Each app's last volume, by appVolumeKey(), kept in a text file.
 * @ingroup internal_core
 *
 * The file is a header line (`vmxdeck-app-volumes 1`, kept from the VMX Deck
 * files it replaces) then one `<volume>\t<key>` line per app, the volume in
 * ten-thousandths (0 to 10000), least recently changed first. It is replaced
 * atomically (written beside it, then renamed). Lines it can't read are
 * skipped. At most `kMaxEntries` apps are kept; the least recently changed
 * is forgotten first. Not thread-safe: VolumeMemory guards it.
 */
class AppVolumeStore
{
public: /* Constants */
    /** @brief The most apps remembered. */
    static constexpr size_t kMaxEntries = 512U;

public: /* Methods */
    /**
     * @brief Loads @p file, if it exists.
     * @param file Where volumes are kept; empty keeps them in memory only.
     */
    explicit AppVolumeStore(std::filesystem::path file);

    /** @brief Why the file could not be read, or empty. */
    const std::string &loadError() const { return m_loadError; }

    /** @brief The volume remembered for @p key, if any. */
    std::optional<float> find(const std::string &key) const;

    /**
     * @brief Remembers @p volume (clamped to 0 to 1) for @p key.
     * @return True if that changed what is remembered.
     */
    bool remember(const std::string &key, float volume);

    /** @brief How many apps are remembered. */
    size_t size() const { return m_entries.size(); }

    /**
     * @brief Writes the file (nothing to do without one).
     * @param[out] error Why it failed, when it does.
     * @return True on success.
     */
    bool save(std::string &error) const;

private: /* Methods */
    void load();

private: /* Members */
    std::filesystem::path m_file;
    std::string m_loadError;
    std::vector<std::pair<std::string, float>> m_entries; ///< (key, volume), least recently changed first.
};

} // namespace vmx
