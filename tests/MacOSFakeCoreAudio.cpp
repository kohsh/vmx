/* ==== Test Includes ====================================================== */
#include "MacOSFakeCoreAudio.h"

/* ==== Standard Library Includes ========================================== */
#include <algorithm>
#include <cassert>
#include <cstddef>
#include <cstring>
#include <utility>

/* ==== Operating System Includes ========================================== */
#include <Block.h>

namespace vmx::test
{

namespace
{

bool sameAddress(const AudioObjectPropertyAddress &a, const AudioObjectPropertyAddress &b)
{
    return a.mSelector == b.mSelector && a.mScope == b.mScope && a.mElement == b.mElement;
}

std::string cfStringToStdString(CFStringRef cfStr)
{
    if (cfStr == nullptr)
    {
        return "";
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

void releaseListener(AudioObjectPropertyListenerBlock block, dispatch_queue_t queue)
{
    if (block != nullptr)
    {
        Block_release(block);
    }
    if (queue != nullptr)
    {
        dispatch_release(queue);
    }
}

} // namespace

std::atomic<FakeCoreAudio *> FakeCoreAudio::s_instance{nullptr};

FakeCoreAudio::FakeCoreAudio()
  : m_api(makeApiTable())
{
    FakeCoreAudio *expected = nullptr;
    const bool registered = s_instance.compare_exchange_strong(expected, this, std::memory_order_acq_rel);
    assert(registered && "Only one FakeCoreAudio may exist at a time");
    (void)registered;

    // Model the CoreAudio HAL system object's default settable run-loop property
    // so MacOSVolumeMixer can detach HAL delivery from CFRunLoop unless a test
    // injects a fault on kAudioHardwarePropertyRunLoop.
    CFRunLoopRef runLoop = nullptr;
    setProperty(kAudioObjectSystemObject, kAudioHardwarePropertyRunLoop, kAudioObjectPropertyScopeGlobal, runLoop);
}

FakeCoreAudio::~FakeCoreAudio()
{
    s_instance.store(nullptr, std::memory_order_release);

    std::vector<ListenerEntry> remaining;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        remaining.swap(m_listeners);
    }
    for (auto &entry : remaining)
    {
        releaseListener(entry.block, entry.queue);
    }
}

FakeCoreAudio &
FakeCoreAudio::current()
{
    FakeCoreAudio *instance = s_instance.load(std::memory_order_acquire);
    assert(instance != nullptr && "FakeCoreAudio used after destruction");
    return *instance;
}

MacOSCoreAudioApi
FakeCoreAudio::makeApiTable()
{
    MacOSCoreAudioApi table;

    table.AudioObjectHasProperty = [](AudioObjectID inObjectID, const AudioObjectPropertyAddress *inAddress) -> Boolean
    {
        return current().hasPropertyImpl(inObjectID, inAddress);
    };

    table.AudioObjectIsPropertySettable = [](
        AudioObjectID inObjectID,
        const AudioObjectPropertyAddress *inAddress,
        Boolean *outIsSettable
    ) -> OSStatus
    {
        return current().isPropertySettableImpl(inObjectID, inAddress, outIsSettable);
    };

    table.AudioObjectGetPropertyDataSize = [](
        AudioObjectID inObjectID,
        const AudioObjectPropertyAddress *inAddress,
        UInt32 inQualifierDataSize,
        const void *inQualifierData,
        UInt32 *outDataSize
    ) -> OSStatus
    {
        (void)inQualifierDataSize;
        (void)inQualifierData;
        return current().getPropertyDataSizeImpl(inObjectID, inAddress, outDataSize);
    };

    table.AudioObjectGetPropertyData = [](
        AudioObjectID inObjectID,
        const AudioObjectPropertyAddress *inAddress,
        UInt32 inQualifierDataSize,
        const void *inQualifierData,
        UInt32 *ioDataSize,
        void *outData
    ) -> OSStatus
    {
        (void)inQualifierDataSize;
        (void)inQualifierData;
        return current().getPropertyDataImpl(inObjectID, inAddress, ioDataSize, outData);
    };

    table.AudioObjectSetPropertyData = [](
        AudioObjectID inObjectID,
        const AudioObjectPropertyAddress *inAddress,
        UInt32 inQualifierDataSize,
        const void *inQualifierData,
        UInt32 inDataSize,
        const void *inData
    ) -> OSStatus
    {
        (void)inQualifierDataSize;
        (void)inQualifierData;
        return current().setPropertyDataImpl(inObjectID, inAddress, inDataSize, inData);
    };

    table.AudioObjectAddPropertyListenerBlock = [](
        AudioObjectID inObjectID,
        const AudioObjectPropertyAddress *inAddress,
        dispatch_queue_t inDispatchQueue,
        AudioObjectPropertyListenerBlock inListener
    ) -> OSStatus
    {
        return current().addListenerImpl(inObjectID, inAddress, inDispatchQueue, inListener);
    };

    table.AudioObjectRemovePropertyListenerBlock = [](
        AudioObjectID inObjectID,
        const AudioObjectPropertyAddress *inAddress,
        dispatch_queue_t inDispatchQueue,
        AudioObjectPropertyListenerBlock inListener
    ) -> OSStatus
    {
        return current().removeListenerImpl(inObjectID, inAddress, inDispatchQueue, inListener);
    };

    table.AudioHardwareCreateProcessTap = [](CFTypeRef description, AudioObjectID *pTapId) -> OSStatus
    {
        return current().createProcessTapImpl(description, pTapId);
    };

    table.AudioHardwareDestroyProcessTap = [](AudioObjectID tapId) -> OSStatus
    {
        return current().destroyProcessTapImpl(tapId);
    };

    table.AudioHardwareCreateAggregateDevice = [](CFDictionaryRef inDescription, AudioDeviceID *outDeviceID) -> OSStatus
    {
        return current().createAggregateDeviceImpl(inDescription, outDeviceID);
    };

    table.AudioHardwareDestroyAggregateDevice = [](AudioDeviceID inDeviceID) -> OSStatus
    {
        return current().destroyAggregateDeviceImpl(inDeviceID);
    };

    table.AudioDeviceCreateIOProcID = [](
        AudioObjectID inDevice,
        AudioDeviceIOProc inProc,
        void *inClientData,
        AudioDeviceIOProcID *outIOProcID
    ) -> OSStatus
    {
        return current().createIOProcIDImpl(inDevice, inProc, inClientData, outIOProcID);
    };

    table.AudioDeviceDestroyIOProcID = [](AudioObjectID inDevice, AudioDeviceIOProcID inIOProcID) -> OSStatus
    {
        return current().destroyIOProcIDImpl(inDevice, inIOProcID);
    };

    table.AudioDeviceStart = [](AudioObjectID inDevice, AudioDeviceIOProcID inProcID) -> OSStatus
    {
        return current().startIOProcImpl(inDevice, inProcID);
    };

    table.AudioDeviceStop = [](AudioObjectID inDevice, AudioDeviceIOProcID inProcID) -> OSStatus
    {
        return current().stopIOProcImpl(inDevice, inProcID);
    };

    return table;
}

/* ==== Property Configuration ============================================= */

void
FakeCoreAudio::setRawProperty(
    AudioObjectID object,
    AudioObjectPropertySelector selector,
    AudioObjectPropertyScope scope,
    std::vector<uint8_t> bytes,
    AudioObjectPropertyElement element,
    bool settable
)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    auto &entry = m_properties[{ object, selector, scope, element }];
    entry.kind = PropertyKind::Raw;
    entry.rawBytes = std::move(bytes);
    entry.settable = settable;
}

void
FakeCoreAudio::setStringProperty(
    AudioObjectID object,
    AudioObjectPropertySelector selector,
    AudioObjectPropertyScope scope,
    std::string value,
    AudioObjectPropertyElement element
)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    auto &entry = m_properties[{ object, selector, scope, element }];
    entry.kind = PropertyKind::CFString;
    entry.cfText = std::move(value);
    entry.settable = false;
}

