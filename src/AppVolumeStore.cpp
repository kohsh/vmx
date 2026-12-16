/**
 * @file AppVolumeStore.cpp
 * @brief Reads and writes the app volume file.
 * @ingroup internal_core
 */

/* ==== Library Includes =================================================== */
#include "AppVolumeStore.h"

/* ==== Standard Library Includes ========================================== */
#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <string_view>
#include <system_error>

namespace vmx
{

namespace
{

constexpr std::string_view kFileHeader = "vmxdeck-app-volumes 1";

/** @brief Volumes are kept as whole ten-thousandths. */
constexpr float kVolumeScale = 10000.0F;

/** @brief @p volume within 0 to 1 (NaN becomes 0). */
float
clampVolume
(
    float volume
)
{
    if (!std::isfinite(volume))
    {
        return 0.0F;
    }
    return std::clamp(volume, 0.0F, 1.0F);
}

/** @brief Reads one `<volume>\t<key>` line. */
bool
parseLine
(
    std::string_view line,
    std::string &key,
    float &volume
)
{
    if (!line.empty() && line.back() == '\r')
    {
        line.remove_suffix(1);
    }
    const size_t tab = line.find('\t');
    if (tab == std::string_view::npos || tab == 0U || tab + 1U >= line.size())
    {
        return false;
    }
    const std::string_view number = line.substr(0, tab);
    uint32_t units = 0U;
    const auto [end, result] = std::from_chars(number.data(), number.data() + number.size(), units);
    if (result != std::errc{} || end != number.data() + number.size() ||
        units > static_cast<uint32_t>(kVolumeScale))
    {
        return false;
    }
    volume = static_cast<float>(units) / kVolumeScale;
    key = std::string(line.substr(tab + 1U));
    return true;
}

} // namespace

AppVolumeStore::AppVolumeStore
(
    std::filesystem::path file
)
  : m_file(std::move(file))
{
    load();
}

std::optional<float>
AppVolumeStore::find
(
    const std::string &key
) const
{
    const auto it = std::find_if(m_entries.begin(), m_entries.end(),
        [&key](const auto &entry) { return entry.first == key; });
    if (it == m_entries.end())
    {
        return std::nullopt;
    }
    return it->second;
}

bool
AppVolumeStore::remember
(
    const std::string &key,
    float volume
)
{
    if (key.empty())
    {
        return false;
    }
    // Kept to the file's precision, so a reload compares equal.
    volume = std::round(clampVolume(volume) * kVolumeScale) / kVolumeScale;
    const auto it = std::find_if(m_entries.begin(), m_entries.end(),
        [&key](const auto &entry) { return entry.first == key; });
    if (it != m_entries.end())
    {
        if (it->second == volume)
        {
            return false;
        }
        // The most recently changed goes last.
        std::rotate(it, it + 1, m_entries.end());
        m_entries.back().second = volume;
        return true;
    }
    m_entries.emplace_back(key, volume);
    if (m_entries.size() > kMaxEntries)
    {
        m_entries.erase(m_entries.begin());
    }
    return true;
}

bool
AppVolumeStore::save
(
    std::string &error
) const
{
    if (m_file.empty())
    {
        return true;
    }
    std::error_code ec;
    if (m_file.has_parent_path())
    {
        std::filesystem::create_directories(m_file.parent_path(), ec);
    }
    auto temp = m_file;
    temp += ".tmp";
    {
        std::ofstream out(temp, std::ios::trunc | std::ios::binary);
        if (!out)
        {
            error = "can't write " + temp.string();
            return false;
        }
        out << kFileHeader << '\n';
        for (const auto &[key, volume] : m_entries)
        {
            out << std::lround(volume * kVolumeScale) << '\t' << key << '\n';
        }
        out.flush();
        if (!out)
        {
            error = "can't write " + temp.string();
            std::filesystem::remove(temp, ec);
            return false;
        }
    }
    std::filesystem::rename(temp, m_file, ec);
    if (ec)
    {
        error = "can't replace " + m_file.string() + ": " + ec.message();
        std::filesystem::remove(temp, ec);
        return false;
    }
    return true;
}

void
AppVolumeStore::load()
{
    if (m_file.empty())
    {
        return;
    }
    std::error_code ec;
    if (!std::filesystem::exists(m_file, ec))
    {
        return;
    }
    std::ifstream in(m_file, std::ios::binary);
    std::string line;
    if (!in || !std::getline(in, line))
    {
        m_loadError = "can't read " + m_file.string();
        return;
    }
    if (!line.empty() && line.back() == '\r')
    {
        line.pop_back();
    }
    if (line != kFileHeader)
    {
        m_loadError = m_file.string() + " is not an app volume file";
        return;
    }
    while (std::getline(in, line))
    {
        std::string key;
        float volume = 0.0F;
        if (parseLine(line, key, volume))
        {
            (void)remember(key, volume);
        }
    }
}

} // namespace vmx
