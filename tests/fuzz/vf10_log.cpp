#include "FuzzInput.h"

#include <vmx/Log.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace
{

constexpr std::array<vmx::LogLevel, 4> kLevels = {
    vmx::LogLevel::Debug,
    vmx::LogLevel::Info,
    vmx::LogLevel::Warning,
    vmx::LogLevel::Error,
};

struct HandlerState
{
    std::atomic<bool> retired{false};
    std::atomic<int> inFlight{0};
    std::atomic<int> calls{0};
    std::atomic<int> callsAfterRetired{0};
    bool shouldThrow = false;
};

struct ScopedLogReset
{
    ~ScopedLogReset() { vmx::setLogHandler(nullptr); }
};

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    ScopedLogReset reset;
    vmx::fuzz::FuzzInput input(data, size);

    const size_t threadCount = input.range<size_t>(1, 3);
    const size_t opCount = input.range<size_t>(1, 48);

    struct Op
    {
        uint8_t threadIdx = 0;
        uint8_t code = 0;
        uint8_t levelIdx = 0;
        bool shouldThrow = false;
    };

    std::vector<Op> ops(opCount);
    for (size_t i = 0; i < opCount; ++i)
    {
        ops[i].threadIdx = static_cast<uint8_t>(input.u8() % threadCount);
        ops[i].code = input.u8() % 4u;
        ops[i].levelIdx = input.u8() % 4u;
        ops[i].shouldThrow = input.bit();
    }

    std::vector<std::shared_ptr<HandlerState>> allHandlers;

    auto makeHandler = [&](bool shouldThrow) -> vmx::LogHandler
    {
        auto state = std::make_shared<HandlerState>();
        state->shouldThrow = shouldThrow;
        allHandlers.push_back(state);
        return [state](vmx::LogLevel, const std::string &, const std::string &)
        {
            state->inFlight.fetch_add(1, std::memory_order_acq_rel);
            if (state->retired.load(std::memory_order_acquire))
            {
                state->callsAfterRetired.fetch_add(1, std::memory_order_relaxed);
            }
            state->calls.fetch_add(1, std::memory_order_relaxed);
            state->inFlight.fetch_sub(1, std::memory_order_acq_rel);
            if (state->shouldThrow)
            {
                throw std::runtime_error("fuzz-log-throw");
            }
        };
    };

    if (threadCount == 1)
    {
        std::shared_ptr<HandlerState> activeState;
        for (const Op &op : ops)
        {
            if (op.code == 0u)
            {
                auto next = makeHandler(op.shouldThrow);
                vmx::setLogHandler(std::move(next));
                if (activeState)
                {
                    activeState->retired.store(true, std::memory_order_release);
                }
                activeState = allHandlers.back();
            }
            else if (op.code == 1u)
            {
                vmx::setLogHandler(nullptr);
                if (activeState)
                {
                    activeState->retired.store(true, std::memory_order_release);
                    activeState.reset();
                }
            }
            else
            {
                const int before = activeState ? activeState->calls.load(std::memory_order_relaxed) : 0;
                vmx::logMessage(kLevels[op.levelIdx], "vf10", "msg");
                if (activeState)
                {
                    FUZZ_CHECK(activeState->calls.load(std::memory_order_relaxed) == before + 1);
                }
            }
        }

        vmx::setLogHandler(nullptr);
        if (activeState)
        {
            activeState->retired.store(true, std::memory_order_release);
        }
        vmx::logMessage(vmx::LogLevel::Error, "vf10", "after-clear");
    }
    else
    {
        // Pre-create handlers per thread to avoid locking a shared vector in threads.
        std::vector<std::vector<vmx::LogHandler>> threadHandlers(threadCount);
        for (size_t i = 0; i < opCount; ++i)
        {
            if (ops[i].code == 0u)
            {
                threadHandlers[ops[i].threadIdx].push_back(makeHandler(ops[i].shouldThrow));
            }
        }

        std::vector<std::thread> threads;
        for (size_t t = 0; t < threadCount; ++t)
        {
            threads.emplace_back([&, t]()
            {
                size_t hIdx = 0;
                for (const Op &op : ops)
                {
                    if ((op.threadIdx % threadCount) != t)
                    {
                        continue;
                    }
                    if (op.code == 0u)
                    {
                        vmx::setLogHandler(threadHandlers[t][hIdx++]);
                    }
                    else if (op.code == 1u)
                    {
                        vmx::setLogHandler(nullptr);
                    }
                    else
                    {
                        vmx::logMessage(kLevels[op.levelIdx], "vf10", "mt-msg");
                    }
                }
            });
        }

        for (auto &th : threads)
        {
            th.join();
        }

        vmx::setLogHandler(nullptr);
        for (const auto &h : allHandlers)
        {
            FUZZ_CHECK(h->inFlight.load(std::memory_order_acquire) == 0);
            h->retired.store(true, std::memory_order_release);
        }

        std::vector<std::thread> postThreads;
        for (size_t t = 0; t < threadCount; ++t)
        {
            postThreads.emplace_back([]()
            {
                for (int k = 0; k < 8; ++k)
                {
                    vmx::logMessage(vmx::LogLevel::Info, "vf10", "post-retired");
                }
            });
        }
        for (auto &th : postThreads)
        {
            th.join();
        }
    }

    for (const auto &h : allHandlers)
    {
        FUZZ_CHECK(h->inFlight.load(std::memory_order_acquire) == 0);
        FUZZ_CHECK(h->callsAfterRetired.load(std::memory_order_acquire) == 0);
    }

    return 0;
}
