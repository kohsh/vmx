/**
 * @file VersionResource.h
 * @brief Bounds-checked reader for the version resource inside a Windows program (`VS_VERSIONINFO`).
 * @ingroup internal_core
 */

#pragma once

/* ==== Standard Library Includes ========================================== */
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace vmx
{

namespace detail
{

/**
 * @brief One block of a version resource: a length, a key, a value and child blocks.
 *
 * Offsets are from the start of the resource, whose blocks are all aligned to four bytes.
 * @ingroup internal_core
 */
struct VersionBlock
{
    size_t end = 0;           ///< One past the block's last byte.
    size_t valueBegin = 0;    ///< Where the value starts.
    size_t childrenBegin = 0; ///< Where the first child starts.
    std::u16string key;       ///< The block's name.
};

/** @brief Rounds @p offset up to a multiple of four. */
constexpr size_t alignVersionOffset(size_t offset) noexcept
{
    return (offset + 3U) & ~size_t{3U};
}

/** @brief Reads the little-endian 16-bit value at @p offset, which must leave room for it. */
inline uint16_t readVersionWord(std::span<const uint8_t> data, size_t offset) noexcept
{
    return static_cast<uint16_t>(data[offset] | (data[offset + 1U] << 8U));
}

/** @brief Reads UTF-16 text from @p begin up to a terminator or @p end; @p next is the offset after it. */
inline std::u16string readVersionText(std::span<const uint8_t> data, size_t begin, size_t end, size_t &next)
{
    std::u16string text;
    next = begin;
    while (next + 2U <= end)
    {
        const uint16_t unit = readVersionWord(data, next);
        next += 2U;
        if (unit == 0U)
        {
            break;
        }
        text.push_back(static_cast<char16_t>(unit));
    }
    return text;
}

/** @brief Reads the block at @p offset, which must fit before @p limit; empty if it doesn't. */
inline std::optional<VersionBlock> readVersionBlock(std::span<const uint8_t> data, size_t offset, size_t limit)
{
    constexpr size_t kHeaderSize = 6U; // Block length, value length, value type.
    if (offset > limit || limit - offset < kHeaderSize)
    {
        return std::nullopt;
    }
    const size_t length = readVersionWord(data, offset);
    if (length < kHeaderSize || length > limit - offset)
    {
        return std::nullopt;
    }
    const bool bText = readVersionWord(data, offset + 4U) == 1U;
    const size_t valueSize = size_t{readVersionWord(data, offset + 2U)} * (bText ? 2U : 1U);

    VersionBlock block;
    block.end = offset + length;
    size_t afterKey = 0;
    block.key = readVersionText(data, offset + kHeaderSize, block.end, afterKey);
    block.valueBegin = alignVersionOffset(afterKey);
    block.childrenBegin = alignVersionOffset(block.valueBegin + valueSize);
    return block;
}

/** @brief Compares block names the way Windows does, ignoring ASCII case. */
inline bool versionKeysEqual(std::u16string_view a, std::u16string_view b) noexcept
{
    const auto lower = [](char16_t c) { return (c >= u'A' && c <= u'Z') ? static_cast<char16_t>(c + 32) : c; };
    if (a.size() != b.size())
    {
        return false;
    }
    for (size_t i = 0; i < a.size(); ++i)
    {
        if (lower(a[i]) != lower(b[i]))
        {
            return false;
        }
    }
    return true;
}

/** @brief Finds @p parent's first child called @p key. */
inline std::optional<VersionBlock> findVersionChild(
    std::span<const uint8_t> data,
    const VersionBlock &parent,
    std::u16string_view key
)
{
    size_t offset = parent.childrenBegin;
    while (const auto child = readVersionBlock(data, offset, parent.end))
    {
        if (versionKeysEqual(child->key, key))
        {
            return child;
        }
        offset = alignVersionOffset(child->end);
    }
    return std::nullopt;
}

} // namespace detail

/**
 * @brief The program's description (`FileDescription`) in the version resource @p data.
 *
 * Tries the resource's languages in the order it lists them and returns the first description
 * that isn't empty. The bytes come from another program's file, so nothing in them is trusted:
 * a damaged resource gives an empty result.
 *
 * @param data The resource, as `GetFileVersionInfoW()` returns it.
 */
inline std::u16string versionFileDescription(std::span<const uint8_t> data)
{
    const auto root = detail::readVersionBlock(data, 0U, data.size());
    if (!root)
    {
        return {};
    }
    const auto variables = detail::findVersionChild(data, *root, u"VarFileInfo");
    const auto strings = detail::findVersionChild(data, *root, u"StringFileInfo");
    const auto languages = variables ? detail::findVersionChild(data, *variables, u"Translation") : std::nullopt;
    if (!strings || !languages)
    {
        return {};
    }

    for (size_t at = languages->valueBegin; at + 4U <= languages->end; at += 4U)
    {
        // A table's name is its language and code page, each as four hex digits.
        std::u16string table;
        for (const size_t word : {at, at + 2U})
        {
            const uint16_t value = detail::readVersionWord(data, word);
            for (int shift = 12; shift >= 0; shift -= 4)
            {
                table.push_back(u"0123456789abcdef"[(value >> shift) & 0xF]);
            }
        }
        const auto entries = detail::findVersionChild(data, *strings, table);
        const auto entry = entries ? detail::findVersionChild(data, *entries, u"FileDescription") : std::nullopt;
        if (entry)
        {
            size_t next = 0;
            std::u16string description = detail::readVersionText(data, entry->valueBegin, entry->end, next);
            if (!description.empty())
            {
                return description;
            }
        }
    }
    return {};
}

} // namespace vmx
