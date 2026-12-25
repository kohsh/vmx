#include "FuzzInput.h"
#include "ProcessDeviceTracker.h"

#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <vector>

namespace
{

struct RoundSnapshot
{
    std::set<uint32_t> activeProcesses;
    std::map<uint32_t, std::set<uint32_t>> currentProcessDevices;
    std::set<uint32_t> knownDevices;
    std::optional<uint32_t> defaultDeviceId;
    std::map<uint32_t, uint32_t> pinnedProcesses;
};

// Completely independent, stateless model that computes round `targetRound`
// from scratch over the recorded history of rounds `0..targetRound`.
std::map<uint32_t, std::set<uint32_t>> slowHistoryModel(
    const std::vector<RoundSnapshot> &history,
    size_t targetRound
)
{
    std::map<uint32_t, std::set<uint32_t>> output;
    const RoundSnapshot &cur = history[targetRound];

    for (const uint32_t proc : cur.activeProcesses)
    {
        // Find the start of the current contiguous active run for `proc`.
        size_t runStart = targetRound;
        while (runStart > 0 && history[runStart - 1].activeProcesses.contains(proc))
        {
            --runStart;
        }

        std::set<uint32_t> procDevices;
        std::optional<uint32_t> prevValidDefault;
        if (runStart > 0)
        {
            const auto &prevSnap = history[runStart - 1];
            if (prevSnap.defaultDeviceId.has_value() && prevSnap.knownDevices.contains(*prevSnap.defaultDeviceId))
            {
                prevValidDefault = prevSnap.defaultDeviceId;
            }
        }

        for (size_t r = runStart; r <= targetRound; ++r)
        {
            const RoundSnapshot &snap = history[r];
            const std::optional<uint32_t> curValidDefault =
                (snap.defaultDeviceId.has_value() && snap.knownDevices.contains(*snap.defaultDeviceId))
                ? snap.defaultDeviceId
                : std::nullopt;

            std::set<uint32_t> playingKnown;
            if (auto it = snap.currentProcessDevices.find(proc); it != snap.currentProcessDevices.end())
            {
                for (const uint32_t d : it->second)
                {
                    if (snap.knownDevices.contains(d))
                    {
                        playingKnown.insert(d);
                    }
                }
            }

            if (!playingKnown.empty())
            {
                procDevices = std::move(playingKnown);
            }
            else if (auto pinIt = snap.pinnedProcesses.find(proc);
                     pinIt != snap.pinnedProcesses.end() && snap.knownDevices.contains(pinIt->second))
            {
                procDevices = { pinIt->second };
            }
            else if (!procDevices.empty())
            {
                const bool defaultChanged =
                    prevValidDefault.has_value() &&
                    curValidDefault.has_value() &&
                    *prevValidDefault != *curValidDefault;
                std::set<uint32_t> nextDevices;
                for (const uint32_t d : procDevices)
                {
                    if (defaultChanged && d == *prevValidDefault)
                    {
                        nextDevices.insert(*curValidDefault);
                    }
                    else if (snap.knownDevices.contains(d))
                    {
                        nextDevices.insert(d);
                    }
                }
                procDevices = std::move(nextDevices);
            }

            prevValidDefault = curValidDefault;
        }

        for (const uint32_t d : procDevices)
        {
            output[d].insert(proc);
        }
    }

    return output;
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    vmx::fuzz::FuzzInput input(data, size);

    vmx::ProcessDeviceTracker<uint32_t, uint32_t> tracker;
    std::vector<RoundSnapshot> history;

    const size_t roundCount = input.range<size_t>(1, 24);
    for (size_t r = 0; r < roundCount; ++r)
    {
        RoundSnapshot snap;
        const uint8_t activeMask = input.u8();
        for (uint32_t p = 1; p <= 8; ++p)
        {
            if ((activeMask & (1u << (p - 1u))) != 0u)
            {
                snap.activeProcesses.insert(p);
            }
        }

        const uint8_t knownMask = input.u8();
        for (uint32_t d = 1; d <= 4; ++d)
        {
            if ((knownMask & (1u << (d - 1u))) != 0u)
            {
                snap.knownDevices.insert(d);
            }
        }

        const uint8_t defChoice = input.u8() % 6u;
        if (defChoice >= 1u && defChoice <= 5u)
        {
            snap.defaultDeviceId = defChoice; // 5 may be an unknown device
        }

        for (uint32_t p = 1; p <= 8; ++p)
        {
            const uint8_t devMask = input.u8() & 0x3Fu; // devices 1..6 (5,6 unknown)
            if (devMask != 0u)
            {
                std::set<uint32_t> devs;
                for (uint32_t d = 1; d <= 6; ++d)
                {
                    if ((devMask & (1u << (d - 1u))) != 0u)
                    {
                        devs.insert(d);
                    }
                }
                snap.currentProcessDevices.emplace(p, std::move(devs));
            }
        }

        const size_t pinCount = input.range<size_t>(0, 2);
        for (size_t i = 0; i < pinCount; ++i)
        {
            const uint32_t p = input.range<uint32_t>(1, 8);
            const uint32_t d = input.range<uint32_t>(1, 5);
            snap.pinnedProcesses[p] = d;
        }

        const auto actual = tracker.resolve(
            snap.activeProcesses,
            snap.currentProcessDevices,
            snap.knownDevices,
            snap.defaultDeviceId,
            snap.pinnedProcesses
        );

        history.push_back(snap);
        const auto expected = slowHistoryModel(history, r);

        FUZZ_CHECK(actual == expected);

        // Explicit property checks:
        for (const auto &[devId, procs] : actual)
        {
            FUZZ_CHECK(snap.knownDevices.contains(devId));
            FUZZ_CHECK(!procs.empty());
            for (const uint32_t p : procs)
            {
                FUZZ_CHECK(snap.activeProcesses.contains(p));
            }
        }

        for (const uint32_t p : snap.activeProcesses)
        {
            std::set<uint32_t> playingKnown;
            if (auto it = snap.currentProcessDevices.find(p); it != snap.currentProcessDevices.end())
            {
                for (const uint32_t d : it->second)
                {
                    if (snap.knownDevices.contains(d))
                    {
                        playingKnown.insert(d);
                    }
                }
            }
            if (!playingKnown.empty())
            {
                for (const uint32_t d : snap.knownDevices)
                {
                    const auto devIt = actual.find(d);
                    const bool present = (devIt != actual.end()) && devIt->second.contains(p);
                    FUZZ_CHECK(present == playingKnown.contains(d));
                }
            }
        }
    }

    return 0;
}
