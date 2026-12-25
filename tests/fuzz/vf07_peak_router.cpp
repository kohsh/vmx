#include "FuzzInput.h"
#include "NotificationDispatcher.h"
#include "ObserverUtils.h"
#include "PeakRouter.h"

#include <vmx/PeakRate.h>
#include <vmx/VolumeMixer.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace
{

using vmx::PeakRate;
using vmx::VolumeMixer;

constexpr std::array<PeakRate, 6> kRates = {
    PeakRate::Off, PeakRate::Hz2_5, PeakRate::Hz5, PeakRate::Hz10, PeakRate::Hz20, PeakRate::Hz40
};
constexpr std::array<const char *, 3> kDevices = { "dev0", "dev1", "dev2" };
constexpr std::array<const char *, 3> kSessions = { "", "s0", "s1" };

struct PeakEvent
{
    std::string dev;
    std::string sess;
    float peak;
};

struct PeakObserver final : public VolumeMixer::Observer
{
    void onAudioDeviceAdded(const std::string &, std::weak_ptr<vmx::AudioDevice>) override {}
    void onAudioDeviceRemoved(const std::string &) override {}

    void onPeakSample(const std::string &devId, const std::string &sessId, float peak) override
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        FUZZ_CHECK(!m_removedAfterFlush);
        FUZZ_CHECK(std::isfinite(peak) && peak >= 0.0f);
        m_events.push_back({ devId, sessId, peak });
    }

    void markRemoved()
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_removedAfterFlush = true;
    }

    std::vector<PeakEvent> takeEvents()
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        std::vector<PeakEvent> copy = std::move(m_events);
        m_events.clear();
        return copy;
    }

private:
    std::mutex m_mutex;
    bool m_removedAfterFlush = false;
    std::vector<PeakEvent> m_events;
};

