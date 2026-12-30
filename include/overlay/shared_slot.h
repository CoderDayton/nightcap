#ifndef NIGHTCAP_OVERLAY_SHARED_SLOT_H_
#define NIGHTCAP_OVERLAY_SHARED_SLOT_H_

#include <memory>
#include <mutex>
#include <utility>

namespace nightcap::overlay {

// A shared pointer that one thread replaces while others take it.
template <typename T>
class SharedSlot {
 public:
  std::shared_ptr<T> load() const {
    const std::lock_guard<std::mutex> guard(lock_);
    return held_;
  }
  void store(std::shared_ptr<T> next) {
    {
      const std::lock_guard<std::mutex> guard(lock_);
      held_.swap(next);
    }
    // What it held before is freed here, outside the lock.
  }

 private:
  mutable std::mutex lock_;
  std::shared_ptr<T> held_;
};

}  // namespace nightcap::overlay

#endif  // NIGHTCAP_OVERLAY_SHARED_SLOT_H_
