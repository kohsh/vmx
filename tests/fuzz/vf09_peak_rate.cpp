#include "FuzzInput.h"

#include <vmx/PeakRate.h>

#include <array>
#include <chrono>
#include <cstdint>

namespace
{

constexpr std::array<vmx::PeakRate, 6> kAllRates = {
    vmx::PeakRate::Off,
    vmx::PeakRate::Hz2_5,
    vmx::PeakRate::Hz5,
    vmx::PeakRate::Hz10,
    vmx::PeakRate::Hz20,
    vmx::PeakRate::Hz40,
};

constexpr std::array<vmx::PeakRate, 5> kActiveRates = {
    vmx::PeakRate::Hz40,
    vmx::PeakRate::Hz20,
    vmx::PeakRate::Hz10,
    vmx::PeakRate::Hz5,
    vmx::PeakRate::Hz2_5,
};

uint64_t absDiffU64(int64_t a, int64_t b) noexcept
{
    return (a >= b)
        ? (static_cast<uint64_t>(a) - static_cast<uint64_t>(b))
        : (static_cast<uint64_t>(b) - static_cast<uint64_t>(a));
}

void verifyPeriod(int64_t ms) noexcept
{
    const std::chrono::milliseconds period(ms);
    const vmx::PeakRate got = vmx::nearestPeakRate(period);

    if (ms <= 0)
    {
        FUZZ_CHECK(got == vmx::PeakRate::Off);
        return;
    }

    FUZZ_CHECK(got != vmx::PeakRate::Off);
    const int64_t gotMs = vmx::peakPeriod(got).count();
    FUZZ_CHECK(gotMs > 0);
    const uint64_t gotDist = absDiffU64(ms, gotMs);

    for (const vmx::PeakRate candidate : kActiveRates)
    {
        const int64_t candMs = vmx::peakPeriod(candidate).count();
        const uint64_t candDist = absDiffU64(ms, candMs);
        FUZZ_CHECK(gotDist <= candDist);
        if (candDist == gotDist)
        {
            FUZZ_CHECK(gotMs <= candMs);
        }
    }
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    for (const vmx::PeakRate rate : kAllRates)
    {
        const auto p = vmx::peakPeriod(rate);
        FUZZ_CHECK(vmx::nearestPeakRate(p) == rate);
    }

    vmx::fuzz::FuzzInput input(data, size);
    const int64_t ms = input.i64();
    verifyPeriod(ms);

    while (input.remaining() >= sizeof(int64_t))
    {
        verifyPeriod(input.i64());
    }

    return 0;
}
