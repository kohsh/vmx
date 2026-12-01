#pragma once

/* ==== Standard Library Includes ========================================== */
#include <cstdint>
#include <map>
#include <mutex>
#include <string>

namespace vmx
{

struct SessionSettings
{
    float volume = 1.0f;
    bool bMuted = false;
};

class SessionStateCache
{
public:
    SessionSettings lookup(uint32_t pid, const std::string &appKey) const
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
        return {};
    }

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
