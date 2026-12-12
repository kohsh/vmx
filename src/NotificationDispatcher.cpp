/* ==== Application Includes =============================================== */
#include "NotificationDispatcher.h"
#include <vmx/Log.h>

/* ==== Standard Library Includes ========================================== */
#include <exception>
#include <utility>

namespace vmx
{

namespace
{
/// Set on a dispatcher's worker thread when one of its tasks destroyed the
/// dispatcher: run() then returns without touching the freed object.
thread_local bool t_bDispatcherDestroyed = false;
} // namespace

std::shared_ptr<NotificationDispatcher>
NotificationDispatcher::acquire()
{
    static std::mutex s_mutex;
    static std::weak_ptr<NotificationDispatcher> s_instance;

    std::lock_guard<std::mutex> lock(s_mutex);
    auto dispatcher = s_instance.lock();
    if (!dispatcher)
    {
        dispatcher = std::shared_ptr<NotificationDispatcher>(new NotificationDispatcher());
        s_instance = dispatcher;
    }
    return dispatcher;
}

NotificationDispatcher::NotificationDispatcher()
  : m_thread(&NotificationDispatcher::run, this)
{
}

NotificationDispatcher::~NotificationDispatcher()
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_bStopping = true;
    }
    m_cv.notify_one();

    if (m_thread.joinable())
    {
        if (std::this_thread::get_id() != m_thread.get_id())
        {
            m_thread.join();
        }
        else
        {
            logMessage(LogLevel::Info, "NotificationDispatcher",
                "Destroyed from within dispatcher thread; detaching worker thread instead of joining");
            t_bDispatcherDestroyed = true;
            m_thread.detach();
        }
    }
}

void
NotificationDispatcher::enqueue(std::function<void()> task)
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_bStopping)
        {
            logMessage(LogLevel::Info, "NotificationDispatcher",
                "Dropping queued notification task because dispatcher is stopping");
            return;
        }
        m_queue.push(std::move(task));
    }
    m_cv.notify_one();
}

void
NotificationDispatcher::run()
{
    while (true)
    {
        std::function<void()> task;
        {
            std::unique_lock<std::mutex> lock(m_mutex);
            m_cv.wait(lock, [this] { return m_bStopping || !m_queue.empty(); });
            if (m_bStopping)
            {
                return;
            }
            task = std::move(m_queue.front());
            m_queue.pop();
        }
        try
        {
            task();
        }
        catch (const std::exception &e)
        {
            logMessage(LogLevel::Error, "NotificationDispatcher", std::string("Uncaught exception in queued task: ") + e.what());
        }
        catch (...)
        {
            logMessage(LogLevel::Error, "NotificationDispatcher", "Unknown exception in queued task");
        }

        // The task, or what it captured, may have released the last owner of
        // this dispatcher; then `this` is gone and the loop must not go on.
        task = nullptr;
        if (t_bDispatcherDestroyed)
        {
            return;
        }
    }
}

} // namespace vmx
