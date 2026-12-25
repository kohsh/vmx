#include "AppVolumeKey.h"
#include "AppVolumeStore.h"
#include "FuzzInput.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <optional>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace
{

const std::filesystem::path &tempDir()
{
    static const std::filesystem::path dir = vmx::fuzz::processTempDir("vf03");
    return dir;
}

float modelNormalizeVolume(float v) noexcept
{
    if (!std::isfinite(v))
    {
        return 0.0f;
    }
    const float clamped = std::clamp(v, 0.0f, 1.0f);
    return std::round(clamped * 10000.0f) / 10000.0f;
}

std::string readWholeFile(const std::filesystem::path &path)
{
    std::ifstream in(path, std::ios::binary);
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

void checkKeyIsSingleLine(const std::string &key)
{
    for (const char c : key)
    {
        const auto b = static_cast<unsigned char>(c);
        FUZZ_CHECK(b >= 0x20u && b != 0x7Fu);
    }
}

std::string makePoolKey(vmx::fuzz::FuzzInput &input)
{
    static constexpr std::array<const char *, 4> kIcons = {
        "",
        "/Applications/Music.app",
        "/Applications/App\nWith\rControls\tHere.app",
        "/Users/kyle/Apps/Video\x7FPlayer.app",
    };
    static constexpr std::array<const char *, 5> kNames = {
        "",
        "Browser",
        "Line1\nLine2",
        "Tab\tName\r\n",
        "Game",
    };

    const uint8_t kind = input.u8() % 4u;
    std::string key;
    if (kind == 0u)
    {
        key = vmx::appVolumeKey(input.bit(), kIcons[input.u8() % kIcons.size()], kNames[input.u8() % kNames.size()]);
    }
    else if (kind == 1u)
    {
        const uint16_t idx = input.range<uint16_t>(0, 600);
        key = vmx::appVolumeKey(false, "", "app-" + std::to_string(idx));
    }
    else if (kind == 2u)
    {
        key = vmx::appVolumeKey(false, input.bytes(24), input.bytes(24));
    }
    else
    {
        key = vmx::appVolumeKey(true, "/System/Library/Sound.appex", "System Sounds");
    }
    checkKeyIsSingleLine(key);
    return key;
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    vmx::fuzz::FuzzInput input(data, size);

    const std::filesystem::path path1 = tempDir() / "store1.txt";
    const std::filesystem::path path2 = tempDir() / "store2.txt";
    std::error_code ec;
    std::filesystem::remove(path1, ec);
    std::filesystem::remove(path2, ec);

    vmx::AppVolumeStore store(path1);
    FUZZ_CHECK(store.loadError().empty());

    std::vector<std::pair<std::string, float>> model;
    const size_t ops = input.range<size_t>(1, 64);

    auto modelRemember = [&](const std::string &key, float rawVol) -> bool
    {
        if (key.empty())
        {
            return false;
        }
        const float vol = modelNormalizeVolume(rawVol);
        auto it = std::find_if(model.begin(), model.end(),
            [&key](const auto &e) { return e.first == key; });
        if (it != model.end())
        {
            if (it->second == vol)
            {
                return false;
            }
            std::rotate(it, it + 1, model.end());
            model.back().second = vol;
            return true;
        }
        model.emplace_back(key, vol);
        if (model.size() > vmx::AppVolumeStore::kMaxEntries)
        {
            model.erase(model.begin());
        }
        return true;
    };

    for (size_t i = 0; i < ops; ++i)
    {
        const uint8_t op = input.u8() % 4u;
        if (op == 0u || op == 1u)
        {
            const std::string key = makePoolKey(input);
            const float vol = input.levelFloat();
            const bool actualChanged = store.remember(key, vol);
            const bool expectedChanged = modelRemember(key, vol);
            FUZZ_CHECK(actualChanged == expectedChanged);
            FUZZ_CHECK(store.size() == model.size());
        }
        else if (op == 2u)
        {
            const std::string key = makePoolKey(input);
            const auto actual = store.find(key);
            auto it = std::find_if(model.begin(), model.end(),
                [&key](const auto &e) { return e.first == key; });
            if (it == model.end())
            {
                FUZZ_CHECK(!actual.has_value());
            }
            else
            {
                FUZZ_CHECK(actual.has_value());
                FUZZ_CHECK(*actual == it->second);
            }
        }
        else
        {
            const uint16_t count = input.range<uint16_t>(1, 300);
            const uint16_t start = input.range<uint16_t>(0, 600);
            for (uint16_t k = 0; k < count; ++k)
            {
                const std::string key = vmx::appVolumeKey(false, "", "bulk-" + std::to_string((start + k) % 600u));
                checkKeyIsSingleLine(key);
                const float v = static_cast<float>((k % 11u)) * 0.1f;
                FUZZ_CHECK(store.remember(key, v) == modelRemember(key, v));
                FUZZ_CHECK(store.size() == model.size());
            }
        }
    }

    std::string err1;
    FUZZ_CHECK(store.save(err1));
    FUZZ_CHECK(err1.empty());

    const std::string saved1 = readWholeFile(path1);

    const vmx::AppVolumeStore reloaded(path1);
    FUZZ_CHECK(reloaded.loadError().empty());
    FUZZ_CHECK(reloaded.size() == model.size());

    for (const auto &[key, expectedVol] : model)
    {
        const auto got = reloaded.find(key);
        FUZZ_CHECK(got.has_value());
        FUZZ_CHECK(*got == expectedVol);
    }

    std::filesystem::remove(path1, ec);
    std::string err2;
    FUZZ_CHECK(reloaded.save(err2));
    FUZZ_CHECK(err2.empty());
    FUZZ_CHECK(saved1 == readWholeFile(path1));

    // Verify exact order in saved file matches model LRU order.
    std::string expectedFile = "vmxdeck-app-volumes 1\n";
    for (const auto &[key, expectedVol] : model)
    {
        expectedFile += std::to_string(std::lround(expectedVol * 10000.0f));
        expectedFile.push_back('\t');
        expectedFile += key;
        expectedFile.push_back('\n');
    }
    FUZZ_CHECK(saved1 == expectedFile);

    return 0;
}
