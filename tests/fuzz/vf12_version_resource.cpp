/* ==== VMX Includes ======================================================= */
#include "FuzzInput.h"
#include "VersionResource.h"
#include "VersionResourceBuilder.h"

/* ==== Standard Library Includes ========================================== */
#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>

namespace
{

using vmx::fuzz::FuzzInput;
using vmx::test::VersionLanguage;

/** @brief Whatever comes back must be text that is really in @p data, with no terminator inside. */
void checkComesFrom(const std::u16string &description, const std::vector<uint8_t> &data)
{
    if (description.empty())
    {
        return;
    }
    auto bytes = vmx::test::versionText(description);
    bytes.resize(bytes.size() - 2U);
    FUZZ_CHECK(description.find(u'\0') == std::u16string::npos);
    FUZZ_CHECK(std::search(data.begin(), data.end(), bytes.begin(), bytes.end()) != data.end());
}

/** @brief @p value as four hex digits, in either case. */
std::u16string hex(uint16_t value, bool bUpper)
{
    std::u16string out;
    for (int digit = 3; digit >= 0; --digit)
    {
        const int nibble = (value >> (digit * 4)) % 16;
        out.push_back(static_cast<char16_t>(nibble < 10 ? '0' + nibble : (bUpper ? 'A' : 'a') + nibble - 10));
    }
    return out;
}

/** @brief A well-formed resource, and the description it must give. */
std::vector<uint8_t> build(FuzzInput &in, std::u16string &expected)
{
    std::vector<VersionLanguage> languages;
    const size_t count = in.u8() % 5U;
    for (size_t i = 0; i < count; ++i)
    {
        // Few enough codes that languages repeat; then the first table counts. Between them, every letter.
        const auto language = static_cast<uint16_t>(0x0400U + in.u8() % 4U);
        const auto codePage = static_cast<uint16_t>(in.u8() % 2U == 0U ? 0x04B0U : 0xAFCDU);
        VersionLanguage entry;
        entry.table = hex(language, in.u8() % 2U == 0U) + hex(codePage, in.u8() % 2U == 0U);
        entry.code = {static_cast<uint8_t>(language & 0xFFU), static_cast<uint8_t>(language >> 8U),
                      static_cast<uint8_t>(codePage & 0xFFU), static_cast<uint8_t>(codePage >> 8U)};
        const size_t length = in.u8() % 24U;
        for (size_t c = 0; c < length; ++c)
        {
            const uint16_t unit = in.u16();
            entry.description.push_back(static_cast<char16_t>(unit == 0U ? 1U : unit));
        }
        languages.push_back(entry);
    }
    for (const auto &wanted : languages)
    {
        const auto first = std::find_if(languages.begin(), languages.end(),
            [&wanted](const VersionLanguage &other) { return other.code == wanted.code; });
        if (!first->description.empty())
        {
            expected = first->description;
            break;
        }
    }
    return vmx::test::versionResource(languages);
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    FuzzInput in(data, size);
    std::vector<uint8_t> resource;
    const uint8_t mode = in.u8() % 3U;
    if (mode == 0U)
    {
        resource.assign(data + std::min<size_t>(size, 1U), data + size);
    }
    else
    {
        std::u16string expected;
        resource = build(in, expected);
        if (mode == 1U)
        {
            FUZZ_CHECK(vmx::versionFileDescription(resource) == expected);
        }
        else
        {
            // Damage a few bytes, or cut the end off.
            for (size_t i = 0; i < 4U && !in.empty(); ++i)
            {
                resource[in.u16() % resource.size()] = in.u8();
            }
            resource.resize(resource.size() - in.u8() % resource.size());
        }
    }
    resource.shrink_to_fit(); // So that a read past the end is one ASan sees.
    checkComesFrom(vmx::versionFileDescription(resource), resource);
    return 0;
}