struct Op
{
    uint8_t threadIdx = 0;
    uint8_t code = 0;
    uint8_t obsIdx = 0;
    uint8_t devIdx = 0;
    uint8_t sessIdx = 0;
    uint8_t rateIdx = 0;
    float peak = 0.0f;
};

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    vmx::fuzz::FuzzInput input(data, size);

    const size_t threadCount = input.range<size_t>(1, 3);
    const size_t opCount = input.range<size_t>(1, 64);

    std::vector<Op> ops(opCount);
    for (size_t i = 0; i < opCount; ++i)
    {
        ops[i].threadIdx = static_cast<uint8_t>(input.u8() % threadCount);
        ops[i].code = input.u8() % 7u;
        ops[i].obsIdx = input.u8() % 4u;
        ops[i].devIdx = input.u8() % 3u;
        ops[i].sessIdx = input.u8() % 3u;
        ops[i].rateIdx = input.u8() % 6u;
        ops[i].peak = input.levelFloat();
    }

    auto dispatcher = vmx::NotificationDispatcher::acquire();
    vmx::detail::PeakRouter router(dispatcher);

    std::mutex periodMutex;
    std::chrono::milliseconds appliedPeriod{0};
    router.attach([&](std::chrono::milliseconds period)
    {
        std::lock_guard<std::mutex> lock(periodMutex);
        appliedPeriod = period;
    });

    std::array<std::shared_ptr<PeakObserver>, 4> obs;
    for (size_t i = 0; i < 4; ++i)
    {
        obs[i] = std::make_shared<PeakObserver>();
    }

    if (threadCount == 1)
    {
        struct ModelSub
        {
            PeakRate rate = PeakRate::Off;
            struct Held
            {
                float max = 0.0f;
                unsigned count = 0;
                std::optional<float> delivered;
            };
            std::map<std::pair<std::string, std::string>, Held> held;
        };

        std::array<ModelSub, 4> modelSubs;
        std::array<bool, 4> obsAlive{ true, true, true, true };
        std::map<std::pair<std::string, std::string>, float> maxValidSent;
        std::map<std::pair<std::string, std::string>, bool> blockedAfterRemove;
        PeakRate modelActiveRate = PeakRate::Off;

        auto recomputeRate = [&]()
        {
            PeakRate fastest = PeakRate::Off;
            for (size_t i = 0; i < 4; ++i)
            {
                if (obsAlive[i] && static_cast<int>(modelSubs[i].rate) > static_cast<int>(fastest))
                {
                    fastest = modelSubs[i].rate;
                }
            }
            if (fastest != modelActiveRate)
            {
                modelActiveRate = fastest;
                for (auto &sub : modelSubs)
                {
                    for (auto &kv : sub.held)
                    {
                        kv.second.count = 0;
                    }
                }
            }
            FUZZ_CHECK(router.activeRate() == modelActiveRate);
            FUZZ_CHECK(appliedPeriod == vmx::peakPeriod(modelActiveRate));
        };

        for (const Op &op : ops)
        {
            const std::string dev = kDevices[op.devIdx];
            const std::string sess = kSessions[op.sessIdx];
            const std::pair<std::string, std::string> key{ dev, sess };

            switch (op.code)
            {
                case 0: // setRate
                {
                    const PeakRate r = kRates[op.rateIdx];
                    if (!obs[op.obsIdx])
                    {
                        obs[op.obsIdx] = std::make_shared<PeakObserver>();
                        obsAlive[op.obsIdx] = true;
                        modelSubs[op.obsIdx] = ModelSub{};
                    }
                    router.setRate(obs[op.obsIdx], r);
                    for (size_t i = 0; i < 4; ++i)
                    {
                        if (!obsAlive[i])
                        {
                            modelSubs[i] = ModelSub{};
                        }
                    }
                    if (modelSubs[op.obsIdx].rate != r)
                    {
                        modelSubs[op.obsIdx].rate = r;
                        modelSubs[op.obsIdx].held.clear();
                    }
                    recomputeRate();
                    break;
                }
                case 1: // remove
                {
                    if (obs[op.obsIdx])
                    {
                        vmx::fuzz::flushDispatcher();
                        for (size_t i = 0; i < 4; ++i)
                        {
                            if (obs[i]) { (void)obs[i]->takeEvents(); }
                        }
                        router.remove(obs[op.obsIdx]);
                        obs[op.obsIdx]->markRemoved();
                        modelSubs[op.obsIdx] = ModelSub{};
                        for (size_t i = 0; i < 4; ++i)
                        {
                            if (!obsAlive[i]) { modelSubs[i] = ModelSub{}; }
                        }
                        recomputeRate();
                        router.onPeak(dev, sess, 0.5f);
                        maxValidSent[key] = std::max(maxValidSent[key], 0.5f);
                        blockedAfterRemove[key] = false;
                        // Advance model for the 0.5f peak on live observers.
                        if (modelActiveRate != PeakRate::Off)
                        {
                            const auto activeMs = vmx::peakPeriod(modelActiveRate).count();
                            for (size_t i = 0; i < 4; ++i)
                            {
                                if (!obsAlive[i] || modelSubs[i].rate == PeakRate::Off) { continue; }
                                const auto wanted = static_cast<unsigned>(
                                    std::max<long long>(1, vmx::peakPeriod(modelSubs[i].rate).count() / activeMs));
                                auto &h = modelSubs[i].held[key];
                                h.max = (h.count == 0) ? 0.5f : std::max(h.max, 0.5f);
                                if (++h.count >= wanted)
                                {
                                    const float lvl = h.max;
                                    h.count = 0;
                                    if (!h.delivered || !vmx::detail::floatNearlyEqual(*h.delivered, lvl))
                                    {
                                        h.delivered = lvl;
                                    }
                                }
                            }
                        }
                        vmx::fuzz::flushDispatcher();
                        for (size_t i = 0; i < 4; ++i)
                        {
                            if (obs[i]) { (void)obs[i]->takeEvents(); }
                        }
                        obs[op.obsIdx] = std::make_shared<PeakObserver>();
                        obsAlive[op.obsIdx] = true;
                    }
                    break;
                }
                case 2: // expire observer without unregistering
                {
                    if (obs[op.obsIdx])
                    {
                        vmx::fuzz::flushDispatcher();
                        obs[op.obsIdx].reset();
                        obsAlive[op.obsIdx] = false;
                    }
                    break;
                }
                case 3:
                case 4: // onPeak
                {
                    router.onPeak(dev, sess, op.peak);
                    if (std::isfinite(op.peak))
                    {
                        for (size_t i = 0; i < 4; ++i)
                        {
                            if (!obsAlive[i]) { modelSubs[i] = ModelSub{}; }
                        }
                        recomputeRate();
                    }
                    if (std::isfinite(op.peak) && modelActiveRate != PeakRate::Off)
                    {
                        const float p = std::max(0.0f, op.peak);
                        maxValidSent[key] = std::max(maxValidSent[key], p);
                        blockedAfterRemove[key] = false;
                        const auto activeMs = vmx::peakPeriod(modelActiveRate).count();
                        for (size_t i = 0; i < 4; ++i)
                        {
                            if (!obsAlive[i] || modelSubs[i].rate == PeakRate::Off)
                            {
                                continue;
                            }
                            const auto wanted = static_cast<unsigned>(
                                std::max<long long>(1, vmx::peakPeriod(modelSubs[i].rate).count() / activeMs));
                            auto &h = modelSubs[i].held[key];
                            h.max = (h.count == 0) ? p : std::max(h.max, p);
                            if (++h.count >= wanted)
                            {
                                const float lvl = h.max;
                                h.count = 0;
                                if (!h.delivered || !vmx::detail::floatNearlyEqual(*h.delivered, lvl))
                                {
                                    h.delivered = lvl;
                                    // Expected delivery
                                }
                            }
                        }
                    }
                    break;
                }
                case 5: // onSessionRemoved
                {
                    if (!sess.empty())
                    {
                        vmx::fuzz::flushDispatcher();
                        for (size_t i = 0; i < 4; ++i)
                        {
                            if (obs[i]) { (void)obs[i]->takeEvents(); }
                        }
                        router.onSessionRemoved(dev, sess);
                        for (auto &sub : modelSubs)
                        {
                            sub.held.erase(key);
                        }
                        blockedAfterRemove[key] = true;
                        vmx::fuzz::flushDispatcher();
                        for (size_t i = 0; i < 4; ++i)
                        {
                            if (!obs[i]) { continue; }
                            for (const auto &ev : obs[i]->takeEvents())
                            {
                                FUZZ_CHECK(!(ev.dev == dev && ev.sess == sess));
                            }
                        }
                    }
                    break;
                }
                default: // onDeviceRemoved
                {
                    vmx::fuzz::flushDispatcher();
                    for (size_t i = 0; i < 4; ++i)
                    {
                        if (obs[i]) { (void)obs[i]->takeEvents(); }
                    }
                    router.onDeviceRemoved(dev);
                    for (auto &sub : modelSubs)
                    {
                        std::erase_if(sub.held, [&dev](const auto &e) { return e.first.first == dev; });
                    }
                    for (const auto &sName : kSessions)
                    {
                        blockedAfterRemove[{ dev, sName }] = true;
                    }
                    vmx::fuzz::flushDispatcher();
                    for (size_t i = 0; i < 4; ++i)
                    {
                        if (!obs[i]) { continue; }
                        for (const auto &ev : obs[i]->takeEvents())
                        {
                            FUZZ_CHECK(ev.dev != dev);
                        }
                    }
                    break;
                }
            }
        }

        vmx::fuzz::flushDispatcher();
        for (size_t i = 0; i < 4; ++i)
        {
            if (!obs[i])
            {
                continue;
            }
            for (const auto &ev : obs[i]->takeEvents())
            {
                const std::pair<std::string, std::string> k{ ev.dev, ev.sess };
                FUZZ_CHECK(!blockedAfterRemove[k]);
                auto it = maxValidSent.find(k);
                FUZZ_CHECK(it != maxValidSent.end());
                FUZZ_CHECK(ev.peak <= it->second + 1e-6f);
            }
        }
    }
    else
    {
        float globalMaxSent = 0.0f;
        for (const Op &op : ops)
        {
            if (std::isfinite(op.peak) && op.peak > globalMaxSent)
            {
                globalMaxSent = op.peak;
            }
        }

        std::vector<std::thread> threads;
        for (size_t t = 0; t < threadCount; ++t)
        {
            threads.emplace_back([&, t]()
            {
                for (const Op &op : ops)
                {
                    if ((op.threadIdx % threadCount) != t)
                    {
                        continue;
                    }
                    const std::string dev = kDevices[op.devIdx];
                    const std::string sess = kSessions[op.sessIdx];
                    switch (op.code % 5u)
                    {
                        case 0: router.setRate(obs[op.obsIdx], kRates[op.rateIdx]); break;
                        case 1: router.remove(obs[op.obsIdx]); break;
                        case 2:
                        case 3: router.onPeak(dev, sess, op.peak); break;
                        default:
                            if (!sess.empty())
                            {
                                router.onSessionRemoved(dev, sess);
                            }
                            else
                            {
                                router.onDeviceRemoved(dev);
                            }
                            break;
                    }
                    (void)router.activeRate();
                }
            });
        }
        for (auto &th : threads)
        {
            th.join();
        }
        vmx::fuzz::flushDispatcher();
        for (size_t i = 0; i < 4; ++i)
        {
            for (const auto &ev : obs[i]->takeEvents())
            {
                FUZZ_CHECK(ev.peak <= globalMaxSent + 1e-6f);
            }
        }
    }

    router.detach();
    return 0;
}
