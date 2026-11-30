#pragma once

/* ==== Standard Library Includes ========================================== */
#include <cstring>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

/* ==== Operating System Includes ========================================== */
#include <CoreAudio/CoreAudio.h>
#include <CoreFoundation/CoreFoundation.h>
#include <unistd.h>

namespace vmx
{

struct MacOSSessionSettings
{
    float volume = 1.0f;
    bool bMuted = false;
};

class MacOSSessionStateCache
{
public:
    MacOSSessionSettings lookup(pid_t pid, const std::string &bundleId) const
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
        if (!bundleId.empty())
        {
            auto it = m_byBundleId.find(bundleId);
            if (it != m_byBundleId.end())
            {
                return it->second;
            }
        }
        return {};
    }

    void updateVolume(pid_t pid, const std::string &bundleId, float volume)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (pid > 0)
        {
            m_byPid[pid].volume = volume;
        }
        if (!bundleId.empty())
        {
            m_byBundleId[bundleId].volume = volume;
        }
    }

    void updateMute(pid_t pid, const std::string &bundleId, bool bMuted)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (pid > 0)
        {
            m_byPid[pid].bMuted = bMuted;
        }
        if (!bundleId.empty())
        {
            m_byBundleId[bundleId].bMuted = bMuted;
        }
    }

private:
    mutable std::mutex m_mutex;
    std::map<pid_t, MacOSSessionSettings> m_byPid;
    std::map<std::string, MacOSSessionSettings> m_byBundleId;
};

namespace macos
{

template <typename CFType>
class ScopedCFRef
{
public:
    explicit ScopedCFRef(CFType ref = nullptr)
      : m_ref(ref)
    {
    }

    ~ScopedCFRef()
    {
        if (m_ref != nullptr)
        {
            CFRelease(m_ref);
        }
    }

    ScopedCFRef(const ScopedCFRef&) = delete;
    ScopedCFRef& operator=(const ScopedCFRef&) = delete;