void
FakeCoreAudio::setUrlProperty(
    AudioObjectID object,
    AudioObjectPropertySelector selector,
    AudioObjectPropertyScope scope,
    std::string pathOrUrl,
    bool isFilePath,
    AudioObjectPropertyElement element
)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    auto &entry = m_properties[{ object, selector, scope, element }];
    entry.kind = PropertyKind::CFUrl;
    entry.cfText = std::move(pathOrUrl);
    entry.urlIsFilePath = isFilePath;
    entry.settable = false;
}

void
FakeCoreAudio::setNullCFProperty(
    AudioObjectID object,
    AudioObjectPropertySelector selector,
    AudioObjectPropertyScope scope,
    AudioObjectPropertyElement element
)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    auto &entry = m_properties[{ object, selector, scope, element }];
    entry.kind = PropertyKind::NullCF;
    entry.settable = false;
}

void
FakeCoreAudio::setStreamConfig(
    AudioDeviceID deviceId,
    AudioObjectPropertyScope scope,
    const std::vector<UInt32> &bufferChannels
)
{
    // CoreAudio encodes kAudioDevicePropertyStreamConfiguration as a variable-size
    // AudioBufferList: a 4-byte mNumberBuffers header followed by mNumberBuffers
    // AudioBuffer structs at offsetof(AudioBufferList, mBuffers).
    const size_t totalBytes = offsetof(AudioBufferList, mBuffers) + bufferChannels.size() * sizeof(AudioBuffer);
    std::vector<uint8_t> bytes(totalBytes, 0);
    const UInt32 count = static_cast<UInt32>(bufferChannels.size());
    std::memcpy(bytes.data(), &count, sizeof(count));

    for (size_t i = 0; i < bufferChannels.size(); ++i)
    {
        AudioBuffer buf{};
        buf.mNumberChannels = bufferChannels[i];
        std::memcpy(bytes.data() + offsetof(AudioBufferList, mBuffers) + i * sizeof(AudioBuffer), &buf, sizeof(buf));
    }

    setRawProperty(deviceId, kAudioDevicePropertyStreamConfiguration, scope, std::move(bytes),
        kAudioObjectPropertyElementMain, false);
}

