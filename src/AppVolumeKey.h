/**
 * @file AppVolumeKey.h
 * @brief The name volume memory remembers an app's volume under.
 * @ingroup internal_core
 */

#pragma once

/* ==== Standard Library Includes ========================================== */
#include <string>
#include <string_view>

namespace vmx
{

/**
 * @brief The key volume memory keeps an app's volume under, or empty when
 *        the session can't be told apart from others.
 * @ingroup internal_core
 *
 * `system-sounds` for the system sounds session, else `icon:` and the icon
 * path (which names the app's bundle), else `name:` and the session name.
 * Control characters become spaces, so a key is always one line of the file.
 * These keys match the files VMX Deck wrote before VMX took this over.
 */
inline std::string
appVolumeKey
(
    bool               bSystemSounds,
    const std::string &iconPath,
    const std::string &name
)
{
    if (bSystemSounds)
    {
        return "system-sounds";
    }
    const std::string_view prefix = iconPath.empty() ? "name:" : "icon:";
    const std::string     &text   = iconPath.empty() ? name : iconPath;
    if (text.empty())
    {
        return {};
    }
    std::string key(prefix);
    key.reserve(prefix.size() + text.size());
    for (const char c : text)
    {
        const auto byte = static_cast<unsigned char>(c);
        key.push_back((byte < 0x20U || byte == 0x7FU) ? ' ' : c);
    }
    return key;
}

} // namespace vmx
