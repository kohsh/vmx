/**
 * @file PeakRate.h
 * @brief The peak-meter rates an observer can ask a VolumeMixer for.
 * @ingroup public_api
 */

#pragma once

/* ==== Standard Library Includes ========================================== */
#include <chrono>
#include <cstdint>

namespace vmx
{

/**
 * @brief How often a VolumeMixer::Observer wants peak samples.
 * @ingroup public_api
 *
 * Each rate is twice the next slower one (periods of 25 ms x 2^n), so every
 * slower observer's period is a whole number of samples at any faster rate.
 * The mixer samples at the fastest rate any live observer asks for, and each
 * observer receives the loudest sample of every one of its own periods.
 */
enum class PeakRate : std::uint8_t
{
    Off,   /**< No peaks (the default). */
    Hz2_5, /**< Every 400 ms. */
    Hz5,   /**< Every 200 ms. */
    Hz10,  /**< Every 100 ms. */
    Hz20,  /**< Every 50 ms. */
    Hz40,  /**< Every 25 ms. */
};

/**
 * @brief The sampling period of @p rate; 0 ms for PeakRate::Off.
 * @ingroup public_api
 */
constexpr std::chrono::milliseconds
peakPeriod(PeakRate rate)
{
    switch (rate)
    {
        case PeakRate::Hz40:  return std::chrono::milliseconds(25);
        case PeakRate::Hz20:  return std::chrono::milliseconds(50);
        case PeakRate::Hz10:  return std::chrono::milliseconds(100);
        case PeakRate::Hz5:   return std::chrono::milliseconds(200);
        case PeakRate::Hz2_5: return std::chrono::milliseconds(400);
        case PeakRate::Off:   break;
    }
    return std::chrono::milliseconds(0);
}

/**
 * @brief The rate whose period is nearest @p period; PeakRate::Off for 0 ms or less.
 * @ingroup public_api
 *
 * For callers that speak milliseconds (a wire protocol, a setting). Periods
 * beyond the ladder clamp to its ends: 10 ms gives PeakRate::Hz40, 1 s gives
 * PeakRate::Hz2_5. Halfway between two rates picks the faster one.
 */
constexpr PeakRate
nearestPeakRate(std::chrono::milliseconds period)
{
    if (period.count() <= 0)
    {
        return PeakRate::Off;
    }
    constexpr PeakRate kRates[] = {PeakRate::Hz40, PeakRate::Hz20, PeakRate::Hz10, PeakRate::Hz5, PeakRate::Hz2_5};
    PeakRate best = kRates[0];
    long long bestDistance = -1;
    for (const PeakRate rate : kRates)
    {
        const long long diff = static_cast<long long>(peakPeriod(rate).count()) - static_cast<long long>(period.count());
        const long long distance = diff < 0 ? -diff : diff;
        if (bestDistance < 0 || distance < bestDistance)
        {
            best = rate;
            bestDistance = distance;
        }
    }
    return best;
}

} // namespace vmx
