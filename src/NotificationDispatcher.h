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

class NotificationDispatcher
{
public:
    static std::shared_ptr<NotificationDispatcher> acquire();

    ~NotificationDispatcher();
    NotificationDispatcher(const NotificationDispatcher&) = delete;
    NotificationDispatcher& operator=(const NotificationDispatcher&) = delete;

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
