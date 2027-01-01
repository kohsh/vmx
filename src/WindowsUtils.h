/**
 * @file WindowsUtils.h
 * @brief RAII COM wrappers, UTF-8 / WASAPI conversion helpers, and background queue utilities for Windows.
 * @ingroup internal_windows
 */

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

/**
 * @brief Throws `std::runtime_error` with file, line, and hex `HRESULT` if `FAILED(hr)`.
 * @ingroup internal_windows
 */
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

/**
 * @brief Scoped `std::lock_guard` helper matching the mutex's declared type.
 * @ingroup internal_windows
 */
#define LOCK_GUARD(mutex_var) const std::lock_guard<decltype(mutex_var)> lock(mutex_var)

namespace vmx
{

/**
 * @brief Single-consumer FIFO worker thread (`std::jthread`) for deferred work items.
 * @ingroup internal_windows
 *
 * Used by `WindowsAudioDevice` to tear down expired WASAPI sessions off COM notification
 * threads, avoiding re-entrant deadlocks during `UnregisterAudioSessionNotification()`.
 *
 * @tparam T Work item payload type.
 */
template <class T>
class QueuedWorkThread
{
public:
    /** @brief Spawns the worker thread that invokes @p queuedWorkFunction for each queued item. */
    QueuedWorkThread(std::function<void(const T&)> queuedWorkFunction)
      : m_queuedWorkFunction(std::move(queuedWorkFunction)),
        m_thread(std::bind_front(&QueuedWorkThread::workThreadFunc, this))
    {
    }

    /** @brief Enqueues @p workItem for FIFO execution and wakes the worker thread. */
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

/**
 * @brief Scoped RAII guard initializing COM (`COINIT_MULTITHREADED`) on the current thread.
 * @ingroup internal_windows
 *
 * Balances `CoInitializeEx()` with `CoUninitialize()` only if initialization succeeded.
 * Tolerates `RPC_E_CHANGED_MODE` when the caller already initialized COM in STA mode.
 */
class CoInitializer
{
public:
    /** @brief Attempts to initialize COM with `COINIT_MULTITHREADED`. */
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

    /** @brief Calls `CoUninitialize()` if this guard initialized COM. */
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

/**
 * @brief Move-only RAII smart pointer for Windows COM interface pointers.
 * @ingroup internal_windows
 * @tparam ComClass COM interface type implementing `AddRef()` and `Release()`.
 */
template <class ComClass>
class SmartComPtr
{
public:
    /**
     * @brief Wraps raw COM pointer @p pObject, optionally calling `AddRef()`.
     * @param pObject COM interface pointer (may be `nullptr`).
     * @param bAddRef When true, increments the reference count; when false, adopts an existing ref.
     */
    SmartComPtr(ComClass *pObject, bool bAddRef)
    {
        m_pObject = pObject;
        if (bAddRef && m_pObject)
        {
            m_pObject->AddRef();
        }
    }

    /** @brief Releases the held COM interface pointer if non-null. */
    ~SmartComPtr()
    {
        if (m_pObject)
        {
            m_pObject->Release();
            m_pObject = nullptr;
        }
    }

    /** @brief Move constructor transferring COM ownership without altering refcounts. */
    SmartComPtr(SmartComPtr<ComClass>&& other)
    {
        *this = std::move(other);
    }

    /** @brief Move assignment releasing any previously held interface before taking ownership. */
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

    /** @brief Dereferences the wrapped COM interface pointer. */
    ComClass* operator->() const
    {
        return m_pObject;
    }

    /** @brief Returns the raw COM interface pointer without transferring ownership. */
    ComClass* get() const
    {
        return m_pObject;
    }

private:
    ComClass *m_pObject = nullptr;
};

/**
 * @brief Runs a function when it leaves scope, unless dismissed.
 * @ingroup internal_windows
 *
 * The constructors register COM callbacks, then go on making calls that can throw. A
 * constructor that throws never runs its destructor, so each holds one of these to unregister
 * what it registered, and dismisses it once it is complete.
 */
class ScopeGuard
{
public:
    /** @brief Runs @p onExit at the end of the scope. */
    explicit ScopeGuard(std::function<void()> onExit) : m_onExit(std::move(onExit)) {}

    /** @brief Runs the function, unless `dismiss()` was called. */
    ~ScopeGuard()
    {
        if (m_onExit)
        {
            m_onExit();
        }
    }

    /** @brief Keeps the function from running. */
    void dismiss() { m_onExit = nullptr; }

    ScopeGuard(const ScopeGuard&) = delete;
    ScopeGuard& operator=(const ScopeGuard&) = delete;

private:
    std::function<void()> m_onExit;
};

/**
 * @brief RAII wrapper initializing and clearing a Win32 `PROPVARIANT`.
 * @ingroup internal_windows
 */
class ScopedPropVariant
{
public:
    /** @brief Calls `PropVariantInit()`. */
    ScopedPropVariant()
    {
        PropVariantInit(&m_var);
    }

    /** @brief Calls `PropVariantClear()`. */
    ~ScopedPropVariant()
    {
        (void)PropVariantClear(&m_var);
    }

    ScopedPropVariant(const ScopedPropVariant&) = delete;
    ScopedPropVariant& operator=(const ScopedPropVariant&) = delete;

    /** @brief Returns a pointer to the underlying `PROPVARIANT` for COM out-parameters. */
    PROPVARIANT* ptr() { return &m_var; }

    /** @brief Returns a const reference to the underlying `PROPVARIANT`. */
    const PROPVARIANT& get() const { return m_var; }

private:
    PROPVARIANT m_var;
};

/**
 * @brief RAII wrapper closing a Win32 `HANDLE` via `CloseHandle()`.
 * @ingroup internal_windows
 */
class ScopedHandle
{
public:
    /** @brief Takes ownership of @p handle. */
    explicit ScopedHandle(HANDLE handle)
      : m_handle(handle)
    {
    }

    /** @brief Closes the handle if non-null and not `INVALID_HANDLE_VALUE`. */
    ~ScopedHandle()
    {
        if (m_handle != nullptr && m_handle != INVALID_HANDLE_VALUE)
        {
            CloseHandle(m_handle);
        }
    }

    ScopedHandle(const ScopedHandle&) = delete;
    ScopedHandle& operator=(const ScopedHandle&) = delete;

    /** @brief Returns the underlying Win32 handle. */
    HANDLE get() const { return m_handle; }

    /** @brief Returns true if the handle is valid. */
    explicit operator bool() const { return m_handle != nullptr && m_handle != INVALID_HANDLE_VALUE; }

private:
    HANDLE m_handle = nullptr;
};

/**
 * @brief Win32 / WASAPI encoding and enum translation helpers.
 * @ingroup internal_windows
 */
namespace win
{

/** @brief Converts a UTF-16 `std::wstring` to a UTF-8 `std::string`. */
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

/** @brief Maps a WASAPI `AudioSessionState` value to `vmx::AudioSession::State`. */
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

/** @brief Maps a Windows `DEVICE_STATE_*` bitmask value to `vmx::AudioDevice::State`. */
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
