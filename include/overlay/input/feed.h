#ifndef NIGHTCAP_OVERLAY_INPUT_FEED_H_
#define NIGHTCAP_OVERLAY_INPUT_FEED_H_

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <utility>

#include "overlay/input/keys.h"
#include "overlay/input/pad_input.h"

namespace nightcap::overlay {

// What the overlay shows. Automatic is whichever the player used last.
enum class Device : std::uint8_t { kAuto, kKeys, kController };

// Which controller is drawn. Automatic is the one in use.
enum class Controller : std::uint8_t { kAuto, kXbox, kPlayStation };

// What the player presses, from the input thread to the frame that shows it.
// Nothing here locks or allocates.
class Feed {
 public:
  Feed(std::function<void()> stir, std::function<void()> relabel)
      : stir_(std::move(stir)), relabel_(std::move(relabel)) {}

  // Unwatched parts are dropped. `movement` is apart because a mouse can report
  // 8000 times a second. While `editing` the mouse is busy with the overlays,
  // so it doesn't take a controller's place.
  void Watch(bool presses, bool movement, Device device = Device::kAuto,
             bool editing = false);
  bool watching() const { return watching_.load(std::memory_order_relaxed); }
  // Followed even while unwatched, so a game starts with the right one.
  bool shows_pad() const;

  // `typing` lets every key go, so no message shows up in a recording.
  void Press(std::uint32_t scancode, bool down, bool typing);
  void Click(std::uint8_t button, bool down);  // 1 left, 2 middle, 3 right
  void Scroll();
  void Move(float x, float y);
  void ReleaseAll();
  void Relabel(const Letters& letters);
  // `used` is a button or a real push, not a stick drifting.
  void Pad(const PadState& now, bool used);
  void Kind(PadKind kind);

  struct Taken {
    std::uint32_t held = 0;  // a bit per Key
    std::uint32_t tapped = 0;
    float x = 0.0F;
    float y = 0.0F;
  };
  Taken Take();

  struct TakenPad {
    PadState now;
    std::uint32_t tapped = 0;
  };
  TakenPad TakePad();

 private:
  void Use(bool pad);
  bool MouseBusy() const;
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
  std::atomic<Device> device_{Device::kAuto};
  std::atomic<bool> editing_{false};
  std::atomic<bool> pad_used_{false};
  std::atomic<std::uint32_t> pad_held_{0};
  std::atomic<std::uint32_t> pad_tapped_{0};
  std::atomic<std::uint64_t> sticks_{0};
  // The mouse's since the controller was used; the input thread's.
  float travel_ = 0.0F;
  std::chrono::steady_clock::time_point moved_at_{};
};

void SetFeed(std::shared_ptr<Feed> feed);
std::shared_ptr<Feed> CurrentFeed();

}  // namespace nightcap::overlay

#endif  // NIGHTCAP_OVERLAY_INPUT_FEED_H_
