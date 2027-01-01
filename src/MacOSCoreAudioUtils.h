/**
 * @file MacOSCoreAudioUtils.h
 * @brief RAII wrappers and typed property query helpers for macOS CoreAudio and CoreFoundation.
 * @ingroup internal_macos
 */

#pragma once

/* ==== Application Includes =============================================== */
#include "CoreAudioBufferList.h"
#include "MacOSCoreAudioApi.h"
#include "SessionStateCache.h"

/* ==== Standard Library Includes ========================================== */
#include <algorithm>
#include <cstddef>
#include <cstring>
#include <optional>
#include <string>
#include <utility>
#include <vector>

/* ==== Operating System Includes ========================================== */
#include <CoreAudio/CoreAudio.h>
#include <CoreFoundation/CoreFoundation.h>
#include <dlfcn.h>
#include <libproc.h>
#include <unistd.h>

namespace vmx
{

/** @brief Alias for per-session persisted settings in the macOS backend. @ingroup internal_macos */
using MacOSSessionSettings = SessionSettings;

/** @brief Alias for the shared session state cache in the macOS backend. @ingroup internal_macos */
using MacOSSessionStateCache = SessionStateCache;

/**
 * @brief Low-level CoreAudio and CoreFoundation utility helpers.
 * @ingroup internal_macos
 */
namespace macos
{

/**
 * @brief RAII handle for CoreFoundation reference-counted objects (`CFTypeRef` subtypes).
 * @ingroup internal_macos
 * @tparam CFType CoreFoundation pointer type (e.g. `CFStringRef`, `CFURLRef`).
 */
template <typename CFType>
class ScopedCFRef
{
public:
    /** @brief Takes ownership of an existing retained CoreFoundation reference. */
    explicit ScopedCFRef(CFType ref = nullptr)
      : m_ref(ref)
    {
    }

    /** @brief Releases the owned reference via `CFRelease()` if non-null. */
    ~ScopedCFRef()
    {
        if (m_ref != nullptr)
        {
            CFRelease(m_ref);
        }
    }

    ScopedCFRef(const ScopedCFRef&) = delete;
    ScopedCFRef& operator=(const ScopedCFRef&) = delete;

    /** @brief Returns the underlying CoreFoundation handle without transferring ownership. */
    CFType get() const { return m_ref; }

    /** @brief Returns the address of the internal handle for CoreAudio out-parameters. */
    CFType* outPtr() { return &m_ref; }

