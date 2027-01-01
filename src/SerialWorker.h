/**
 * @file SerialWorker.h
 * @brief A private worker thread that runs queued tasks one at a time, in order.
 * @ingroup internal_core
 */

#pragma once

/* ==== Application Includes =============================================== */
#include <vmx/Log.h>

/* ==== Standard Library Includes ========================================== */
#include <condition_variable>
#include <deque>
#include <exception>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <utility>

namespace vmx
{

/**
 * @brief One thread of its own that runs queued tasks in FIFO order.
 * @ingroup internal_core
 *
 * For work that must not run on the thread that asks for it: an operating system's
 * notification callback that may only queue work and return (Windows' `IMMNotificationClient`,
 * whose thread must not block: releasing an endpoint's audio objects there waits for the
 * callback itself to end). Unlike `NotificationDispatcher`, which all objects share for
 * observer callbacks, each owner has its own, so slow platform work doesn't hold up
 * observers.
 *
 * A task's exception is caught and logged, and the worker goes on with the next task.
 */
class SerialWorker
{
public:
    /** @brief Wraps the worker thread's loop: runs @c loop() inside whatever the thread needs. */
    using ThreadScope = std::function<void(const std::function<void()> &loop)>;

    /**
     * @brief Starts the worker thread.
     *
     * @param name  Names the worker in log messages.
     * @param scope Runs the thread's loop; gives the thread what its tasks need for as long as
     *              it runs (COM on Windows). The default runs the loop as it is.
     */
    explicit SerialWorker(std::string name, ThreadScope scope = {})
      : m_name(std::move(name)),
        m_scope(std::move(scope)),
        m_thread(&SerialWorker::threadFunc, this)
    {
    }

    /** @brief Stops the worker (see stop()). */
    ~SerialWorker()
    {
        stop();
    }

    SerialWorker(const SerialWorker&) = delete;
    SerialWorker& operator=(const SerialWorker&) = delete;

    /**
     * @brief Queues @p task and returns without waiting for it.
     *
     * After stop(), the task is dropped.
     */
    void enqueue(std::function<void()> task)
    {
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            if (m_bStop)
            {
                return;
            }
            m_queue.push_back(std::move(task));
        }
        m_cv.notify_one();
    }

    /**
     * @brief Drops the tasks not yet started, waits for the running one, and joins the thread.
     *
     * Idempotent. Call it before destroying what the tasks use. Not from a task.
     */
    void stop()
    {
        std::deque<std::function<void()>> dropped;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_bStop = true;
            dropped.swap(m_queue);
        }
        m_cv.notify_all();
        if (m_thread.joinable())
        {
            m_thread.join();
        }
        // The dropped tasks' captures are destroyed here, on the stopping thread.
    }

    /**
     * @brief Waits until every task queued before this call has run.
     *
     * For tests, and for an owner that must see the queued work done. Returns at once after
     * stop(). Not from a task.
     */
    void drain()
    {
        std::unique_lock<std::mutex> lock(m_mutex);
        const unsigned long long target = queuedSoFar();
        m_idle.wait(lock, [&] { return m_bStop || m_finished >= target; });
    }

private:
    unsigned long long queuedSoFar() const
    {
        return m_finished + m_queue.size() + (m_bRunning ? 1U : 0U);
    }

    void threadFunc()
    {
        const std::function<void()> loop = [this] { runLoop(); };
        try
        {
            if (m_scope)
            {
                m_scope(loop);
            }
            else
            {
                loop();
            }
        }
        catch (const std::exception &e)
        {
            logMessage(LogLevel::Info, m_name, std::string("Worker thread scope failed: ") + e.what());
        }
        catch (...)
        {
            logMessage(LogLevel::Info, m_name, "Worker thread scope failed with unknown exception");
        }
        std::lock_guard<std::mutex> lock(m_mutex);
        m_bStop = true;
        m_idle.notify_all();
    }

    void runLoop()
    {
        std::unique_lock<std::mutex> lock(m_mutex);
        while (true)
        {
            m_cv.wait(lock, [this] { return m_bStop || !m_queue.empty(); });
            if (m_bStop)
            {
                return;
            }
            auto task = std::move(m_queue.front());
            m_queue.pop_front();
            m_bRunning = true;
            lock.unlock();
            try
            {
                task();
            }
            catch (const std::exception &e)
            {
                logMessage(LogLevel::Info, m_name, std::string("Queued task failed: ") + e.what());
            }
            catch (...)
            {
                logMessage(LogLevel::Info, m_name, "Queued task failed with unknown exception");
            }
            task = nullptr; // Its captures go here, on the worker thread, not under the lock.
            lock.lock();
            m_bRunning = false;
            ++m_finished;
            m_idle.notify_all();
        }
    }

    const std::string m_name;
    const ThreadScope m_scope;
    std::mutex m_mutex;
    std::condition_variable m_cv;
    std::condition_variable m_idle;
    std::deque<std::function<void()>> m_queue;
    unsigned long long m_finished = 0U;
    bool m_bRunning = false;
    bool m_bStop = false;
    std::thread m_thread;
};

} // namespace vmx
