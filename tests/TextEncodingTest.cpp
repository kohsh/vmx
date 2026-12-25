/* The conversions of system text to UTF-8, which exist on Windows and macOS only. */

#if defined(_WIN32) || defined(__APPLE__)

/* ==== VMX Includes ======================================================= */
#ifdef _WIN32
#include "WindowsUtils.h"
#else
#include "MacOSCoreAudioUtils.h"
#endif

/* ==== Third-Party Includes =============================================== */
#include <gtest/gtest.h>

/* ==== Standard Library Includes ========================================== */
#include <cstdint>
#include <random>
#include <string>

namespace
{

std::string toUtf8(const std::u16string &text)
{
#ifdef _WIN32
    return vmx::win::utf8Encode(std::wstring(text.begin(), text.end()));
#else
    const CFStringRef string = CFStringCreateWithCharacters(
        kCFAllocatorDefault, reinterpret_cast<const UniChar *>(text.data()), static_cast<CFIndex>(text.size()));
    std::string out = vmx::macos::cfStringToUtf8(string);
    CFRelease(string);
    return out;
#endif
}

/** @brief True if @p text is well-formed UTF-8: no stray, missing or overlong bytes, and no surrogates. */
bool isValidUtf8(const std::string &text)
{
    for (size_t i = 0; i < text.size();)
    {
        const auto lead = static_cast<uint8_t>(text[i]);
        const size_t length = lead < 0x80U ? 1U : (lead >> 5U) == 0x6U ? 2U : (lead >> 4U) == 0xEU ? 3U : (lead >> 3U) == 0x1EU ? 4U : 0U;
        if (length == 0U || i + length > text.size())
        {
            return false;
        }
        uint32_t code = length == 1U ? lead : lead & (0x7FU >> length);
        for (size_t k = 1; k < length; ++k)
        {
            const auto next = static_cast<uint8_t>(text[i + k]);
            if ((next & 0xC0U) != 0x80U)
            {
                return false;
            }
            code = (code << 6U) | (next & 0x3FU);
        }
        constexpr uint32_t kSmallest[] = {0U, 0U, 0x80U, 0x800U, 0x10000U};
        if (code < kSmallest[length] || code > 0x10FFFFU || (code >= 0xD800U && code < 0xE000U))
        {
            return false;
        }
        i += length;
    }
    return true;
}

TEST(TextEncoding, ConvertsText)
{
    EXPECT_EQ(toUtf8(u""), "");
    EXPECT_EQ(toUtf8(u"Caf\u00E9 \u20AC \U0001F3B5"), "Caf\xC3\xA9 \xE2\x82\xAC \xF0\x9F\x8E\xB5");
}

TEST(TextEncoding, AnyTextGivesValidUtf8)
{
    std::mt19937 random(1U);
    for (int round = 0; round < 20000; ++round)
    {
        std::u16string text;
        const size_t length = random() % 12U;
        for (size_t i = 0; i < length; ++i)
        {
            // Mostly surrogates, so that pairs come out whole, reversed and halved.
            const auto unit = static_cast<uint16_t>(random());
            text.push_back(static_cast<char16_t>(random() % 4U == 0U ? unit : 0xD800U | (unit & 0x7FFU)));
        }
        ASSERT_TRUE(isValidUtf8(toUtf8(text))) << "round " << round;
    }
}

} // namespace

#endif
