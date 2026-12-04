/**
 * @file NotificationDispatcher.h
 * @brief Shared single-worker FIFO dispatch queue for observer notifications.
 * @ingroup internal_core
 */

#pragma once

/* ==== Standard Library Includes ========================================== */
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <queue>
#include <thread>

namespace vmx
{

/**
 * @brief Process-wide FIFO worker thread used to deliver observer callbacks asynchronously.
 * @ingroup internal_core
 *
 * `VolumeMixer`, `AudioDevice`, and `AudioSession` instances share a single dispatcher
 * via `acquire()`, guaranteeing strict FIFO ordering across related lifecycle and property
 * notifications without holding object locks during user callbacks.
 *
 * Uncaught exceptions thrown by queued tasks are caught and reported through
 * `vmx::logMessage()` so one misbehaving callback cannot stall or terminate the worker.
 *
 * @see @ref internal_architecture
 * @see @ref testing_and_ci
 */
class NotificationDispatcher
{
public:
    /**
     * @brief Returns the active shared dispatcher, creating it on demand.
     *
     * Held internally via `std::weak_ptr`, so the worker thread shuts down automatically
     * once the last owning `VolumeMixer`, `AudioDevice`, or `AudioSession` is destroyed.
     */
    static std::shared_ptr<NotificationDispatcher> acquire();

    /**
     * @brief Signals the worker to stop and joins it (or detaches if destroyed on its own thread).
     */
    ~NotificationDispatcher();
    NotificationDispatcher(const NotificationDispatcher&) = delete;
    NotificationDispatcher& operator=(const NotificationDispatcher&) = delete;

    /**
     * @brief Enqueues a task for asynchronous FIFO execution on the worker thread.
     *
     * Tasks enqueued after shutdown begins are dropped and logged at `LogLevel::Info`.
     *
     * @param task Callable to invoke on the dispatcher thread.
     */
    void enqueue(std::function<void()> task);

private:
    NotificationDispatcher();
    void run();

    std::mutex m_mutex;
    std::condition_variable m_cv;
    std::queue<std::function<void()>> m_queue;
    bool m_bStopping = false;
    std::thread m_thread;
};

} // namespace vmx
