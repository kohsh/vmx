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

class PeriodicWorkThread
{
public:
    // Period of 0 pauses the loop until changed or stopped
    PeriodicWorkThread(std::function<void(void)> periodicFunction, std::chrono::milliseconds period)
      : m_periodicFunction(std::move(periodicFunction)),
        m_period(period),
        m_thread(&PeriodicWorkThread::threadFunc, this)
    {
    }

    ~PeriodicWorkThread()
    {
        stop();
    }

    PeriodicWorkThread(const PeriodicWorkThread&) = delete;
    PeriodicWorkThread& operator=(const PeriodicWorkThread&) = delete;

    void changePeriod(std::chrono::milliseconds period)
    {
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_period = period;
            m_bPeriodUpdated = true;
        }
        m_cv.notify_all();
    }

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
