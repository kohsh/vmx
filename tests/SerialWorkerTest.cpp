#include "SerialWorker.h"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <future>
#include <stdexcept>
#include <thread>
#include <vector>

using namespace std::chrono_literals;

TEST(SerialWorkerTest, RunsTasksOnItsOwnThreadInOrder)
{
    vmx::SerialWorker worker("test");
    std::vector<int> order;
    std::thread::id taskThread;
    for (int i = 0; i < 5; ++i)
    {
        worker.enqueue([&order, &taskThread, i] {
            order.push_back(i);
            taskThread = std::this_thread::get_id();
        });
    }
    worker.drain();
    EXPECT_EQ(order, (std::vector<int>{0, 1, 2, 3, 4}));
    EXPECT_NE(taskThread, std::this_thread::get_id());
}

// The shape of the Windows deadlock: the task needs something the thread that queued it holds
// until enqueue() returns. enqueue() must not wait for the task.
TEST(SerialWorkerTest, EnqueueReturnsBeforeTheTaskRuns)
{
    vmx::SerialWorker worker("test");
    std::promise<void> posted;
    std::shared_future<void> postedFuture = posted.get_future().share();
    std::atomic<bool> bRan{false};
    worker.enqueue([postedFuture, &bRan] {
        postedFuture.wait();
        bRan = true;
    });
    posted.set_value(); // Reached only because enqueue() returned.
    worker.drain();
    EXPECT_TRUE(bRan.load());
}

TEST(SerialWorkerTest, ATaskThatThrowsDoesNotStopTheWorker)
{
    vmx::SerialWorker worker("test");
    std::atomic<bool> bRan{false};
    worker.enqueue([] { throw std::runtime_error("boom"); });
    worker.enqueue([&bRan] { bRan = true; });
    worker.drain();
    EXPECT_TRUE(bRan.load());
}

TEST(SerialWorkerTest, TheScopeWrapsTheLoopOnTheWorkerThread)
{
    std::atomic<int> scopes{0};
    std::thread::id scopeThread;
    std::thread::id taskThread;
    {
        vmx::SerialWorker worker("test", [&](const std::function<void()> &loop) {
            ++scopes;
            scopeThread = std::this_thread::get_id();
            loop();
        });
        worker.enqueue([&taskThread] { taskThread = std::this_thread::get_id(); });
        worker.drain();
    }
    EXPECT_EQ(scopes.load(), 1);
    EXPECT_EQ(scopeThread, taskThread);
}

TEST(SerialWorkerTest, StopWaitsForTheRunningTaskAndDropsTheRest)
{
    vmx::SerialWorker worker("test");
    std::promise<void> started;
    std::promise<void> release;
    std::shared_future<void> releaseFuture = release.get_future().share();
    std::atomic<bool> bFirstFinished{false};
    std::atomic<bool> bSecondRan{false};
    worker.enqueue([&started, releaseFuture, &bFirstFinished] {
        started.set_value();
        releaseFuture.wait();
        bFirstFinished = true;
    });
    worker.enqueue([&bSecondRan] { bSecondRan = true; });
    started.get_future().wait();

    auto stopping = std::async(std::launch::async, [&worker] { worker.stop(); });
    EXPECT_EQ(stopping.wait_for(50ms), std::future_status::timeout) << "stop() waits for the running task";
    release.set_value();
    stopping.get();

    EXPECT_TRUE(bFirstFinished.load());
    EXPECT_FALSE(bSecondRan.load());
    worker.enqueue([&bSecondRan] { bSecondRan = true; }); // Dropped after stop().
    worker.drain();                                      // Returns at once after stop().
    EXPECT_FALSE(bSecondRan.load());
}

TEST(SerialWorkerTest, ATaskThatThrowsSomethingElseDoesNotStopTheWorker)
{
    vmx::SerialWorker worker("test");
    std::atomic<bool> bRan{false};
    worker.enqueue([] { throw 42; });
    worker.enqueue([&bRan] { bRan = true; });
    worker.drain();
    EXPECT_TRUE(bRan.load());
}

// On Windows the scope sets up COM. If that fails, no task runs, and nobody may wait for one.
TEST(SerialWorkerTest, AScopeThatThrowsEndsTheWorkerAndNobodyWaits)
{
    for (const bool bStandard : {true, false})
    {
        std::atomic<bool> bRan{false};
        vmx::SerialWorker worker("test", [bStandard](const std::function<void()> &) {
            if (bStandard)
            {
                throw std::runtime_error("no COM");
            }
            throw 42;
        });
        worker.enqueue([&bRan] { bRan = true; });
        worker.drain();
        EXPECT_FALSE(bRan.load());
    }
}
