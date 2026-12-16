/**
 * @file SessionStateCache.h
 * @brief Thread-safe cache retaining per-session volume and mute settings across recreations.
 * @ingroup internal_core
 */

#pragma once

/* ==== Standard Library Includes ========================================== */
#include <cstdint>
#include <map>
#include <mutex>
#include <optional>
#include <string>

namespace vmx
{

/**
 * @brief Persisted user-configured volume and mute state for an audio session.
 * @ingroup internal_core
 */
struct SessionSettings
{
    float volume = 1.0f; ///< Last requested normalized volume in [0.0, 1.0].
    bool bMuted = false; ///< Last requested mute flag.
};

/**
 * @brief Thread-safe cache preserving session volume/mute across device switches and restarts.
 * @ingroup internal_core
 *
 * Lookups prefer an exact PID match and fall back to an application key (such as a macOS
 * bundle identifier or resolved application name) when a new process instance appears.
 * Factored out of the macOS backend so lookup precedence and multi-threaded contention
 * are verified in `tests/SessionStateCacheTest.cpp` across all platforms.
 *
 * @see @ref macos_architecture
 * @see @ref testing_and_ci
 */
class SessionStateCache
{
public:
    /**
     * @brief Retrieves cached settings for @p pid, falling back to @p appKey, or defaults if absent.
     *
     * @param pid    Process identifier (ignored when 0).
     * @param appKey Stable application identifier used as a fallback key.
     * @return Cached `SessionSettings`, or `{1.0f, false}` if neither key is present.
     */
    SessionSettings lookup(uint32_t pid, const std::string &appKey) const
    {
        return find(pid, appKey).value_or(SessionSettings{});
    }

    /**
     * @brief Like lookup(), but empty when neither key is present.
     *
     * @param pid    Process identifier (ignored when 0).
     * @param appKey Stable application identifier used as a fallback key.
     */
    std::optional<SessionSettings> find(uint32_t pid, const std::string &appKey) const
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (pid > 0)
        {
            auto it = m_byPid.find(pid);
            if (it != m_byPid.end())
            {
                return it->second;
            }
        }
        if (!appKey.empty())
        {
            auto it = m_byAppKey.find(appKey);
            if (it != m_byAppKey.end())
            {
                return it->second;
            }
        }
        return std::nullopt;
    }

    /**
     * @brief Records a volume update for @p pid and/or @p appKey without modifying mute state.
     */
    void updateVolume(uint32_t pid, const std::string &appKey, float volume)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (pid > 0)
        {
            m_byPid[pid].volume = volume;
        }
        if (!appKey.empty())
        {
            m_byAppKey[appKey].volume = volume;
        }
    }

    /**
     * @brief Records a mute update for @p pid and/or @p appKey without modifying volume.
     */
    void updateMute(uint32_t pid, const std::string &appKey, bool bMuted)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (pid > 0)
        {
            m_byPid[pid].bMuted = bMuted;
        }
        if (!appKey.empty())
        {
            m_byAppKey[appKey].bMuted = bMuted;
        }
    }

private:
    mutable std::mutex m_mutex;
    std::map<uint32_t, SessionSettings> m_byPid;
    std::map<std::string, SessionSettings> m_byAppKey;
};

} // namespace vmx