void
FakeCoreAudio::removeProperty(
    AudioObjectID object,
    AudioObjectPropertySelector selector,
    AudioObjectPropertyScope scope,
    AudioObjectPropertyElement element
)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_properties.erase({ object, selector, scope, element });
}

void
FakeCoreAudio::setPropertySettable(
    AudioObjectID object,
    AudioObjectPropertySelector selector,
    AudioObjectPropertyScope scope,
    bool settable,
    AudioObjectPropertyElement element
)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_properties[{ object, selector, scope, element }].settable = settable;
}

void
FakeCoreAudio::setPropertyError(
    AudioObjectID object,
    AudioObjectPropertySelector selector,
    AudioObjectPropertyScope scope,
    ErrorOp op,
    OSStatus error,
    AudioObjectPropertyElement element
)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    auto &entry = m_properties[{ object, selector, scope, element }];
    switch (op)
    {
        case ErrorOp::Get:
            entry.getError = error;
            break;
        case ErrorOp::GetSize:
            entry.getSizeError = error;
            break;
        case ErrorOp::Set:
            entry.setError = error;
            break;
        case ErrorOp::IsSettable:
            entry.isSettableError = error;
            break;
        case ErrorOp::AddListener:
            entry.addListenerError = error;
            break;
    }
}

void
FakeCoreAudio::setShortSize(
    AudioObjectID object,
    AudioObjectPropertySelector selector,
    AudioObjectPropertyScope scope,
    UInt32 shortSize,
    AudioObjectPropertyElement element
)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_properties[{ object, selector, scope, element }].shortSize = shortSize;
}

/* ==== High-Level Object Builders ========================================= */

void
FakeCoreAudio::addOutputDevice(
    AudioDeviceID deviceId,
    const std::string &uid,
    const std::string &name,
    UInt32 outputChannels
)
{
    setStringProperty(deviceId, kAudioDevicePropertyDeviceUID, kAudioObjectPropertyScopeGlobal, uid);
    setStringProperty(deviceId, kAudioObjectPropertyName, kAudioObjectPropertyScopeGlobal, name);
    setProperty<UInt32>(deviceId, kAudioDevicePropertyDeviceIsAlive, kAudioObjectPropertyScopeGlobal, 1u,
        kAudioObjectPropertyElementMain, false);
    setProperty<UInt32>(deviceId, kAudioDevicePropertyJackIsConnected, kAudioObjectPropertyScopeOutput, 1u,
        kAudioObjectPropertyElementMain, false);
    if (outputChannels > 0)
    {
        setStreamConfig(deviceId, kAudioObjectPropertyScopeOutput, { outputChannels });
    }
    else
    {
        setStreamConfig(deviceId, kAudioObjectPropertyScopeOutput, {});
    }
}

