#ifndef NIGHTCAP_OVERLAY_INPUT_KEYS_OVERLAY_H_
#define NIGHTCAP_OVERLAY_INPUT_KEYS_OVERLAY_H_

#include <array>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#include <variant>

#include "overlay/input/feed.h"
#include "overlay/input/motion.h"
#include "overlay/input/picture.h"
#include "overlay/slot.h"
#include "overlay/stack.h"

namespace nightcap::overlay {

struct KeysSettings {
  bool on = false;
  KeyStyle style = KeyStyle::kKeycaps;
  KeyPreset preset = KeyPreset::kAction;
  MouseParts mouse = MouseParts::kMovement;
  Device device = Device::kAuto;
  std::optional<PadKind> controller;  // the one in use, unless set
  friend bool operator==(const KeysSettings& a, const KeysSettings& b) {
    return a.on == b.on && a.style == b.style && a.preset == b.preset &&
           a.mouse == b.mouse && a.device == b.device &&
           a.controller == b.controller;
  }
  friend bool operator!=(const KeysSettings& a, const KeysSettings& b) {
    return !(a == b);
  }
};

// The keys and mouse the player presses, or their controller. A thread of its
// own draws the picture, and sleeps until that has to change.
class KeysOverlay {
 public:
  KeysOverlay(std::shared_ptr<Stack> stack, TextDrawer text);
  ~KeysOverlay();
  KeysOverlay(const KeysOverlay&) = delete;
  KeysOverlay& operator=(const KeysOverlay&) = delete;

  // From one thread at a time.
  void Apply(const KeysSettings& settings);
  void SetInGame(bool in_game);

 private:
  void Run();
  // One per device, so switching between them redraws nothing.
  struct Drawn {
    std::optional<std::variant<KeysLook, PadLook>> look;
    ItemLayer layer{Item::kKeys, {}};
  };

  void Refresh(const KeysSettings& settings, bool in_game);
  void Draw(Drawn& drawn, const KeysLook& look);
  void Draw(Drawn& drawn, const PadLook& look);
  void Wake();
  void Stop();

  std::shared_ptr<Stack> stack_;
  TextDrawer text_;
  std::shared_ptr<Feed> feed_;
  std::shared_ptr<KeysPose> pose_ = std::make_shared<KeysPose>();
  std::unique_ptr<Stack::Attachment> attachment_;

  // Never held while calling the stack, which calls Wake with its own lock
  // held.
  std::mutex lock_;
  std::condition_variable changed_;
  KeysSettings settings_;
  bool in_game_ = false;
  bool woken_ = false;
  bool stopping_ = false;
  std::thread worker_;

  // Only the worker's.
  std::array<Drawn, 2> drawn_;  // the keys, then the controller
  Slot slot_;
  std::uint64_t last_id_ = 0;
};

}  // namespace nightcap::overlay

#endif  // NIGHTCAP_OVERLAY_INPUT_KEYS_OVERLAY_H_
