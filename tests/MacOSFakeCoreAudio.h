#pragma once

/* ==== VMX Includes ======================================================= */
#include "MacOSCoreAudioApi.h"

/* ==== Standard Library Includes ========================================== */
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <type_traits>
#include <vector>

/* ==== Operating System Includes ========================================== */
#include <CoreAudio/CoreAudio.h>
#include <CoreFoundation/CoreFoundation.h>
#include <dispatch/dispatch.h>

namespace vmx::test
{

/**
 * @brief In-memory CoreAudio HAL fake backing a MacOSCoreAudioApi function table.
 *
 * Models the documented CoreAudio behaviours the macOS backend relies on:
 * - Objects (system object, devices, processes, taps, aggregate devices) carry
 *   properties addressed by (object, selector, scope, element).
 * - Getters for CFStringRef / CFURLRef properties return a +1 retained
 *   reference, which the caller must CFRelease.
 * - Property listeners are retained with Block_copy and dispatched on their
 *   registered GCD queue; removal matches object, address, queue, and block.
 * - Process taps, private aggregate devices, and IO procs are tracked by ID so
 *   tests can drive audio through IO procs and verify nothing leaks.
 *
 * Only one FakeCoreAudio instance may exist at a time, because the plain C
 * function pointers in MacOSCoreAudioApi route to it through a static pointer.
 */
class FakeCoreAudio
{
public: /* Types */
    enum class ErrorOp
    {
        Get,
        GetSize,
        Set,
        IsSettable,
        AddListener,
    };

public: /* Lifecycle */
    FakeCoreAudio();
    ~FakeCoreAudio();

    FakeCoreAudio(const FakeCoreAudio &) = delete;
    FakeCoreAudio &operator=(const FakeCoreAudio &) = delete;

    /** @brief Function table whose pointers dispatch to this fake. */
    const MacOSCoreAudioApi &api() const { return m_api; }

public: /* Property Configuration */
    template <typename T>
    void setProperty(
        AudioObjectID object,
        AudioObjectPropertySelector selector,
        AudioObjectPropertyScope scope,
        const T &value,
        AudioObjectPropertyElement element = kAudioObjectPropertyElementMain,
        bool settable = true
    )
    {
        static_assert(std::is_trivially_copyable_v<T>);
        std::vector<uint8_t> bytes(sizeof(T));
        std::memcpy(bytes.data(), &value, sizeof(T));
        setRawProperty(object, selector, scope, std::move(bytes), element, settable);
    }

    template <typename T>
    void setArrayProperty(
        AudioObjectID object,
        AudioObjectPropertySelector selector,
        AudioObjectPropertyScope scope,
        const std::vector<T> &items,
        AudioObjectPropertyElement element = kAudioObjectPropertyElementMain
    )
    {
        static_assert(std::is_trivially_copyable_v<T>);
        std::vector<uint8_t> bytes(items.size() * sizeof(T));
        if (!bytes.empty())
        {
            std::memcpy(bytes.data(), items.data(), bytes.size());
        }
        setRawProperty(object, selector, scope, std::move(bytes), element, false);
    }

    void setStringProperty(
        AudioObjectID object,
        AudioObjectPropertySelector selector,
        AudioObjectPropertyScope scope,
        std::string value,
        AudioObjectPropertyElement element = kAudioObjectPropertyElementMain
    );

    void setUrlProperty(
        AudioObjectID object,
        AudioObjectPropertySelector selector,
        AudioObjectPropertyScope scope,
        std::string pathOrUrl,
        bool isFilePath = true,
        AudioObjectPropertyElement element = kAudioObjectPropertyElementMain
    );

    void setNullCFProperty(
        AudioObjectID object,
        AudioObjectPropertySelector selector,
        AudioObjectPropertyScope scope,
        AudioObjectPropertyElement element = kAudioObjectPropertyElementMain
    );

    void setStreamConfig(
        AudioDeviceID deviceId,
        AudioObjectPropertyScope scope,
        const std::vector<UInt32> &bufferChannels
    );