void
FakeCoreAudio::addProcess(
    AudioObjectID processId,
    pid_t pid,
    const std::string &bundleId,
    const std::vector<AudioDeviceID> &outputDevices,
    UInt32 isRunningOutput
)
{
    setProperty<pid_t>(processId, kAudioProcessPropertyPID, kAudioObjectPropertyScopeGlobal, pid,
        kAudioObjectPropertyElementMain, false);
    if (!bundleId.empty())
    {
        setStringProperty(processId, kAudioProcessPropertyBundleID, kAudioObjectPropertyScopeGlobal, bundleId);
    }
    setArrayProperty<AudioDeviceID>(processId, kAudioProcessPropertyDevices, kAudioObjectPropertyScopeOutput,
        outputDevices);
    setProperty<UInt32>(processId, kAudioProcessPropertyIsRunningOutput, kAudioObjectPropertyScopeGlobal,
        isRunningOutput, kAudioObjectPropertyElementMain, false);
}

void
FakeCoreAudio::setSystemDevices(const std::vector<AudioDeviceID> &deviceIds)
{
    setArrayProperty<AudioDeviceID>(kAudioObjectSystemObject, kAudioHardwarePropertyDevices,
        kAudioObjectPropertyScopeGlobal, deviceIds);
}

void
FakeCoreAudio::setDefaultOutputDevice(AudioDeviceID deviceId)
{
    setProperty<AudioDeviceID>(kAudioObjectSystemObject, kAudioHardwarePropertyDefaultOutputDevice,
        kAudioObjectPropertyScopeGlobal, deviceId, kAudioObjectPropertyElementMain, false);
}

void
FakeCoreAudio::setDefaultSystemOutputDevice(AudioDeviceID deviceId)
{
    setProperty<AudioDeviceID>(kAudioObjectSystemObject, kAudioHardwarePropertyDefaultSystemOutputDevice,
        kAudioObjectPropertyScopeGlobal, deviceId, kAudioObjectPropertyElementMain, false);
}

void
FakeCoreAudio::setProcessList(const std::vector<AudioObjectID> &processIds)
{
    setArrayProperty<AudioObjectID>(kAudioObjectSystemObject, kAudioHardwarePropertyProcessObjectList,
        kAudioObjectPropertyScopeGlobal, processIds);
}

/* ==== Listener Dispatch & Inspection ===================================== */

void
FakeCoreAudio::fire(AudioObjectID object, AudioObjectPropertyAddress address)
{
    // Copy and retain matching listener blocks and queues while locked, then
    // invoke them outside m_mutex so callbacks may freely query CoreAudio.
    std::vector<std::pair<dispatch_queue_t, AudioObjectPropertyListenerBlock>> matched;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        for (const auto &entry : m_listeners)
        {
            if (entry.object == object && sameAddress(entry.address, address))
            {
                if (entry.queue != nullptr)
                {
                    dispatch_retain(entry.queue);
                }
                matched.emplace_back(entry.queue, Block_copy(entry.block));
            }
        }
    }

    for (const auto &item : matched)
    {
        dispatch_queue_t queue = item.first;
        AudioObjectPropertyListenerBlock block = item.second;
        if (queue != nullptr)
        {
            dispatch_sync(queue, ^{
                block(1, &address);
            });
        }
        else
        {
            block(1, &address);
        }
        releaseListener(block, queue);
    }
}

void
FakeCoreAudio::fire(
    AudioObjectID object,
    AudioObjectPropertySelector selector,
    AudioObjectPropertyScope scope,
    AudioObjectPropertyElement element
)
{
    fire(object, AudioObjectPropertyAddress{ selector, scope, element });
}

