#include "TestHelpers.h"

#include <mutex>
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