    /** @brief Returns true if a non-null reference is held. */
    explicit operator bool() const { return m_ref != nullptr; }

private:
    CFType m_ref = nullptr;
};

/**
 * @brief Converts a `CFStringRef` to a UTF-8 `std::string` (empty if null or conversion fails).
 */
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

/** @brief Returns true if CoreAudio object @p objectId exposes the specified property address. */
inline bool hasProperty(
    const MacOSCoreAudioApi &api,
    AudioObjectID objectId,
    AudioObjectPropertySelector selector,
    AudioObjectPropertyScope scope,
    AudioObjectPropertyElement element = kAudioObjectPropertyElementMain
)
{
    const AudioObjectPropertyAddress address = { selector, scope, element };
    return api.AudioObjectHasProperty(objectId, &address) != 0;
}

/** @brief Returns true if the specified CoreAudio property exists and is writable. */
inline bool isPropertySettable(
    const MacOSCoreAudioApi &api,
    AudioObjectID objectId,
    AudioObjectPropertySelector selector,
    AudioObjectPropertyScope scope,
    AudioObjectPropertyElement element = kAudioObjectPropertyElementMain
)
{
    const AudioObjectPropertyAddress address = { selector, scope, element };
    if (!api.AudioObjectHasProperty(objectId, &address))
    {
        return false;
    }

    Boolean settable = false;
    if (api.AudioObjectIsPropertySettable(objectId, &address, &settable) != noErr)
    {
        return false;
    }
    return settable != 0;
}

/** @brief Reads a fixed-size scalar or struct property from a CoreAudio object. */
template <typename T>
std::optional<T> getPropertyData(
    const MacOSCoreAudioApi &api,
    AudioObjectID objectId,
    AudioObjectPropertySelector selector,
    AudioObjectPropertyScope scope,
    AudioObjectPropertyElement element = kAudioObjectPropertyElementMain
)
{
    const AudioObjectPropertyAddress address = { selector, scope, element };
    if (!api.AudioObjectHasProperty(objectId, &address))
    {
        return std::nullopt;
    }

    T value{};
    UInt32 dataSize = sizeof(T);
    if (api.AudioObjectGetPropertyData(objectId, &address, 0, nullptr, &dataSize, &value) != noErr ||
        dataSize < sizeof(T))
    {
        return std::nullopt;
    }
    return value;
}

/** @brief Writes a fixed-size property value to a CoreAudio object, returning its `OSStatus`. */
template <typename T>
OSStatus setPropertyData(
    const MacOSCoreAudioApi &api,
    AudioObjectID objectId,
    AudioObjectPropertySelector selector,
    AudioObjectPropertyScope scope,
    const T &value,
    AudioObjectPropertyElement element = kAudioObjectPropertyElementMain
)
{
    const AudioObjectPropertyAddress address = { selector, scope, element };
    return api.AudioObjectSetPropertyData(objectId, &address, 0, nullptr, sizeof(T), &value);
}

/** @brief Reads a variable-length array property from a CoreAudio object (empty on failure). */
template <typename T>
std::vector<T> getPropertyArray(
    const MacOSCoreAudioApi &api,
    AudioObjectID objectId,
    AudioObjectPropertySelector selector,
    AudioObjectPropertyScope scope,
    AudioObjectPropertyElement element = kAudioObjectPropertyElementMain
)
{
    const AudioObjectPropertyAddress address = { selector, scope, element };
    if (!api.AudioObjectHasProperty(objectId, &address))
    {
        return {};
    }

    UInt32 dataSize = 0;
    if (api.AudioObjectGetPropertyDataSize(objectId, &address, 0, nullptr, &dataSize) != noErr || dataSize == 0)
    {
        return {};
    }

    std::vector<T> items(dataSize / sizeof(T));
    if (items.empty())
    {
        return {};
    }
    UInt32 ioSize = static_cast<UInt32>(items.size() * sizeof(T));
    const UInt32 capacity = ioSize;
    if (api.AudioObjectGetPropertyData(objectId, &address, 0, nullptr, &ioSize, items.data()) != noErr)
    {
        return {};
    }
    items.resize(detail::checkedPropertyArrayCount(capacity, ioSize, sizeof(T)));
    return items;
}

/** @brief Reads a `CFStringRef` property from a CoreAudio object and converts it to UTF-8. */
inline std::optional<std::string> getStringProperty(
    const MacOSCoreAudioApi &api,
    AudioObjectID objectId,
    AudioObjectPropertySelector selector,
    AudioObjectPropertyScope scope,
    AudioObjectPropertyElement element = kAudioObjectPropertyElementMain
)
{
    const AudioObjectPropertyAddress address = { selector, scope, element };
    if (!api.AudioObjectHasProperty(objectId, &address))
    {
        return std::nullopt;
    }

    ScopedCFRef<CFStringRef> cfStr;
    UInt32 dataSize = sizeof(CFStringRef);
    if (api.AudioObjectGetPropertyData(objectId, &address, 0, nullptr, &dataSize, cfStr.outPtr()) != noErr ||
        dataSize < sizeof(CFStringRef))
    {
        return std::nullopt;
    }
    if (!cfStr)
    {
        return std::nullopt;
    }
    return cfStringToUtf8(cfStr.get());
}

/** @brief Reads a `CFURLRef` property from a CoreAudio object and returns its POSIX filesystem path. */
inline std::optional<std::string> getUrlPathProperty(
    const MacOSCoreAudioApi &api,
    AudioObjectID objectId,
    AudioObjectPropertySelector selector,
    AudioObjectPropertyScope scope,
    AudioObjectPropertyElement element = kAudioObjectPropertyElementMain
)
{
    const AudioObjectPropertyAddress address = { selector, scope, element };
    if (!api.AudioObjectHasProperty(objectId, &address))
    {
        return std::nullopt;
    }

    ScopedCFRef<CFURLRef> cfUrl;
    UInt32 dataSize = sizeof(CFURLRef);
    if (api.AudioObjectGetPropertyData(objectId, &address, 0, nullptr, &dataSize, cfUrl.outPtr()) != noErr ||
        dataSize < sizeof(CFURLRef))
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

/** @brief Reads and validates the `kAudioDevicePropertyStreamConfiguration` buffer list for @p scope. */
inline std::optional<detail::AudioBufferListSummary> getStreamConfiguration(
    const MacOSCoreAudioApi &api,
    AudioDeviceID deviceId,
    AudioObjectPropertyScope scope
)
{
    static_assert(sizeof(AudioBuffer) == sizeof(detail::PortableAudioBuffer));
    static_assert(offsetof(AudioBufferList, mBuffers) == offsetof(detail::PortableAudioBufferList, mBuffers));
    static_assert(offsetof(AudioBuffer, mNumberChannels) == offsetof(detail::PortableAudioBuffer, mNumberChannels));

    const AudioObjectPropertyAddress address = {
        kAudioDevicePropertyStreamConfiguration,
        scope,
        kAudioObjectPropertyElementMain
    };
    if (!api.AudioObjectHasProperty(deviceId, &address))
    {
        return std::nullopt;
    }

    UInt32 dataSize = 0;
    if (api.AudioObjectGetPropertyDataSize(deviceId, &address, 0, nullptr, &dataSize) != noErr || dataSize == 0)
    {
        return std::nullopt;
    }

    std::vector<UInt8> buffer(dataSize);
    UInt32 ioSize = dataSize;
    if (api.AudioObjectGetPropertyData(deviceId, &address, 0, nullptr, &ioSize, buffer.data()) != noErr)
    {
        return std::nullopt;
    }

    const size_t validSize = std::min<size_t>(ioSize, buffer.size());
    return detail::parseAudioBufferList(
        buffer.data(),
        validSize,
        offsetof(AudioBufferList, mBuffers),
        sizeof(AudioBuffer),
        offsetof(AudioBuffer, mNumberChannels)
    );
}

/** @brief Returns the total number of output channels reported by `kAudioDevicePropertyStreamConfiguration`. */
inline UInt32 getOutputChannelCount(const MacOSCoreAudioApi &api, AudioDeviceID deviceId)
{
    const auto summary = getStreamConfiguration(api, deviceId, kAudioObjectPropertyScopeOutput);
    return summary ? summary->totalChannels : 0;
}

/** @brief Returns the number of input buffers reported by `kAudioDevicePropertyStreamConfiguration`. */
inline UInt32 getInputBufferCount(const MacOSCoreAudioApi &api, AudioDeviceID deviceId)
{
    const auto summary = getStreamConfiguration(api, deviceId, kAudioObjectPropertyScopeInput);
    return summary ? summary->bufferCount : 0;
}

/** @brief Returns the full POSIX executable path for @p pid via `proc_pidpath()`, or empty on failure. */
inline std::string getProcessExecutablePath(pid_t pid)
{
    if (pid <= 0)
    {
        return "";
    }

    char pathBuf[PROC_PIDPATHINFO_MAXSIZE] = { 0 };
    const int len = proc_pidpath(pid, pathBuf, sizeof(pathBuf));
    if (len <= 0)
    {
        return "";
    }
    return std::string(pathBuf, static_cast<size_t>(len));
}

/**
 * @brief Resolves the PID and executable path of the host application responsible for an XPC helper @p pid.
 *
 * Uses macOS's `responsibility_get_pid_responsible_for_pid` symbol when available. Returns
 * `std::nullopt` if the symbol is unavailable, lookup fails, or the responsible PID is @p pid itself.
 */
inline std::optional<std::pair<pid_t, std::string>> getResponsibleProcess(pid_t pid)
{
    if (pid <= 0)
    {
        return std::nullopt;
    }

    using ResponsiblePidFn = pid_t (*)(pid_t);
    static const ResponsiblePidFn fn = []() -> ResponsiblePidFn
    {
        ResponsiblePidFn resolved = nullptr;
        void *sym = dlsym(RTLD_DEFAULT, "responsibility_get_pid_responsible_for_pid");
        if (sym != nullptr)
        {
            static_assert(sizeof(resolved) == sizeof(sym));
            std::memcpy(&resolved, &sym, sizeof(resolved));
        }
        return resolved;
    }();

    if (fn == nullptr)
    {
        return std::nullopt;
    }

    const pid_t responsiblePid = fn(pid);
    if (responsiblePid <= 0 || responsiblePid == pid)
    {
        return std::nullopt;
    }
    return std::make_pair(responsiblePid, getProcessExecutablePath(responsiblePid));
}

/**
 * @brief Resolves the executable path of the host application responsible for an XPC helper @p pid.
 */
inline std::string getResponsibleExecutablePath(pid_t pid)
{
    if (auto responsible = getResponsibleProcess(pid))
    {
        return std::move(responsible->second);
    }
    return "";
}

} // namespace macos
} // namespace vmx
