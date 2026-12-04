/**
 * @file PeriodicWorkThread.h
 * @brief Lightweight background thread for steady-clock periodic polling (e.g. peak metering).
 * @ingroup internal_core
 */

#pragma once

/* ==== Standard Library Includes ========================================== */
#include <chrono>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <thread>
#include <utility>

namespace vmx
{

/**
 * @brief Dedicated worker thread that invokes a callback at a configurable interval.
 * @ingroup internal_core
 *
 * Passing a period of `0ms` pauses the worker on its condition variable without busy-waiting
 * until `changePeriod()` sets a non-zero interval or `stop()` is called.
 */
class PeriodicWorkThread
{
public:
    /**
     * @brief Starts the worker thread with an initial polling period.
     *
     * @param periodicFunction Callback invoked on each tick (outside internal locks).
     * @param period           Initial interval between invocations; `0ms` starts paused.
     */
    PeriodicWorkThread(std::function<void(void)> periodicFunction, std::chrono::milliseconds period)
      : m_periodicFunction(std::move(periodicFunction)),
        m_period(period),
        m_thread(&PeriodicWorkThread::threadFunc, this)
    {
    }

    /** @brief Stops and joins the worker thread. */
    ~PeriodicWorkThread()
    {
        stop();
    }

    PeriodicWorkThread(const PeriodicWorkThread&) = delete;
    PeriodicWorkThread& operator=(const PeriodicWorkThread&) = delete;

    /**
     * @brief Updates the polling period and immediately wakes the worker thread.
     *
     * @param period New polling interval, or `0ms` to pause execution.
     */
    void changePeriod(std::chrono::milliseconds period)
    {
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_period = period;
            m_bPeriodUpdated = true;
        }
        m_cv.notify_all();
    }

    /**
     * @brief Requests worker termination and joins the thread if joinable.
     *
     * Idempotent; safe to call explicitly prior to destroying resources captured by the callback.
     */
    void stop()
    {
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_bStop = true;
        }
        m_cv.notify_all();
        if (m_thread.joinable())
        {
            m_thread.join();
        }
    }

private:
    void threadFunc()
    {
        while (true)
        {
            const auto now = std::chrono::steady_clock::now();
            std::unique_lock<std::mutex> lock(m_mutex);

            if (m_period == std::chrono::milliseconds(0))
            {
                m_cv.wait(lock, [this] { return m_bStop || m_bPeriodUpdated; });
            }
            else
            {
                m_cv.wait_until(lock, now + m_period, [this] { return m_bStop || m_bPeriodUpdated; });
            }

            m_bPeriodUpdated = false;
            if (m_bStop)
            {
                return;
            }
            if (m_period == std::chrono::milliseconds(0))
            {
                continue;
            }
            lock.unlock();

            m_periodicFunction();
        }
    }

    std::function<void(void)> m_periodicFunction;
    std::chrono::milliseconds m_period{0};
    bool m_bPeriodUpdated = false;
    bool m_bStop = false;
    std::mutex m_mutex;
    std::condition_variable m_cv;
    std::thread m_thread;
};

} // namespace vmx
