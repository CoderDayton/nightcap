#include "overlay/input/feed.h"

#include <cstring>
#include <cmath>
#include <optional>

#include "overlay/shared_slot.h"

namespace nightcap::overlay {
namespace {

constexpr std::uint32_t kRightShiftCode = 229;
constexpr std::uint32_t kRightCtrlCode = 228;

constexpr std::uint32_t Bit(Key key) {
  return 1U << static_cast<unsigned>(key);
}

// The right-hand Shift and Ctrl have bits of their own, so letting one go keeps
// the other lit.
constexpr std::uint32_t kRightShift = 1U << kKeyCount;
constexpr std::uint32_t kRightCtrl = kRightShift << 1;
constexpr std::uint32_t kButtons =
    Bit(Key::kLeftButton) | Bit(Key::kMiddleButton) | Bit(Key::kRightButton);

// Mouse travel that means a hand is on it, not that the desk was bumped.
constexpr float kRealTravel = 60.0F;
// Bumps further apart than this don't add up.
constexpr std::chrono::milliseconds kStillFor{500};

std::uint32_t Joined(std::uint32_t bits) {
  if ((bits & kRightShift) != 0) bits |= Bit(Key::kShift);
  if ((bits & kRightCtrl) != 0) bits |= Bit(Key::kCtrl);
  return bits & (kRightShift - 1);
}

SharedSlot<Feed>& Slot() {
  static auto* slot = new SharedSlot<Feed>();
  return *slot;
}

void Add(std::atomic<float>& sum, float more) {
  float had = sum.load(std::memory_order_relaxed);
  while (!sum.compare_exchange_weak(had, had + more,
                                    std::memory_order_relaxed)) {
  }
}

}  // namespace

void SetFeed(std::shared_ptr<Feed> feed) { Slot().store(std::move(feed)); }

std::shared_ptr<Feed> CurrentFeed() { return Slot().load(); }

void Feed::Watch(bool presses, bool movement, Device device, bool editing) {
  moving_.store(presses && movement, std::memory_order_relaxed);
  editing_.store(editing, std::memory_order_relaxed);
  const bool switched =
      device_.exchange(device, std::memory_order_relaxed) != device;
  if (watching_.exchange(presses, std::memory_order_relaxed) != presses ||
      switched)
    ReleaseAll();
}

bool Feed::shows_pad() const {
  const Device device = device_.load(std::memory_order_relaxed);
  return device == Device::kController ||
         (device == Device::kAuto && pad_used_.load(std::memory_order_relaxed));
}

bool Feed::MouseBusy() const {
  return editing_.load(std::memory_order_relaxed) && shows_pad();
}

void Feed::Use(bool pad) {
  if (pad_used_.load(std::memory_order_relaxed) == pad) return;
  pad_used_.store(pad, std::memory_order_relaxed);
  if (device_.load(std::memory_order_relaxed) == Device::kAuto) relabel_();
}

void Feed::Down(std::uint32_t bit) {
  if ((held_.fetch_or(bit, std::memory_order_relaxed) & bit) != 0) return;
  tapped_.fetch_or(bit, std::memory_order_relaxed);
  stir_();
}

void Feed::Up(std::uint32_t bit) {
  if ((held_.fetch_and(~bit, std::memory_order_relaxed) & bit) != 0) stir_();
}

void Feed::Press(std::uint32_t scancode, bool down, bool typing) {
  if (down && typing) {
    Up(~kButtons);
    return;
  }
  const std::optional<Key> key = KeyOf(scancode);
  if (!key) return;
  if (down) Use(false);
  if (!watching()) return;
  const std::uint32_t bit = scancode == kRightShiftCode  ? kRightShift
                            : scancode == kRightCtrlCode ? kRightCtrl
                                                         : Bit(*key);
  down ? Down(bit) : Up(bit);
}

void Feed::Click(std::uint8_t button, bool down) {
  if (button < 1 || button > 3 || (down && MouseBusy())) return;
  if (down) Use(false);
  if (!watching()) return;
  const std::uint32_t bit = Bit(Key::kLeftButton) << (button - 1);
  down ? Down(bit) : Up(bit);
}

void Feed::Scroll() {
  if (MouseBusy()) return;
  Use(false);
  if (!watching()) return;
  tapped_.fetch_or(Bit(Key::kMiddleButton), std::memory_order_relaxed);
  stir_();
}

void Feed::Move(float x, float y) {
  if (pad_used_.load(std::memory_order_relaxed) && !MouseBusy()) {
    const auto now = std::chrono::steady_clock::now();
    if (now - moved_at_ > kStillFor) travel_ = 0.0F;
    moved_at_ = now;
    travel_ += std::hypot(x, y);
    if (travel_ > kRealTravel) Use(false);
  }
  if (!moving_.load(std::memory_order_relaxed) || (x == 0.0F && y == 0.0F))
    return;
  Add(x_, x);
  Add(y_, y);
  stir_();
}

void Feed::ReleaseAll() {
  tapped_.store(0, std::memory_order_relaxed);
  held_.store(0, std::memory_order_relaxed);
  pad_tapped_.store(0, std::memory_order_relaxed);
  pad_held_.store(0, std::memory_order_relaxed);
  sticks_.store(0, std::memory_order_relaxed);
  stir_();
}

void Feed::Pad(const PadState& now, bool used) {
  travel_ = 0.0F;
  if (used) Use(true);
  if (!watching()) return;
  std::uint64_t sticks = 0;
  static_assert(sizeof(sticks) == sizeof(now.sticks));
  std::memcpy(&sticks, now.sticks.data(), sizeof(sticks));
  const std::uint32_t before =
      pad_held_.exchange(now.held, std::memory_order_relaxed);
  const bool moved =
      sticks_.exchange(sticks, std::memory_order_relaxed) != sticks;
  if ((before == now.held && !moved) || !shows_pad()) return;
  pad_tapped_.fetch_or(now.held & ~before, std::memory_order_relaxed);
  stir_();
}

void Feed::Kind(PadKind kind) {
  if (SetPadKind(kind)) relabel_();
}

void Feed::Relabel(const Letters& letters) {
  if (SetLetters(letters)) relabel_();
}

Feed::Taken Feed::Take() {
  return {Joined(held_.load(std::memory_order_relaxed)),
          Joined(tapped_.exchange(0, std::memory_order_relaxed)),
          x_.exchange(0.0F, std::memory_order_relaxed),
          y_.exchange(0.0F, std::memory_order_relaxed)};
}

Feed::TakenPad Feed::TakePad() {
  TakenPad taken;
  const std::uint64_t sticks = sticks_.load(std::memory_order_relaxed);
  std::memcpy(taken.now.sticks.data(), &sticks, sizeof(sticks));
  taken.now.held = pad_held_.load(std::memory_order_relaxed);
  taken.tapped = pad_tapped_.exchange(0, std::memory_order_relaxed);
  return taken;
}

}  // namespace nightcap::overlay
