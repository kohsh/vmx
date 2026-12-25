/* ==== VMX Includes ======================================================= */
#include "VersionResource.h"
#include "VersionResourceBuilder.h"

/* ==== Third-Party Includes =============================================== */
#include <gtest/gtest.h>

/* ==== Standard Library Includes ========================================== */
#include <algorithm>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#ifdef _WIN32
#include <filesystem>
#include <format>
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace
{

using vmx::versionFileDescription;
using vmx::test::VersionLanguage;
using vmx::test::versionResource;

const VersionLanguage kEnglish{u"040904b0", {0x09, 0x04, 0xB0, 0x04}, u"Music Player"};
const VersionLanguage kGerman{u"040704B0", {0x07, 0x04, 0xB0, 0x04}, u"Musikspieler \u00FC"};

TEST(VersionResource, ReadsTheDescription)
{
    EXPECT_EQ(versionFileDescription(versionResource({kEnglish})), u"Music Player");
}

TEST(VersionResource, TakesTheFirstLanguageWithADescription)
{
    EXPECT_EQ(versionFileDescription(versionResource({kGerman, kEnglish})), kGerman.description);
    VersionLanguage empty = kGerman;
    empty.description.clear();
    EXPECT_EQ(versionFileDescription(versionResource({empty, kEnglish})), u"Music Player");
}

TEST(VersionResource, NothingToReadGivesNothing)
{
    EXPECT_TRUE(versionFileDescription({}).empty());
    EXPECT_TRUE(versionFileDescription(versionResource({})).empty());
    VersionLanguage unlisted = kEnglish;
    unlisted.code = {0x07, 0x04, 0xB0, 0x04};
    EXPECT_TRUE(versionFileDescription(versionResource({unlisted})).empty());
}

/* Each length in an exact allocation, so ASan sees a read one byte past it. */
TEST(VersionResource, EveryTruncationIsSafe)
{
    const auto whole = versionResource({kGerman, kEnglish});
    for (size_t size = 0; size < whole.size(); ++size)
    {
        const auto cut = std::make_unique<uint8_t[]>(size);
        std::copy_n(whole.begin(), size, cut.get());
        EXPECT_TRUE(versionFileDescription({cut.get(), size}).empty()) << size;
    }
}

TEST(VersionResource, ADescriptionWithoutATerminatorStopsAtItsBlock)
{
    using vmx::test::versionBlock;
    auto text = vmx::test::versionText(u"Open ended");
    text.resize(text.size() - 2U);
    const auto resource = versionBlock(u"VS_VERSION_INFO", {}, false, {
        versionBlock(u"VarFileInfo", {}, true, {versionBlock(u"Translation", kEnglish.code, false)}),
        versionBlock(u"StringFileInfo", {}, true, {versionBlock(kEnglish.table, {}, true, {
            versionBlock(u"FileDescription", text, true)})}),
    });
    EXPECT_EQ(versionFileDescription(resource), u"Open ended");
}

#ifdef _WIN32

/** @brief The description Windows' own lookup finds in @p data. */
std::wstring systemDescription(std::vector<uint8_t> &data)
{
    struct Language
    {
        WORD language;
        WORD codePage;
    };
    Language *pLanguages = nullptr;
    UINT size = 0;
    if (!VerQueryValueW(data.data(), L"\\VarFileInfo\\Translation", reinterpret_cast<LPVOID *>(&pLanguages), &size))
    {
        return {};
    }
    for (size_t i = 0; i < size / sizeof(Language); ++i)
    {
        const auto path = std::format(L"\\StringFileInfo\\{:04x}{:04x}\\FileDescription",
            pLanguages[i].language, pLanguages[i].codePage);
        wchar_t *pText = nullptr;
        UINT length = 0;
        if (VerQueryValueW(data.data(), path.c_str(), reinterpret_cast<LPVOID *>(&pText), &length) &&
            length > 0U && pText[0] != L'\0')
        {
            return pText;
        }
    }
    return {};
}

TEST(VersionResource, AgreesWithWindowsOnSystemPrograms)
{
    wchar_t folder[MAX_PATH] = {};
    ASSERT_NE(GetSystemDirectoryW(folder, MAX_PATH), 0U);
    size_t described = 0;
    for (const auto &entry : std::filesystem::directory_iterator(folder))
    {
        if (entry.path().extension() != L".exe")
        {
            continue;
        }
        const std::wstring path = entry.path().wstring();
        DWORD unused = 0;
        const DWORD size = GetFileVersionInfoSizeW(path.c_str(), &unused);
        std::vector<uint8_t> data(size);
        if (size == 0U || !GetFileVersionInfoW(path.c_str(), 0, size, data.data()))
        {
            continue;
        }
        const std::u16string ours = versionFileDescription(data);
        EXPECT_EQ(std::wstring(ours.begin(), ours.end()), systemDescription(data)) << entry.path();
        described += ours.empty() ? 0U : 1U;
    }
    EXPECT_GT(described, 50U);
}

#endif

} // namespace
