#include "mocktail/graphics/deferred_teardown.h"

#include <utility>

namespace mocktail::graphics {

DeferredTeardown::~DeferredTeardown() {
  std::thread worker;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    stopping_ = true;
    worker = std::move(worker_);
  }
  ready_.notify_all();
  if (worker.joinable()) {
    worker.join();
  }
  std::unique_lock<std::mutex> lock(mutex_);
  idle_.wait(lock, [this] { return concurrent_ == 0; });
}

void DeferredTeardown::Post(std::function<void()> work) {
  std::lock_guard<std::mutex> lock(mutex_);
  queue_.push_back(std::move(work));
  if (!worker_.joinable()) {
    worker_ = std::thread([this] { Run(); });
  }
  ready_.notify_one();
}

void DeferredTeardown::PostConcurrent(std::function<void()> work) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (concurrent_ >= kMaxConcurrent) {
    queue_.push_back(std::move(work));
    if (!worker_.joinable()) {
      worker_ = std::thread([this] { Run(); });
    }
    ready_.notify_one();
    return;
  }
  ++concurrent_;
  std::thread([this, work = std::move(work)] {
    work();
    std::lock_guard<std::mutex> done(mutex_);
    --concurrent_;
    // Notified under the lock so the destructor cannot free them first.
    ready_.notify_all();
    idle_.notify_all();
  }).detach();
}

bool DeferredTeardown::Busy() {
  std::lock_guard<std::mutex> lock(mutex_);
  return !IdleLocked();
}

void DeferredTeardown::Drain() {
  std::unique_lock<std::mutex> lock(mutex_);
  idle_.wait(lock, [this] { return IdleLocked(); });
}

bool DeferredTeardown::WaitIdleFor(std::chrono::milliseconds timeout) {
  std::unique_lock<std::mutex> lock(mutex_);
  return idle_.wait_for(lock, timeout, [this] { return IdleLocked(); });
}

void DeferredTeardown::Run() {
  std::unique_lock<std::mutex> lock(mutex_);
  for (;;) {
    // Queued work waits for earlier concurrent work, so a device is never
    // destroyed while one of its swapchains still is.
    ready_.wait(lock, [this] {
      return (stopping_ && queue_.empty()) ||
             (!queue_.empty() && concurrent_ == 0);
    });
    if (queue_.empty()) {
      return;
    }
    std::function<void()> work = std::move(queue_.front());
    queue_.pop_front();
    running_ = true;
    lock.unlock();
    work();
    lock.lock();
    running_ = false;
    if (IdleLocked()) {
      idle_.notify_all();
    }
  }
}

}