    CFType get() const { return m_ref; }
    CFType* outPtr() { return &m_ref; }
    explicit operator bool() const { return m_ref != nullptr; }

private:
    CFType m_ref = nullptr;
};

inline std::string cfStringToUtf8(CFStringRef cfStr)
{
    if (cfStr == nullptr)
    {
        return "";
    }

    if (const char *direct = CFStringGetCStringPtr(cfStr, kCFStringEncodingUTF8))
    {
        return std::string(direct);
    }

    const CFIndex length = CFStringGetLength(cfStr);
    const CFIndex maxSize = CFStringGetMaximumSizeForEncoding(length, kCFStringEncodingUTF8) + 1;
    std::string result(static_cast<size_t>(maxSize), '\0');
    if (CFStringGetCString(cfStr, result.data(), maxSize, kCFStringEncodingUTF8))
    {
        result.resize(std::strlen(result.c_str()));
        return result;
    }

    return "";
}

inline bool hasProperty(
    AudioObjectID objectId,
    AudioObjectPropertySelector selector,
    AudioObjectPropertyScope scope,
    AudioObjectPropertyElement element = kAudioObjectPropertyElementMain
)
{
    const AudioObjectPropertyAddress address = { selector, scope, element };
    return AudioObjectHasProperty(objectId, &address) != 0;
}

inline bool isPropertySettable(
    AudioObjectID objectId,
    AudioObjectPropertySelector selector,
    AudioObjectPropertyScope scope,
    AudioObjectPropertyElement element = kAudioObjectPropertyElementMain
)
{
    const AudioObjectPropertyAddress address = { selector, scope, element };
    if (!AudioObjectHasProperty(objectId, &address))
    {
        return false;
    }

    Boolean settable = false;
    if (AudioObjectIsPropertySettable(objectId, &address, &settable) != noErr)
    {
        return false;
    }
    return settable != 0;
}

template <typename T>
std::optional<T> getPropertyData(
    AudioObjectID objectId,
    AudioObjectPropertySelector selector,
    AudioObjectPropertyScope scope,
    AudioObjectPropertyElement element = kAudioObjectPropertyElementMain
)
{
    const AudioObjectPropertyAddress address = { selector, scope, element };
    if (!AudioObjectHasProperty(objectId, &address))
    {
        return std::nullopt;
    }

    T value{};
    UInt32 dataSize = sizeof(T);
    if (AudioObjectGetPropertyData(objectId, &address, 0, nullptr, &dataSize, &value) != noErr)
    {
        return std::nullopt;
    }
    return value;
}

template <typename T>
OSStatus setPropertyData(
    AudioObjectID objectId,
    AudioObjectPropertySelector selector,
    AudioObjectPropertyScope scope,
    const T &value,
    AudioObjectPropertyElement element = kAudioObjectPropertyElementMain
)
{
    const AudioObjectPropertyAddress address = { selector, scope, element };
    return AudioObjectSetPropertyData(objectId, &address, 0, nullptr, sizeof(T), &value);
}

template <typename T>
std::vector<T> getPropertyArray(
    AudioObjectID objectId,
    AudioObjectPropertySelector selector,
    AudioObjectPropertyScope scope,
    AudioObjectPropertyElement element = kAudioObjectPropertyElementMain
)
{
    const AudioObjectPropertyAddress address = { selector, scope, element };
    if (!AudioObjectHasProperty(objectId, &address))
    {
        return {};
    }

    UInt32 dataSize = 0;
    if (AudioObjectGetPropertyDataSize(objectId, &address, 0, nullptr, &dataSize) != noErr || dataSize == 0)
    {
        return {};
    }

    std::vector<T> items(dataSize / sizeof(T));
    if (AudioObjectGetPropertyData(objectId, &address, 0, nullptr, &dataSize, items.data()) != noErr)
    {
        return {};
    }
    items.resize(dataSize / sizeof(T));
    return items;
}

inline std::optional<std::string> getStringProperty(
    AudioObjectID objectId,
    AudioObjectPropertySelector selector,
    AudioObjectPropertyScope scope,
    AudioObjectPropertyElement element = kAudioObjectPropertyElementMain
)
{
    const AudioObjectPropertyAddress address = { selector, scope, element };
    if (!AudioObjectHasProperty(objectId, &address))
    {
        return std::nullopt;
    }

    ScopedCFRef<CFStringRef> cfStr;
    UInt32 dataSize = sizeof(CFStringRef);
    if (AudioObjectGetPropertyData(objectId, &address, 0, nullptr, &dataSize, cfStr.outPtr()) != noErr)
    {
        return std::nullopt;
    }
    if (!cfStr)
    {
        return std::nullopt;
    }
    return cfStringToUtf8(cfStr.get());
}

inline std::optional<std::string> getUrlPathProperty(
    AudioObjectID objectId,
    AudioObjectPropertySelector selector,
    AudioObjectPropertyScope scope,
    AudioObjectPropertyElement element = kAudioObjectPropertyElementMain
)
{
    const AudioObjectPropertyAddress address = { selector, scope, element };
    if (!AudioObjectHasProperty(objectId, &address))
    {
        return std::nullopt;
    }

    ScopedCFRef<CFURLRef> cfUrl;
    UInt32 dataSize = sizeof(CFURLRef);
    if (AudioObjectGetPropertyData(objectId, &address, 0, nullptr, &dataSize, cfUrl.outPtr()) != noErr)
    {
        return std::nullopt;
    }
    if (!cfUrl)
    {
        return std::nullopt;
    }

    ScopedCFRef<CFStringRef> pathStr(CFURLCopyFileSystemPath(cfUrl.get(), kCFURLPOSIXPathStyle));
    if (!pathStr)
    {
        return std::nullopt;
    }
    return cfStringToUtf8(pathStr.get());
}

inline UInt32 getOutputChannelCount(AudioDeviceID deviceId)
{
    const AudioObjectPropertyAddress address = {
        kAudioDevicePropertyStreamConfiguration,
        kAudioObjectPropertyScopeOutput,
        kAudioObjectPropertyElementMain
    };
    if (!AudioObjectHasProperty(deviceId, &address))
    {
        return 0;
    }

    UInt32 dataSize = 0;
    if (AudioObjectGetPropertyDataSize(deviceId, &address, 0, nullptr, &dataSize) != noErr || dataSize == 0)
    {
        return 0;
    }

    std::vector<UInt8> buffer(dataSize);
    auto *bufferList = reinterpret_cast<AudioBufferList*>(buffer.data());
    if (AudioObjectGetPropertyData(deviceId, &address, 0, nullptr, &dataSize, bufferList) != noErr)
    {
        return 0;
    }

    UInt32 totalChannels = 0;
    for (UInt32 i = 0; i < bufferList->mNumberBuffers; ++i)
    {
        totalChannels += bufferList->mBuffers[i].mNumberChannels;
    }
    return totalChannels;
}

} // namespace macos
} // namespace vmx
