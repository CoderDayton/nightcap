#include "mocktail/graphics/deferred_teardown.h"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <future>
#include <mutex>
#include <thread>
#include <vector>

namespace mocktail::graphics {
namespace {

TEST(DeferredTeardownTest, PostReturnsBeforeSlowWorkFinishes) {
  DeferredTeardown teardown;
  std::promise<void> release;
  std::shared_future<void> released = release.get_future().share();
  std::atomic<bool> finished{false};

  const auto started = std::chrono::steady_clock::now();
  teardown.Post([released, &finished] {
    released.wait();
    finished = true;
  });
  EXPECT_LT(std::chrono::steady_clock::now() - started,
            std::chrono::milliseconds(100));
  EXPECT_TRUE(teardown.Busy());
  EXPECT_FALSE(finished);

  release.set_value();
  teardown.Drain();
  EXPECT_TRUE(finished);
  EXPECT_FALSE(teardown.Busy());
}

TEST(DeferredTeardownTest, RunsWorkInPostOrderOffTheCallingThread) {
  DeferredTeardown teardown;
  std::mutex mutex;
  std::vector<int> order;
  std::vector<std::thread::id> threads;
  for (int index = 0; index < 4; ++index) {
    teardown.Post([index, &mutex, &order, &threads] {
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
      std::lock_guard<std::mutex> lock(mutex);
      order.push_back(index);
      threads.push_back(std::this_thread::get_id());
    });
  }
  teardown.Drain();
  EXPECT_EQ(order, (std::vector<int>{0, 1, 2, 3}));
  for (const std::thread::id id : threads) {
    EXPECT_NE(id, std::this_thread::get_id());
  }
}

TEST(DeferredTeardownTest, DestructorFinishesQueuedWork) {
  std::atomic<int> ran{0};
  {
    DeferredTeardown teardown;
    for (int index = 0; index < 3; ++index) {
      teardown.Post([&ran] {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        ++ran;
      });
    }
  }
  EXPECT_EQ(ran, 3);
}

TEST(DeferredTeardownTest, IdleWithoutWork) {
  DeferredTeardown teardown;
  EXPECT_FALSE(teardown.Busy());
  teardown.Drain();
  EXPECT_TRUE(teardown.WaitIdleFor(std::chrono::milliseconds(0)));
}

TEST(DeferredTeardownTest, WaitIdleForGivesUpOnSlowWork) {
  DeferredTeardown teardown;
  std::promise<void> release;
  std::shared_future<void> released = release.get_future().share();
  teardown.Post([released] { released.wait(); });

  const auto started = std::chrono::steady_clock::now();
  EXPECT_FALSE(teardown.WaitIdleFor(std::chrono::milliseconds(50)));
  const auto waited = std::chrono::steady_clock::now() - started;
  EXPECT_GE(waited, std::chrono::milliseconds(50));
  EXPECT_LT(waited, std::chrono::milliseconds(1000));

  release.set_value();
  EXPECT_TRUE(teardown.WaitIdleFor(std::chrono::seconds(5)));
}

TEST(DeferredTeardownTest, WaitIdleForReturnsOnceQuickWorkFinishes) {
  DeferredTeardown teardown;
  std::atomic<bool> finished{false};
  teardown.Post([&finished] {
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    finished = true;
  });
  EXPECT_TRUE(teardown.WaitIdleFor(std::chrono::seconds(5)));
  EXPECT_TRUE(finished);
}

// Slow swapchain destroys must overlap, so a wait for the newest one is not
// stuck behind older ones.
TEST(DeferredTeardownTest, ConcurrentWorkOverlaps) {
  DeferredTeardown teardown;
  std::promise<void> release;
  std::shared_future<void> released = release.get_future().share();
  std::atomic<int> started{0};
  for (int index = 0; index < 4; ++index) {
    teardown.PostConcurrent([released, &started] {
      ++started;
      released.wait();
    });
  }
  const auto deadline =
      std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (started < 4 && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  EXPECT_EQ(started, 4);
  EXPECT_TRUE(teardown.Busy());
  EXPECT_FALSE(teardown.WaitIdleFor(std::chrono::milliseconds(20)));

  release.set_value();
  teardown.Drain();
  EXPECT_FALSE(teardown.Busy());
}

// A device destroy posted after its swapchain destroys must run after them.
TEST(DeferredTeardownTest, PostedWorkWaitsForEarlierConcurrentWork) {
  DeferredTeardown teardown;
  std::promise<void> release;
  std::shared_future<void> released = release.get_future().share();
  std::atomic<bool> concurrent_done{false};
  std::atomic<bool> ran_after{false};
  teardown.PostConcurrent([released, &concurrent_done] {
    released.wait();
    concurrent_done = true;
  });
  teardown.Post([&concurrent_done, &ran_after] {
    ran_after = concurrent_done.load();
  });
  std::this_thread::sleep_for(std::chrono::milliseconds(30));
  release.set_value();
  teardown.Drain();
  EXPECT_TRUE(ran_after);
}

TEST(DeferredTeardownTest, ConcurrentWorkBeyondTheCapStillRuns) {
  std::atomic<int> ran{0};
  {
    DeferredTeardown teardown;
    for (int index = 0; index < 20; ++index) {
      teardown.PostConcurrent([&ran] {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        ++ran;
      });
    }
  }
  EXPECT_EQ(ran, 20);
}

}
}
