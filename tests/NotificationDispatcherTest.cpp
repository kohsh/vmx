#include "TestHelpers.h"

#include <atomic>
#include <chrono>
#include <future>
#include <mutex>
#include <thread>
#include <stdexcept>
#include <vector>

using vmx::NotificationDispatcher;
using vmx::test::flushDispatcher;

TEST(NotificationDispatcherTest, ExecutesTasksInFifoOrder)
{
    auto dispatcher = NotificationDispatcher::acquire();
    std::vector<int> order;
    std::mutex orderMutex;

    for (int i = 0; i < 10; ++i)
    {
        dispatcher->enqueue([&, i]()
        {
            std::lock_guard<std::mutex> lock(orderMutex);
            order.push_back(i);
        });
    }

    flushDispatcher();

    std::lock_guard<std::mutex> lock(orderMutex);
    EXPECT_THAT(order, ::testing::ElementsAre(0, 1, 2, 3, 4, 5, 6, 7, 8, 9));
}

TEST(NotificationDispatcherTest, ContinuesAfterThrowingTask)
{
    auto dispatcher = NotificationDispatcher::acquire();
    std::vector<int> executed;
    std::mutex mutex;

    for (int i = 0; i < 6; ++i)
    {
        dispatcher->enqueue([&, i]()
        {
            {
                std::lock_guard<std::mutex> lock(mutex);
                executed.push_back(i);
            }
            if (i == 2)
            {
                throw std::runtime_error("intentional dispatcher exception");
            }
        });
    }

    flushDispatcher();

    std::lock_guard<std::mutex> lock(mutex);
    EXPECT_THAT(executed, ::testing::ElementsAre(0, 1, 2, 3, 4, 5));
}

TEST(NotificationDispatcherTest, AcquireReturnsSharedInstanceWhileAlive)
{
    auto d1 = NotificationDispatcher::acquire();
    auto d2 = NotificationDispatcher::acquire();
    EXPECT_NE(d1, nullptr);
    EXPECT_EQ(d1.get(), d2.get());
}

TEST(NotificationDispatcherTest, StopsCleanlyWhenATaskReleasesTheLastOwner)
{
    std::promise<void> go;
    std::promise<void> done;
    auto goFuture = go.get_future().share();
    auto doneFuture = done.get_future();
    {
        auto dispatcher = NotificationDispatcher::acquire();
        auto lastOwner = std::make_shared<std::shared_ptr<NotificationDispatcher>>(dispatcher);
        dispatcher->enqueue([lastOwner, goFuture, &done]()
        {
            goFuture.wait();
            lastOwner->reset(); // destroys the dispatcher on its own thread
            done.set_value();
        });
    }
    go.set_value();
    ASSERT_EQ(doneFuture.wait_for(std::chrono::seconds(5)), std::future_status::ready);

    // Give the detached worker time to (wrongly) touch the freed dispatcher;
    // the sanitizer builds report it if it does.
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    auto next = NotificationDispatcher::acquire();
    EXPECT_NE(next, nullptr);
}

TEST(NotificationDispatcherTest, ContinuesAfterATaskThrowsSomethingElse)
{
    const vmx::test::LogCounter failures("Unknown exception in queued task");
    std::atomic<bool> bRan{false};
    auto dispatcher = NotificationDispatcher::acquire();
    dispatcher->enqueue([] { throw 42; });
    dispatcher->enqueue([&bRan] { bRan = true; });
    flushDispatcher();
    EXPECT_TRUE(bRan.load());
    EXPECT_EQ(failures.count(), 1);
}