size_t
FakeCoreAudio::listenerCount() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_listeners.size();
}

/* ==== Tap, Aggregate Device, and IO Proc Control ========================= */

void
FakeCoreAudio::setCreateTapError(OSStatus error)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_createTapError = error;
}

void
FakeCoreAudio::setCreateAggregateError(OSStatus error)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_createAggregateError = error;
}

size_t
FakeCoreAudio::liveTapCount() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_liveTaps.size();
}

size_t
FakeCoreAudio::liveAggregateCount() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_liveAggregates.size();
}

size_t
FakeCoreAudio::liveIOProcCount() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_ioProcs.size();
}

std::vector<AudioDeviceID>
FakeCoreAudio::liveAggregateIds() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_liveAggregates;
}

bool
FakeCoreAudio::runIOProc(
    AudioDeviceID aggregateId,
    const std::vector<float> &interleavedInput,
    UInt32 channels,
    std::vector<float> *outInterleavedOutput
)
{
    IOProcEntry target{};
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        for (const auto &[token, entry] : m_ioProcs)
        {
            (void)token;
            if (entry.deviceId == aggregateId && entry.started)
            {
                target = entry;
                break;
            }
        }
    }

    if (target.proc == nullptr)
    {
        return false;
    }

    std::vector<float> inputCopy = interleavedInput;
    std::vector<float> outputBuf(interleavedInput.size(), 0.0f);

    AudioBufferList inList{};
    inList.mNumberBuffers = 1;
    inList.mBuffers[0].mNumberChannels = channels;
    inList.mBuffers[0].mDataByteSize = static_cast<UInt32>(inputCopy.size() * sizeof(float));
    inList.mBuffers[0].mData = inputCopy.empty() ? nullptr : inputCopy.data();

    AudioBufferList outList{};
    outList.mNumberBuffers = 1;
    outList.mBuffers[0].mNumberChannels = channels;
    outList.mBuffers[0].mDataByteSize = static_cast<UInt32>(outputBuf.size() * sizeof(float));
    outList.mBuffers[0].mData = outputBuf.empty() ? nullptr : outputBuf.data();

    AudioTimeStamp now{};
    AudioTimeStamp inTime{};
    AudioTimeStamp outTime{};
    (void)target.proc(target.deviceId, &now, &inList, &inTime, &outList, &outTime, target.clientData);

    if (outInterleavedOutput != nullptr)
    {
        *outInterleavedOutput = std::move(outputBuf);
    }
    return true;
}

bool
FakeCoreAudio::runAllIOProcs(const std::vector<float> &interleavedInput, UInt32 channels)
{
    std::vector<AudioDeviceID> ids;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        for (const auto &[token, entry] : m_ioProcs)
        {
            (void)token;
            if (entry.started)
            {
                ids.push_back(entry.deviceId);
            }
        }
    }

    bool ranAny = false;
    for (AudioDeviceID aggId : ids)
    {
        if (runIOProc(aggId, interleavedInput, channels))
        {
            ranAny = true;
        }
    }
    return ranAny;
}

/* ==== CoreAudio Implementations ========================================== */

