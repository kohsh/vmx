#pragma once

/* ==== Standard Library Includes ========================================== */
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace vmx::test
{

/** @brief Writes one block of a `VS_VERSIONINFO` resource: @p value and @p children after @p key. */
inline std::vector<uint8_t> versionBlock(
    std::u16string_view key,
    const std::vector<uint8_t> &value,
    bool bText,
    const std::vector<std::vector<uint8_t>> &children = {}
)
{
    std::vector<uint8_t> out;
    const auto word = [&out](size_t v) {
        out.push_back(static_cast<uint8_t>(v & 0xFFU));
        out.push_back(static_cast<uint8_t>((v >> 8U) & 0xFFU));
    };
    const auto align = [&out] { out.resize((out.size() + 3U) & ~size_t{3U}); };
    word(0U); // The length, filled in below.
    word(bText ? value.size() / 2U : value.size());
    word(bText ? 1U : 0U);
    for (const char16_t c : key)
    {
        word(c);
    }
    word(0U);
    align();
    out.insert(out.end(), value.begin(), value.end());
    for (const auto &child : children)
    {
        align();
        out.insert(out.end(), child.begin(), child.end());
    }
    out[0] = static_cast<uint8_t>(out.size() & 0xFFU);
    out[1] = static_cast<uint8_t>((out.size() >> 8U) & 0xFFU);
    return out;
}

/** @brief @p text as a resource holds it: UTF-16 with a terminator. */
inline std::vector<uint8_t> versionText(std::u16string_view text)
{
    std::vector<uint8_t> out;
    for (const char16_t c : text)
    {
        out.push_back(static_cast<uint8_t>(c & 0xFFU));
        out.push_back(static_cast<uint8_t>(c >> 8U));
    }
    out.push_back(0U);
    out.push_back(0U);
    return out;
}

/** @brief One language's strings, as a `StringTable` block. */
struct VersionLanguage
{
    std::u16string table;       ///< The table's name, e.g. `040904b0`.
    std::vector<uint8_t> code;  ///< The four bytes that list it under `Translation`.
    std::u16string description; ///< Its `FileDescription`.
};

/** @brief A whole version resource with @p languages. */
inline std::vector<uint8_t> versionResource(const std::vector<VersionLanguage> &languages)
{
    std::vector<uint8_t> codes;
    std::vector<std::vector<uint8_t>> tables;
    for (const auto &language : languages)
    {
        codes.insert(codes.end(), language.code.begin(), language.code.end());
        tables.push_back(versionBlock(language.table, {}, true, {
            versionBlock(u"CompanyName", versionText(u"Someone"), true),
            versionBlock(u"FileDescription", versionText(language.description), true),
        }));
    }
    return versionBlock(u"VS_VERSION_INFO", std::vector<uint8_t>(52U, 0xABU), false, {
        versionBlock(u"StringFileInfo", {}, true, tables),
        versionBlock(u"VarFileInfo", {}, true, {versionBlock(u"Translation", codes, false)}),
    });
}

} // namespace vmx::test
