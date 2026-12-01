#pragma once

/* ==== VMX Includes ======================================================= */
#include <vmx/AudioDevice.h>
#include <vmx/AudioSession.h>
#include <vmx/Log.h>

/* ==== Standard Library Includes ========================================== */
#include <condition_variable>
#include <format>
#include <functional>
#include <mutex>
#include <queue>
#include <stdexcept>
#include <stop_token>
#include <string>
#include <thread>
#include <utility>

/* ==== Operating System Includes ========================================== */
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winerror.h>
#include <combaseapi.h>
#include <mmdeviceapi.h>
#include <audiopolicy.h>
#include <endpointvolume.h>
#include <functiondiscoverykeys_devpkey.h>
#include <propidl.h>

/* ==== Macros ============================================================= */
#define CHECK_HRESULT(hr)                                                                                   \
    do                                                                                                      \
    {                                                                                                       \
        if (FAILED((hr)))                                                                                   \
        {                                                                                                   \
            auto s = std::format("Error encountered at {}:{} hr:{:x}", __FILE__, __LINE__, (unsigned)hr);   \
            throw std::runtime_error(s);                                                                    \
        }                                                                                                   \
    }                                                                                                       \
    while (false)

#define LOCK_GUARD(mutex_var) const std::lock_guard<decltype(mutex_var)> lock(mutex_var)

namespace vmx
{

template <class T>
class QueuedWorkThread
{
public:
    QueuedWorkThread(std::function<void(const T&)> queuedWorkFunction)
      : m_queuedWorkFunction(std::move(queuedWorkFunction)),
        m_thread(std::bind_front(&QueuedWorkThread::workThreadFunc, this))
    {
    }

    void queue(T &&workItem)
    {
        {
            std::lock_guard guard(m_mutex);
            m_queue.push(std::move(workItem));
        }
        m_condition.notify_one();
    }

private:
    void workThreadFunc(std::stop_token stopToken)
    {
        while (true)
        {
            std::unique_lock lock(m_mutex);
            if (!m_condition.wait(lock, stopToken, [this]{ return !(this->m_queue.empty()); }))
            {
                lock.unlock();
                return;
            }
            T workItem = std::move(m_queue.front());
            m_queue.pop();
            lock.unlock();
            m_queuedWorkFunction(workItem);
        }
    }

private:
    std::function<void(const T&)> m_queuedWorkFunction;
    std::queue<T> m_queue;
    std::mutex m_mutex;
    std::condition_variable_any m_condition;
    std::jthread m_thread;
};

class CoInitializer
{
public:
    CoInitializer()
    {
        // Initialize the COM library on the current thread.
        HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        if (SUCCEEDED(hr))
        {
            m_bCoInitialized = true;
        }
        else if (hr != RPC_E_CHANGED_MODE)
        {
            logMessage(LogLevel::Info, "WindowsUtils",
                std::format("CoInitializeEx(COINIT_MULTITHREADED) failed: hr=0x{:x}", static_cast<unsigned>(hr)));
        }
    }

    ~CoInitializer()
    {
        // Free the COM library.
        if (m_bCoInitialized)
        {
            CoUninitialize();
        }
    }

    CoInitializer(const CoInitializer&) = delete;
    CoInitializer& operator=(const CoInitializer&) = delete;

private:
    bool m_bCoInitialized = false;
};

template <class ComClass>
class SmartComPtr
{
public:
    SmartComPtr(ComClass *pObject, bool bAddRef)
    {
        m_pObject = pObject;
        if (bAddRef && m_pObject)
        {
            m_pObject->AddRef();
        }
    }

    ~SmartComPtr()
    {
        if (m_pObject)
        {
            m_pObject->Release();
            m_pObject = nullptr;
        }
    }

    SmartComPtr(SmartComPtr<ComClass>&& other)
    {
        *this = std::move(other);
    }

    SmartComPtr<ComClass>& operator=(SmartComPtr<ComClass>&& other)
    {
        if (this != &other)
        {
            if (m_pObject)
            {
                m_pObject->Release();
            }
            m_pObject = other.m_pObject;
            other.m_pObject = nullptr;
        }

        return *this;
    }

    SmartComPtr<ComClass>() = delete;
    SmartComPtr<ComClass>(const SmartComPtr<ComClass>&) = delete;
    SmartComPtr<ComClass>& operator=(const SmartComPtr<ComClass>&) = delete;

    ComClass* operator->() const
    {
        return m_pObject;
    }

    ComClass* get() const
    {
        return m_pObject;
    }

private:
    ComClass *m_pObject = nullptr;
};

class ScopedPropVariant
{
public:
    ScopedPropVariant()
    {
        PropVariantInit(&m_var);
    }

    ~ScopedPropVariant()
    {
        (void)PropVariantClear(&m_var);
    }

    ScopedPropVariant(const ScopedPropVariant&) = delete;
    ScopedPropVariant& operator=(const ScopedPropVariant&) = delete;

    PROPVARIANT* ptr() { return &m_var; }
    const PROPVARIANT& get() const { return m_var; }

private:
    PROPVARIANT m_var;
};

class ScopedHandle
{
public:
    explicit ScopedHandle(HANDLE handle)
      : m_handle(handle)
    {
    }

    ~ScopedHandle()
    {
        if (m_handle != nullptr && m_handle != INVALID_HANDLE_VALUE)
        {
            CloseHandle(m_handle);
        }
    }

    ScopedHandle(const ScopedHandle&) = delete;
    ScopedHandle& operator=(const ScopedHandle&) = delete;

    HANDLE get() const { return m_handle; }
    explicit operator bool() const { return m_handle != nullptr && m_handle != INVALID_HANDLE_VALUE; }

private:
    HANDLE m_handle = nullptr;
};

namespace win
{

inline std::string utf8Encode(const std::wstring &wstr)
{
    if (wstr.empty())
    {
        return std::string();
    }
    int sizeNeeded = WideCharToMultiByte(CP_UTF8, 0, &wstr[0], static_cast<int>(wstr.size()), nullptr, 0, nullptr, nullptr);
    std::string strTo(static_cast<size_t>(sizeNeeded), 0);
    WideCharToMultiByte(CP_UTF8, 0, &wstr[0], static_cast<int>(wstr.size()), &strTo[0], sizeNeeded, nullptr, nullptr);
    return strTo;
}

inline AudioSession::State fromAudioSessionState(AudioSessionState state)
{
    switch (state)
    {
        case AudioSessionStateInactive: return AudioSession::State::Inactive;
        case AudioSessionStateActive:   return AudioSession::State::Active;
        case AudioSessionStateExpired:  return AudioSession::State::Expired;
        default:
            logMessage(LogLevel::Info, "WindowsUtils",
                std::format("Encountered unknown Windows AudioSessionState value: {}", static_cast<int>(state)));
            return AudioSession::State::Unknown;
    }
}

inline AudioDevice::State fromDeviceState(DWORD state)
{
    switch (state)
    {
        case DEVICE_STATE_ACTIVE:     return AudioDevice::State::Active;
        case DEVICE_STATE_DISABLED:   return AudioDevice::State::Disabled;
        case DEVICE_STATE_NOTPRESENT: return AudioDevice::State::NotPresent;
        case DEVICE_STATE_UNPLUGGED:  return AudioDevice::State::Unplugged;
        default:
            logMessage(LogLevel::Info, "WindowsUtils",
                std::format("Encountered unknown Windows device state value: 0x{:x}", static_cast<unsigned>(state)));
            return AudioDevice::State::Unknown;
    }
}

} // namespace win
} // namespace vmx
