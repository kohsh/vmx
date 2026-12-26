#include "FuzzInput.h"
#include "PulseMeterBuffer.h"
#include "PulseStreamPolicy.h"

#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

// VF-15: what a stream says about itself (any program can say anything) and its volumes.
extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    using namespace vmx::pulse;
    vmx::fuzz::FuzzInput in(data, size);

    static const char *const kWords[] = { "", "event", "music", "42", "2", "0", "-1", "4294967296", "firefox", "ALSA plug-in [x]", "ALSA plug-in []", "ALSA plug-in [", "org.mozilla.firefox" };
    const auto word = [&in]() -> std::string {
        const uint8_t pick = in.u8();
        return pick % 4U == 0U ? in.bytes(24) : kWords[pick % std::size(kWords)];
    };
    const auto properties = [&] {
        StreamProperties p;
        for (std::string *pField : { &p.applicationName, &p.binary, &p.processId, &p.peerProcessId, &p.sandboxAppId, &p.mediaRole, &p.mediaName, &p.iconName })
        {
            *pField = word();
        }
        return p;
    };
    const StreamProperties a = properties();
    StreamProperties b = in.bit() ? a : properties();
    const AppIdentity appA = identifyApp(a);
    const AppIdentity appB = identifyApp(b);
    for (const AppIdentity *pApp : { &appA, &appB })
    {
        FUZZ_CHECK(!pApp->key.empty());
        FUZZ_CHECK(!pApp->name.empty());
        FUZZ_CHECK(pApp->processId <= INT32_MAX);
    }
    FUZZ_CHECK(appA.bSystemSounds == (a.mediaRole == "event"));
    FUZZ_CHECK(appA == identifyApp(a));
    if (!appA.bSystemSounds && !appB.bSystemSounds)
    {
        if (a.sandboxAppId != b.sandboxAppId)
        {
            FUZZ_CHECK(appA.key != appB.key); // Never mix two sandboxed apps, or one with the outside
        }
        else if (!a.sandboxAppId.empty())
        {
            FUZZ_CHECK(appA.key == appB.key);
            FUZZ_CHECK(appA.processId == 0U); // A sandbox's own number would mislead
        }
        else if (appA.processId != appB.processId)
        {
            FUZZ_CHECK(appA.key != appB.key);
        }
    }
    b = a;
    b.mediaName = word(); // The next song: the same app, unless nothing else names it
    if (!a.applicationName.empty() || !a.binary.empty() || !a.sandboxAppId.empty())
    {
        FUZZ_CHECK(identifyApp(b) == appA);
    }

    std::vector<uint32_t> channels(in.u8() % 33U);
    for (uint32_t &channel : channels)
    {
        channel = in.bit() ? in.u32() : in.u32() % (2U * kVolumeNorm);
    }
    const uint32_t loudest = loudestChannel(channels);
    const float wanted = in.levelFloat();
    if (std::isfinite(wanted))
    {
        const uint32_t target = toPulseVolume(wanted);
        FUZZ_CHECK(target <= kVolumeNorm * 3U / 2U);
        const std::vector<uint32_t> scaled = scaleChannels(channels, loudest, target);
        FUZZ_CHECK(scaled.size() == channels.size());
        if (!scaled.empty())
        {
            FUZZ_CHECK(loudestChannel(scaled) == target);
        }
        for (size_t i = 0; i + 1U < scaled.size(); i++)
        {
            FUZZ_CHECK(channels[i] > channels[i + 1U] ? scaled[i] >= scaled[i + 1U] : scaled[i] <= scaled[i + 1U]);
        }
        FUZZ_CHECK(std::fabs(toVmxVolume(target) - std::clamp(wanted, 0.0f, kMaxVolume)) < 1e-4f);
    }
    FUZZ_CHECK(toVmxVolume(loudest) >= 0.0f && toVmxVolume(loudest) <= kReportedVolumeLimit);

    constexpr size_t kValuesPerStep = 5U; // Small steps, so that inputs fill many
    PulseMeterBuffer buffer(kValuesPerStep);
    float loudestIn = 0.0f;
    float loudestOut = 0.0f;
    const size_t steps = in.remaining();
    for (size_t i = 0; i < steps && !in.empty(); i++)
    {
        if (in.bit())
        {
            const float value = in.levelFloat();
            loudestIn = std::max(loudestIn, std::isfinite(value) ? std::fabs(value) : 0.0f);
            buffer.push(value);
        }
        else
        {
            const float level = buffer.take(std::chrono::milliseconds(in.u8()));
            FUZZ_CHECK(std::isfinite(level) && level >= 0.0f && level <= loudestIn);
            loudestOut = std::max(loudestOut, level);
        }
    }
    for (size_t i = 0; i < kValuesPerStep; i++) // Completes the last step
    {
        buffer.push(0.0f);
    }
    for (int i = 0; i < 120; i++)
    {
        loudestOut = std::max(loudestOut, buffer.take(std::chrono::milliseconds(25)));
    }
    FUZZ_CHECK(loudestOut == loudestIn);                             // The loudest moment always shows
    FUZZ_CHECK(buffer.take(std::chrono::milliseconds(25)) == 0.0f); // And silence always returns
    return 0;
}