    void removeProperty(
        AudioObjectID object,
        AudioObjectPropertySelector selector,
        AudioObjectPropertyScope scope,
        AudioObjectPropertyElement element = kAudioObjectPropertyElementMain
    );

    void setPropertySettable(
        AudioObjectID object,
        AudioObjectPropertySelector selector,
        AudioObjectPropertyScope scope,
        bool settable,
        AudioObjectPropertyElement element = kAudioObjectPropertyElementMain
    );

    void setPropertyError(
        AudioObjectID object,
        AudioObjectPropertySelector selector,
        AudioObjectPropertyScope scope,
        ErrorOp op,
        OSStatus error,
        AudioObjectPropertyElement element = kAudioObjectPropertyElementMain
    );

    void setShortSize(
        AudioObjectID object,
        AudioObjectPropertySelector selector,
        AudioObjectPropertyScope scope,
        UInt32 shortSize,
        AudioObjectPropertyElement element = kAudioObjectPropertyElementMain
    );

public: /* High-Level Object Builders */
    void addOutputDevice(
        AudioDeviceID deviceId,
        const std::string &uid,
        const std::string &name,
        UInt32 outputChannels = 2
    );

    /**
     * @brief Adds a process object.
     *
     * The backend looks up the real executable behind @p pid. Unless that is the point of
     * the test, give one above 99999, which macOS never assigns.
     */
    void addProcess(
        AudioObjectID processId,
        pid_t pid,
        const std::string &bundleId,
        const std::vector<AudioDeviceID> &outputDevices,
        UInt32 isRunningOutput = 1
    );

    void setSystemDevices(const std::vector<AudioDeviceID> &deviceIds);
    void setDefaultOutputDevice(AudioDeviceID deviceId);
    void setDefaultSystemOutputDevice(AudioDeviceID deviceId);
    void setProcessList(const std::vector<AudioObjectID> &processIds);

public: /* Listener Dispatch & Inspection */
    /**
     * @brief Fires every listener matching @p object and @p address on its GCD queue
     *        and waits synchronously for each block to finish.
     */
    void fire(AudioObjectID object, AudioObjectPropertyAddress address);

    void fire(
        AudioObjectID object,
        AudioObjectPropertySelector selector,
        AudioObjectPropertyScope scope = kAudioObjectPropertyScopeGlobal,
        AudioObjectPropertyElement element = kAudioObjectPropertyElementMain
    );

    size_t listenerCount() const;

public: /* Tap, Aggregate Device, and IO Proc Control */
    void setCreateTapError(OSStatus error);
    void setCreateAggregateError(OSStatus error);

    size_t liveTapCount() const;
    size_t liveAggregateCount() const;
    size_t liveIOProcCount() const;
    std::vector<AudioDeviceID> liveAggregateIds() const;

    /**
     * @brief Invokes the started IO proc registered on @p aggregateId with an
     *        interleaved float32 input buffer and matching output buffer.
     *
     * Never holds the fake's mutex while invoking the IO proc.
     */
    bool runIOProc(
        AudioDeviceID aggregateId,
        const std::vector<float> &interleavedInput,
        UInt32 channels = 2,
        std::vector<float> *outInterleavedOutput = nullptr
    );

    /** @brief Invokes every currently started IO proc with @p interleavedInput. */
    bool runAllIOProcs(const std::vector<float> &interleavedInput, UInt32 channels = 2);

private: /* Internal Types */
    struct PropertyKey
    {
        AudioObjectID object;
        AudioObjectPropertySelector selector;
        AudioObjectPropertyScope scope;
        AudioObjectPropertyElement element;

        auto operator<=>(const PropertyKey &) const = default;
    };

    enum class PropertyKind
    {
        Raw,
        CFString,
        CFUrl,
        NullCF,
    };

    struct PropertyEntry
    {
        PropertyKind kind = PropertyKind::Raw;
        std::vector<uint8_t> rawBytes;
        std::string cfText;
        bool urlIsFilePath = true;
        bool settable = true;
        OSStatus getError = noErr;
        OSStatus getSizeError = noErr;
        OSStatus setError = noErr;
        OSStatus isSettableError = noErr;
        OSStatus addListenerError = noErr;
        std::optional<UInt32> shortSize;
    };