Boolean
FakeCoreAudio::hasPropertyImpl(AudioObjectID objectId, const AudioObjectPropertyAddress *address)
{
    if (address == nullptr)
    {
        return false;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_properties.contains({ objectId, address->mSelector, address->mScope, address->mElement }) ? 1 : 0;
}

OSStatus
FakeCoreAudio::isPropertySettableImpl(
    AudioObjectID objectId,
    const AudioObjectPropertyAddress *address,
    Boolean *outIsSettable
)
{
    if (address == nullptr || outIsSettable == nullptr)
    {
        return kAudioHardwareIllegalOperationError;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    const auto it = m_properties.find({ objectId, address->mSelector, address->mScope, address->mElement });
    if (it == m_properties.end())
    {
        return kAudioHardwareUnknownPropertyError;
    }
    if (it->second.isSettableError != noErr)
    {
        return it->second.isSettableError;
    }
    *outIsSettable = it->second.settable ? 1 : 0;
    return noErr;
}

OSStatus
FakeCoreAudio::getPropertyDataSizeImpl(
    AudioObjectID objectId,
    const AudioObjectPropertyAddress *address,
    UInt32 *outDataSize
)
{
    if (address == nullptr || outDataSize == nullptr)
    {
        return kAudioHardwareIllegalOperationError;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    const auto it = m_properties.find({ objectId, address->mSelector, address->mScope, address->mElement });
    if (it == m_properties.end())
    {
        return kAudioHardwareUnknownPropertyError;
    }
    if (it->second.getSizeError != noErr)
    {
        return it->second.getSizeError;
    }
    if (it->second.shortSize.has_value())
    {
        *outDataSize = *it->second.shortSize;
        return noErr;
    }
    switch (it->second.kind)
    {
        case PropertyKind::Raw:
            *outDataSize = static_cast<UInt32>(it->second.rawBytes.size());
            break;
        case PropertyKind::CFString:
            *outDataSize = sizeof(CFStringRef);
            break;
        case PropertyKind::CFUrl:
            *outDataSize = sizeof(CFURLRef);
            break;
        case PropertyKind::NullCF:
            *outDataSize = sizeof(CFTypeRef);
            break;
    }
    return noErr;
}

OSStatus
FakeCoreAudio::getPropertyDataImpl(
    AudioObjectID objectId,
    const AudioObjectPropertyAddress *address,
    UInt32 *ioDataSize,
    void *outData
)
{
    if (address == nullptr || ioDataSize == nullptr || outData == nullptr)
    {
        return kAudioHardwareIllegalOperationError;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    const auto it = m_properties.find({ objectId, address->mSelector, address->mScope, address->mElement });
    if (it == m_properties.end())
    {
        return kAudioHardwareUnknownPropertyError;
    }
    const PropertyEntry &entry = it->second;
    if (entry.getError != noErr)
    {
        return entry.getError;
    }

    if (entry.kind == PropertyKind::Raw)
    {
        const UInt32 available = entry.shortSize.has_value()
            ? std::min(*entry.shortSize, static_cast<UInt32>(entry.rawBytes.size()))
            : static_cast<UInt32>(entry.rawBytes.size());
        const UInt32 toCopy = std::min(*ioDataSize, available);
        if (toCopy > 0)
        {
            std::memcpy(outData, entry.rawBytes.data(), toCopy);
        }
        *ioDataSize = entry.shortSize.has_value() ? std::min(*ioDataSize, *entry.shortSize) : toCopy;
        return noErr;
    }

    // CoreAudio returns CFStringRef and CFURLRef properties with a +1 retain
    // count that the caller releases via CFRelease.
    if (entry.shortSize.has_value() && *entry.shortSize < sizeof(CFTypeRef))
    {
        *ioDataSize = std::min(*ioDataSize, *entry.shortSize);
        return noErr;
    }
    if (*ioDataSize < sizeof(CFTypeRef))
    {
        return kAudioHardwareBadPropertySizeError;
    }

    if (entry.kind == PropertyKind::NullCF)
    {
        CFTypeRef nullRef = nullptr;
        std::memcpy(outData, &nullRef, sizeof(nullRef));
        *ioDataSize = sizeof(nullRef);
        return noErr;
    }

    if (entry.kind == PropertyKind::CFString)
    {
        CFStringRef cfStr = CFStringCreateWithBytes(
            kCFAllocatorDefault,
            reinterpret_cast<const UInt8 *>(entry.cfText.data()),
            static_cast<CFIndex>(entry.cfText.size()),
            kCFStringEncodingUTF8,
            false
        );
        std::memcpy(outData, &cfStr, sizeof(cfStr));
        *ioDataSize = sizeof(cfStr);
        return noErr;
    }

    CFURLRef cfUrl = nullptr;
    if (entry.urlIsFilePath)
    {
        cfUrl = CFURLCreateFromFileSystemRepresentation(
            kCFAllocatorDefault,
            reinterpret_cast<const UInt8 *>(entry.cfText.data()),
            static_cast<CFIndex>(entry.cfText.size()),
            false
        );
    }
    else
    {
        CFStringRef cfStr = CFStringCreateWithBytes(
            kCFAllocatorDefault,
            reinterpret_cast<const UInt8 *>(entry.cfText.data()),
            static_cast<CFIndex>(entry.cfText.size()),
            kCFStringEncodingUTF8,
            false
        );
        if (cfStr != nullptr)
        {
            cfUrl = CFURLCreateWithString(kCFAllocatorDefault, cfStr, nullptr);
            CFRelease(cfStr);
        }
    }
    std::memcpy(outData, &cfUrl, sizeof(cfUrl));
    *ioDataSize = sizeof(cfUrl);
    return noErr;
}

OSStatus
FakeCoreAudio::setPropertyDataImpl(
    AudioObjectID objectId,
    const AudioObjectPropertyAddress *address,
    UInt32 inDataSize,
    const void *inData
)
{
    if (address == nullptr || (inDataSize > 0 && inData == nullptr))
    {
        return kAudioHardwareIllegalOperationError;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    const auto it = m_properties.find({ objectId, address->mSelector, address->mScope, address->mElement });
    if (it == m_properties.end())
    {
        return kAudioHardwareUnknownPropertyError;
    }
    PropertyEntry &entry = it->second;
    if (entry.setError != noErr)
    {
        return entry.setError;
    }
    if (!entry.settable)
    {
        return kAudioHardwareUnsupportedOperationError;
    }
    entry.kind = PropertyKind::Raw;
    entry.rawBytes.resize(inDataSize);
    if (inDataSize > 0)
    {
        std::memcpy(entry.rawBytes.data(), inData, inDataSize);
    }
    return noErr;
}

OSStatus
FakeCoreAudio::addListenerImpl(
    AudioObjectID objectId,
    const AudioObjectPropertyAddress *address,
    dispatch_queue_t queue,
    AudioObjectPropertyListenerBlock block
)
{
    if (address == nullptr || block == nullptr)
    {
        return kAudioHardwareIllegalOperationError;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    const auto it = m_properties.find({ objectId, address->mSelector, address->mScope, address->mElement });
    if (it != m_properties.end() && it->second.addListenerError != noErr)
    {
        return it->second.addListenerError;
    }

    // CoreAudio retains the listener block and dispatch queue until removed.
    if (queue != nullptr)
    {
        dispatch_retain(queue);
    }
    m_listeners.push_back(ListenerEntry{
        objectId,
        *address,
        queue,
        static_cast<const void *>(block),
        Block_copy(block)
    });
    return noErr;
}

OSStatus
FakeCoreAudio::removeListenerImpl(
    AudioObjectID objectId,
    const AudioObjectPropertyAddress *address,
    dispatch_queue_t queue,
    AudioObjectPropertyListenerBlock block
)
{
    if (address == nullptr || block == nullptr)
    {
        return kAudioHardwareIllegalOperationError;
    }

    AudioObjectPropertyListenerBlock copiedBlock = nullptr;
    dispatch_queue_t retainedQueue = nullptr;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        const auto it = std::find_if(m_listeners.begin(), m_listeners.end(), [&](const ListenerEntry &entry)
        {
            return entry.object == objectId &&
                   sameAddress(entry.address, *address) &&
                   entry.queue == queue &&
                   entry.originalBlock == static_cast<const void *>(block);
        });
        if (it == m_listeners.end())
        {
            return noErr;
        }
        copiedBlock = it->block;
        retainedQueue = it->queue;
        m_listeners.erase(it);
    }

    releaseListener(copiedBlock, retainedQueue);
    return noErr;
}

OSStatus
FakeCoreAudio::createProcessTapImpl(CFTypeRef description, AudioObjectID *outTapId)
{
    (void)description;
    if (outTapId == nullptr)
    {
        return kAudioHardwareIllegalOperationError;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_createTapError != noErr)
    {
        return m_createTapError;
    }

    const AudioObjectID tapId = m_nextObjectId++;
    m_liveTaps.insert(tapId);

    // Model a macOS 14.2+ process tap exposing a UID and a settable description
    // property so in-place CATapMuteBehavior promotion succeeds without restart.
    PropertyEntry uidEntry;
    uidEntry.kind = PropertyKind::CFString;
    uidEntry.cfText = "fake-tap-" + std::to_string(tapId);
    uidEntry.settable = false;
    m_properties[{ tapId, kAudioTapPropertyUID, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain }] =
        std::move(uidEntry);

    PropertyEntry descEntry;
    descEntry.kind = PropertyKind::Raw;
    descEntry.rawBytes.resize(sizeof(CFTypeRef), 0);
    descEntry.settable = true;
    m_properties[{ tapId, kAudioTapPropertyDescription, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain }] =
        std::move(descEntry);

    *outTapId = tapId;
    return noErr;
}

OSStatus
FakeCoreAudio::destroyProcessTapImpl(AudioObjectID tapId)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_liveTaps.erase(tapId);
    for (auto it = m_properties.begin(); it != m_properties.end();)
    {
        if (it->first.object == tapId)
        {
            it = m_properties.erase(it);
        }
        else
        {
            ++it;
        }
    }
    return noErr;
}

OSStatus
FakeCoreAudio::createAggregateDeviceImpl(CFDictionaryRef description, AudioDeviceID *outDeviceId)
{
    if (outDeviceId == nullptr)
    {
        return kAudioHardwareIllegalOperationError;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_createAggregateError != noErr)
    {
        return m_createAggregateError;
    }

    const AudioDeviceID aggId = m_nextObjectId++;
    m_liveAggregates.push_back(aggId);

    if (description != nullptr)
    {
        const void *uidVal = CFDictionaryGetValue(description, CFSTR(kAudioAggregateDeviceUIDKey));
        if (uidVal != nullptr && CFGetTypeID(uidVal) == CFStringGetTypeID())
        {
            PropertyEntry uidEntry;
            uidEntry.kind = PropertyKind::CFString;
            uidEntry.cfText = cfStringToStdString(static_cast<CFStringRef>(uidVal));
            uidEntry.settable = false;
            m_properties[{ aggId, kAudioDevicePropertyDeviceUID, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain }] =
                std::move(uidEntry);
        }
    }

    *outDeviceId = aggId;
    return noErr;
}

OSStatus
FakeCoreAudio::destroyAggregateDeviceImpl(AudioDeviceID deviceId)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    std::erase(m_liveAggregates, deviceId);
    for (auto it = m_properties.begin(); it != m_properties.end();)
    {
        if (it->first.object == deviceId)
        {
            it = m_properties.erase(it);
        }
        else
        {
            ++it;
        }
    }
    return noErr;
}

OSStatus
FakeCoreAudio::createIOProcIDImpl(
    AudioObjectID deviceId,
    AudioDeviceIOProc proc,
    void *clientData,
    AudioDeviceIOProcID *outIOProcId
)
{
    if (proc == nullptr || outIOProcId == nullptr)
    {
        return kAudioHardwareIllegalOperationError;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    const auto token = reinterpret_cast<AudioDeviceIOProcID>(m_nextIOProcToken++);
    m_ioProcs.emplace(token, IOProcEntry{ deviceId, proc, clientData, false });
    *outIOProcId = token;
    return noErr;
}

OSStatus
FakeCoreAudio::destroyIOProcIDImpl(AudioObjectID deviceId, AudioDeviceIOProcID ioProcId)
{
    (void)deviceId;
    std::lock_guard<std::mutex> lock(m_mutex);
    m_ioProcs.erase(ioProcId);
    return noErr;
}

OSStatus
FakeCoreAudio::startIOProcImpl(AudioObjectID deviceId, AudioDeviceIOProcID ioProcId)
{
    (void)deviceId;
    std::lock_guard<std::mutex> lock(m_mutex);
    const auto it = m_ioProcs.find(ioProcId);
    if (it == m_ioProcs.end())
    {
        return kAudioHardwareBadObjectError;
    }
    it->second.started = true;
    return noErr;
}

OSStatus
FakeCoreAudio::stopIOProcImpl(AudioObjectID deviceId, AudioDeviceIOProcID ioProcId)
{
    (void)deviceId;
    std::lock_guard<std::mutex> lock(m_mutex);
    const auto it = m_ioProcs.find(ioProcId);
    if (it == m_ioProcs.end())
    {
        return kAudioHardwareBadObjectError;
    }
    it->second.started = false;
    return noErr;
}

} // namespace vmx::test
