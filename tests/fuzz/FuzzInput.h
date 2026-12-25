#pragma once

/* ==== VMX Includes ======================================================= */
#include "NotificationDispatcher.h"

/* ==== Standard Library Includes ========================================== */
#include <algorithm>
#include <array>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <limits>
#include <memory>
#include <mutex>
#include <string>
#include <type_traits>
#include <vector>

#define FUZZ_CHECK(cond)                                                                      \
    do                                                                                        \
    {                                                                                         \
        if (!(cond))                                                                          \
        {                                                                                     \
            std::fprintf(stderr, "FUZZ_CHECK failed at %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            std::abort();                                                                     \
        }                                                                                     \
    } while (false)

namespace vmx::fuzz
{

class FuzzInput
{
public:
    FuzzInput(const uint8_t *data, size_t size) noexcept
      : m_data(data),
        m_size(size)
    {
    }

    size_t remaining() const noexcept { return m_size - m_pos; }
    bool empty() const noexcept { return m_pos >= m_size; }

    uint8_t u8() noexcept
    {
        if (m_pos >= m_size)
        {
            return 0u;
        }
        return m_data[m_pos++];
    }

    uint16_t u16() noexcept
    {
        uint16_t v = 0;
        readBytes(&v, sizeof(v));
        return v;
    }

    uint32_t u32() noexcept
    {
        uint32_t v = 0;
        readBytes(&v, sizeof(v));
        return v;
    }

    uint64_t u64() noexcept
    {
        uint64_t v = 0;
        readBytes(&v, sizeof(v));
        return v;
    }

    int64_t i64() noexcept
    {
        int64_t v = 0;
        readBytes(&v, sizeof(v));
        return v;
    }

    bool bit() noexcept { return (u8() & 1u) != 0u; }

    template <typename T>
    T range(T lo, T hi) noexcept
    {
        static_assert(std::is_integral_v<T>);
        if (lo >= hi)
        {
            return lo;
        }
        using U = std::make_unsigned_t<T>;
        const U span = static_cast<U>(hi) - static_cast<U>(lo);
        if (span == std::numeric_limits<U>::max())
        {
            return static_cast<T>(sizeof(T) <= 4 ? static_cast<U>(u32()) : static_cast<U>(u64()));
        }
        const U mod = span + static_cast<U>(1);
        const U raw = (sizeof(T) <= 4) ? static_cast<U>(u32()) : static_cast<U>(u64());
        return static_cast<T>(static_cast<U>(lo) + (raw % mod));
    }

    float floatBits() noexcept
    {
        const uint32_t bits = u32();
        float f = 0.0f;
        std::memcpy(&f, &bits, sizeof(f));
        return f;
    }

    float unitFloat() noexcept
    {
        return static_cast<float>(u32()) / static_cast<float>(std::numeric_limits<uint32_t>::max());
    }

    float levelFloat() noexcept
    {
        const uint8_t kind = u8() % 10u;
        switch (kind)
        {
            case 0: return 0.0f;
            case 1: return 1.0f;
            case 2: return std::numeric_limits<float>::quiet_NaN();
            case 3: return std::numeric_limits<float>::infinity();
            case 4: return -std::numeric_limits<float>::infinity();
            case 5: return -unitFloat() * 2.0f;
            case 6: return 1.0f + unitFloat() * 4.0f;
            case 7: return 0.5f + static_cast<float>(range<int32_t>(-200, 200)) * 1e-6f;
            case 8: return floatBits();
            default: return unitFloat();
        }
    }

    std::string bytes(size_t maxLen)
    {
        const size_t wanted = std::min<size_t>(maxLen, remaining());
        const size_t len = (wanted == 0) ? 0 : (static_cast<size_t>(u8()) % (wanted + 1));
        std::string out(len, '\0');
        for (size_t i = 0; i < len; ++i)
        {
            out[i] = static_cast<char>(u8());
        }
        return out;
    }

    std::vector<uint8_t> remainingBytes()
    {
        std::vector<uint8_t> out(m_data + m_pos, m_data + m_size);
        m_pos = m_size;
        return out;
    }

private:
    void readBytes(void *dst, size_t count) noexcept
    {
        uint8_t out[8] = {};
        const size_t avail = std::min(count, m_size - m_pos);
        if (avail > 0)
        {
            std::memcpy(out, m_data + m_pos, avail);
            m_pos += avail;
        }
        std::memcpy(dst, out, count);
    }

    const uint8_t *m_data = nullptr;
    size_t m_size = 0;
    size_t m_pos = 0;
};

inline void flushDispatcher()
{
    struct FlushState
    {
        std::mutex mutex;
        std::condition_variable cv;
        bool done = false;
    };

    auto dispatcher = NotificationDispatcher::acquire();
    auto state = std::make_shared<FlushState>();

    dispatcher->enqueue([state]()
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        state->done = true;
        state->cv.notify_one();
    });

    std::unique_lock<std::mutex> lock(state->mutex);
    const bool ok = state->cv.wait_for(lock, std::chrono::seconds(5), [&]() { return state->done; });
    FUZZ_CHECK(ok);
}

inline std::filesystem::path processTempDir(const char *tag)
{
    static std::mutex mutex;
    static uint64_t counter = 0;
    std::lock_guard<std::mutex> lock(mutex);
    ++counter;
    const auto base = std::filesystem::temp_directory_path() /
        (std::string("vmx-fuzz-") + tag + "-" + std::to_string(counter) + "-" +
         std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(base);
    return base;
}

} // namespace vmx::fuzz
