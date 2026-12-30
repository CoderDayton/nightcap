#ifndef NIGHTCAP_OVERLAY_INPUT_FEED_H_
#define NIGHTCAP_OVERLAY_INPUT_FEED_H_

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <utility>

#include "overlay/input/keys.h"

namespace nightcap::overlay {

// What the player presses, from the input thread to the frame that shows it.
// Nothing here locks or allocates.
class Feed {
 public:
  Feed(std::function<void()> stir, std::function<void()> relabel)
      : stir_(std::move(stir)), relabel_(std::move(relabel)) {}

  // Unwatched parts are dropped. `movement` is apart because a mouse can report
  // 8000 times a second.
  void Watch(bool presses, bool movement);
  bool watching() const { return watching_.load(std::memory_order_relaxed); }

  // `typing` lets every key go, so no message shows up in a recording.
  void Press(std::uint32_t scancode, bool down, bool typing);
  void Click(std::uint8_t button, bool down);  // 1 left, 2 middle, 3 right
  void Scroll();
  void Move(float x, float y);
  void ReleaseAll();
  void Relabel(const Letters& letters);

  struct Taken {
    std::uint32_t held = 0;  // a bit per Key
    std::uint32_t tapped = 0;
    float x = 0.0F;
    float y = 0.0F;
  };
  Taken Take();

 private:
  void Down(std::uint32_t bit);
  void Up(std::uint32_t bit);

  std::function<void()> stir_;
  std::function<void()> relabel_;
  std::atomic<bool> watching_{false};
  std::atomic<bool> moving_{false};
  std::atomic<std::uint32_t> held_{0};
  std::atomic<std::uint32_t> tapped_{0};
  std::atomic<float> x_{0.0F};
  std::atomic<float> y_{0.0F};
};

void SetFeed(std::shared_ptr<Feed> feed);
std::shared_ptr<Feed> CurrentFeed();

}  // namespace nightcap::overlay

#endif  // NIGHTCAP_OVERLAY_INPUT_FEED_H_
