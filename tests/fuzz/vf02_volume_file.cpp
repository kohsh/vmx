#include "AppVolumeStore.h"
#include "FuzzInput.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace
{

const std::filesystem::path &tempDir()
{
    static const std::filesystem::path dir = vmx::fuzz::processTempDir("vf02");
    return dir;
}

std::vector<std::string> splitLines(std::string_view text)
{
    std::vector<std::string> lines;
    size_t pos = 0;
    while (pos < text.size())
    {
        const size_t nl = text.find('\n', pos);
        if (nl == std::string_view::npos)
        {
            lines.emplace_back(text.substr(pos));
            break;
        }
        lines.emplace_back(text.substr(pos, nl - pos));
        pos = nl + 1;
    }
    return lines;
}

bool parseVolumeLine(std::string_view line, std::string &outKey, float &outVolume)
{
    if (!line.empty() && line.back() == '\r')
    {
        line.remove_suffix(1);
    }
    const size_t tab = line.find('\t');
    if (tab == std::string_view::npos || tab == 0 || tab + 1 >= line.size())
    {
        return false;
    }
    const std::string_view num = line.substr(0, tab);
    for (const char ch : num)
    {
        if (ch < '0' || ch > '9')
        {
            return false;
        }
    }
    uint64_t val = 0;
    for (const char ch : num)
    {
        val = val * 10u + static_cast<uint64_t>(ch - '0');
        if (val > 10000u)
        {
            return false;
        }
    }
    outVolume = static_cast<float>(val) / 10000.0f;
    outKey = std::string(line.substr(tab + 1));
    return true;
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    const std::filesystem::path path = tempDir() / "volumes.txt";
    {
        std::ofstream out(path, std::ios::trunc | std::ios::binary);
        FUZZ_CHECK(static_cast<bool>(out));
        if (size > 0)
        {
            out.write(reinterpret_cast<const char *>(data), static_cast<std::streamsize>(size));
        }
        out.flush();
        FUZZ_CHECK(static_cast<bool>(out));
    }

    const vmx::AppVolumeStore store(path);
    FUZZ_CHECK(store.size() <= vmx::AppVolumeStore::kMaxEntries);

    const std::string_view raw(reinterpret_cast<const char *>(data), size);
    const std::vector<std::string> lines = splitLines(raw);

    if (lines.empty())
    {
        FUZZ_CHECK(!store.loadError().empty());
        FUZZ_CHECK(store.size() == 0);
        return 0;
    }

    std::string header = lines[0];
    if (!header.empty() && header.back() == '\r')
    {
        header.pop_back();
    }
    if (header != "vmxdeck-app-volumes 1")
    {
        FUZZ_CHECK(!store.loadError().empty());
        FUZZ_CHECK(store.size() == 0);
        return 0;
    }

    FUZZ_CHECK(store.loadError().empty());

    std::vector<std::pair<std::string, float>> model;
    for (size_t i = 1; i < lines.size(); ++i)
    {
        std::string key;
        float vol = 0.0f;
        if (!parseVolumeLine(lines[i], key, vol))
        {
            continue;
        }
        auto it = std::find_if(model.begin(), model.end(),
            [&key](const auto &e) { return e.first == key; });
        if (it != model.end())
        {
            if (it->second != vol)
            {
                std::rotate(it, it + 1, model.end());
                model.back().second = vol;
            }
        }
        else
        {
            model.emplace_back(std::move(key), vol);
            if (model.size() > vmx::AppVolumeStore::kMaxEntries)
            {
                model.erase(model.begin());
            }
        }
    }

    FUZZ_CHECK(store.size() == model.size());
    for (const auto &[key, expectedVol] : model)
    {
        const auto got = store.find(key);
        FUZZ_CHECK(got.has_value());
        FUZZ_CHECK(std::isfinite(*got));
        FUZZ_CHECK(*got >= 0.0f && *got <= 1.0f);
        FUZZ_CHECK(*got == expectedVol);
    }

    return 0;
}