    struct ListenerEntry
    {
        AudioObjectID object = kAudioObjectUnknown;
        AudioObjectPropertyAddress address{};
        dispatch_queue_t queue = nullptr;
        const void *originalBlock = nullptr;
        AudioObjectPropertyListenerBlock block = nullptr;
    };

    struct IOProcEntry
    {
        AudioDeviceID deviceId = kAudioObjectUnknown;
        AudioDeviceIOProc proc = nullptr;
        void *clientData = nullptr;
        bool started = false;
    };

private: /* CoreAudio Implementations */
    void setRawProperty(
        AudioObjectID object,
        AudioObjectPropertySelector selector,
        AudioObjectPropertyScope scope,
        std::vector<uint8_t> bytes,
        AudioObjectPropertyElement element,
        bool settable
    );
    Boolean hasPropertyImpl(AudioObjectID objectId, const AudioObjectPropertyAddress *address);
    OSStatus isPropertySettableImpl(
        AudioObjectID objectId,
        const AudioObjectPropertyAddress *address,
        Boolean *outIsSettable
    );
    OSStatus getPropertyDataSizeImpl(
        AudioObjectID objectId,
        const AudioObjectPropertyAddress *address,
        UInt32 *outDataSize
    );
    OSStatus getPropertyDataImpl(
        AudioObjectID objectId,
        const AudioObjectPropertyAddress *address,
        UInt32 *ioDataSize,
        void *outData
    );
    OSStatus setPropertyDataImpl(
        AudioObjectID objectId,
        const AudioObjectPropertyAddress *address,
        UInt32 inDataSize,
        const void *inData
    );
    OSStatus addListenerImpl(
        AudioObjectID objectId,
        const AudioObjectPropertyAddress *address,
        dispatch_queue_t queue,
        AudioObjectPropertyListenerBlock block
    );
    OSStatus removeListenerImpl(
        AudioObjectID objectId,
        const AudioObjectPropertyAddress *address,
        dispatch_queue_t queue,
        AudioObjectPropertyListenerBlock block
    );
    OSStatus createProcessTapImpl(CFTypeRef description, AudioObjectID *outTapId);
    OSStatus destroyProcessTapImpl(AudioObjectID tapId);
    OSStatus createAggregateDeviceImpl(CFDictionaryRef description, AudioDeviceID *outDeviceId);
    OSStatus destroyAggregateDeviceImpl(AudioDeviceID deviceId);
    OSStatus createIOProcIDImpl(
        AudioObjectID deviceId,
        AudioDeviceIOProc proc,
        void *clientData,
        AudioDeviceIOProcID *outIOProcId
    );
    OSStatus destroyIOProcIDImpl(AudioObjectID deviceId, AudioDeviceIOProcID ioProcId);
    OSStatus startIOProcImpl(AudioObjectID deviceId, AudioDeviceIOProcID ioProcId);
    OSStatus stopIOProcImpl(AudioObjectID deviceId, AudioDeviceIOProcID ioProcId);

    static FakeCoreAudio &current();
    static MacOSCoreAudioApi makeApiTable();

private: /* Members */
    static std::atomic<FakeCoreAudio *> s_instance;

    MacOSCoreAudioApi m_api;
    mutable std::mutex m_mutex;
    std::map<PropertyKey, PropertyEntry> m_properties;
    std::vector<ListenerEntry> m_listeners;
    AudioObjectID m_nextObjectId = 1000;
    uintptr_t m_nextIOProcToken = 1;
    std::set<AudioObjectID> m_liveTaps;
    std::vector<AudioDeviceID> m_liveAggregates;
    std::map<AudioDeviceIOProcID, IOProcEntry> m_ioProcs;
    OSStatus m_createTapError = noErr;
    OSStatus m_createAggregateError = noErr;
};

} // namespace vmx::test
