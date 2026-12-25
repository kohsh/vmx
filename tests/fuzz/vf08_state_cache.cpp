#include "FuzzInput.h"
#include "SessionStateCache.h"

#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <map>
#include <optional>
#include <string>

namespace
{

constexpr std::array<uint32_t, 4> kPids = { 0u, 100u, 101u, 102u };
constexpr std::array<const char *, 4> kKeys = { "", "appA", "appB", "appC" };

bool floatEq(float a, float b) noexcept
{
    if (std::isnan(a) && std::isnan(b))
    {
        return true;
    }
    return std::memcmp(&a, &b, sizeof(float)) == 0;
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    vmx::fuzz::FuzzInput input(data, size);

    vmx::SessionStateCache cache;
    std::map<uint32_t, float> pidVol;
    std::map<uint32_t, bool> pidMute;
    std::map<std::string, float> keyVol;
    std::map<std::string, bool> keyMute;

    const size_t ops = input.range<size_t>(1, 64);
    for (size_t i = 0; i < ops; ++i)
    {
        const uint8_t op = input.u8() % 3u;
        const uint32_t pid = kPids[input.u8() % kPids.size()];
        const std::string key = kKeys[input.u8() % kKeys.size()];

        if (op == 0u)
        {
            const float vol = input.levelFloat();
            cache.updateVolume(pid, key, vol);
            if (pid > 0u)
            {
                pidVol[pid] = vol;
                if (!pidMute.contains(pid))
                {
                    pidMute[pid] = false;
                }
            }
            if (!key.empty())
            {
                keyVol[key] = vol;
                if (!keyMute.contains(key))
                {
                    keyMute[key] = false;
                }
            }
        }
        else if (op == 1u)
        {
            const bool muted = input.bit();
            cache.updateMute(pid, key, muted);
            if (pid > 0u)
            {
                pidMute[pid] = muted;
                if (!pidVol.contains(pid))
                {
                    pidVol[pid] = 1.0f;
                }
            }
            if (!key.empty())
            {
                keyMute[key] = muted;
                if (!keyVol.contains(key))
                {
                    keyVol[key] = 1.0f;
                }
            }
        }
        else
        {
            const auto found = cache.find(pid, key);
            const auto looked = cache.lookup(pid, key);

            std::optional<vmx::SessionSettings> expected;
            if (pid > 0u && pidVol.contains(pid))
            {
                expected = vmx::SessionSettings{ pidVol.at(pid), pidMute.at(pid) };
            }
            else if (!key.empty() && keyVol.contains(key))
            {
                expected = vmx::SessionSettings{ keyVol.at(key), keyMute.at(key) };
            }

            FUZZ_CHECK(found.has_value() == expected.has_value());
            if (expected.has_value())
            {
                FUZZ_CHECK(floatEq(found->volume, expected->volume));
                FUZZ_CHECK(found->bMuted == expected->bMuted);
            }

            const vmx::SessionSettings def = expected.value_or(vmx::SessionSettings{ 1.0f, false });
            FUZZ_CHECK(floatEq(looked.volume, def.volume));
            FUZZ_CHECK(looked.bMuted == def.bMuted);
        }
    }

    return 0;
}
