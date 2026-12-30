#ifndef NIGHTCAP_OVERLAY_EDITOR_H_
#define NIGHTCAP_OVERLAY_EDITOR_H_

#include <array>
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>

#include "overlay/controls.h"
#include "overlay/panels.h"
#include "overlay/stack.h"

namespace nightcap::overlay {

// Mouse buttons are numbered from here, above SDL's last scancode (511).
inline constexpr std::uint32_t kMouseKeys = 512;

struct KeyInput {
  std::uint32_t scancode =
      0;  // as SDL numbers them, or kMouseKeys plus a mouse button; 0 is none
  bool pressed = false;
  bool repeat = false;
  bool modified = false;
  bool typing = false;
  bool shift = false;
  float scale = 1.0F;
  std::uint32_t height = 0;  // of the view, in pixels
};

struct PointerInput {
  enum class Kind : std::uint8_t { kMove, kPress, kRelease, kScroll };
  Kind kind = Kind::kMove;
  bool left = false;
  bool shift = false;
  float x = 0.0F;  // 0 to 1 across the view
  float y = 0.0F;
  float scroll = 0.0F;  // notches, up is positive
};

using KeyNamer = std::function<std::string(std::uint32_t scancode)>;

// Only SetKey may be called off the input thread.
class Editor {
 public:
  Editor(std::shared_ptr<Stack> stack, TextDrawer text, KeyNamer name_key)
      : stack_(std::move(stack)),
        panels_(std::move(text)),
        name_key_(std::move(name_key)) {}
  ~Editor() { Close(); }
  Editor(const Editor&) = delete;
  Editor& operator=(const Editor&) = delete;

  // Before any input reaches it.
  void SetControls(Controls controls) { controls_ = std::move(controls); }
  void SetKey(std::uint32_t scancode) {
    key_.store(scancode, std::memory_order_relaxed);
  }

  std::uint32_t key() const { return key_.load(std::memory_order_relaxed); }

  bool open() const { return attachment_ != nullptr; }
  void Close();

  // True when the game must not see the input.
  bool OnKey(const KeyInput& key);
  bool OnPointer(const PointerInput& pointer);

 private:
  struct Pixel {
    std::int32_t x = 0;
    std::int32_t y = 0;
  };

  struct Drag {
    Item item = Item::kLocation;
    Pixel grab;
    Pixel pointer;
  };

  struct Pull {
    Item item = Item::kLocation;
    float size = 1.0F;
    Rect from;
    Corner fixed = Corner::kTopLeft;
    Pixel start;
    Pixel pointer;
    bool centered = false;  // Shift: the middle stays instead
  };

  struct Slide {
    Item item = Item::kLocation;
    Button slider = Button::kNone;
    Rect card;
  };

  void Open(float scale);
  void Resize(float scale);
  void Publish();
  void PaintToolbar();
  void PaintCard();
  Glow GlowNow() const;
  static std::size_t OptionOf(Button button) {
    return static_cast<std::size_t>(button) -
           static_cast<std::size_t>(Button::kFirstOption);
  }

  bool Busy() const { return drag_ || resize_ || slide_; }
  void Press(Pixel at);
  void Release(Pixel at);
  void Scroll(Pixel at, float notches);
  void Hover(Pixel at);
  void DragTo(Pixel at);
  void ResizeTo(Pixel at);
  void SlideTo(Pixel at);
  void Finish();
  void HoldShift(bool held);

  Button ButtonAt(Pixel at) const;
  std::optional<Item> ItemAt(Pixel at) const;
  // The item whose card is up, which stays while the pointer is on the card.
  std::optional<Item> FocusAt(Pixel at) const;
  std::optional<Corner> GripAt(Item item, Pixel at) const;
  Corner ClosestCorner(Item item, Pixel at) const;
  void ChangeStyle(Item item, const Style& style);
  void Turn(Item item, bool on);
  void Choose(Item item, const Card::Option& option);

  std::shared_ptr<Stack> stack_;
  Panels panels_;
  KeyNamer name_key_;
  Controls controls_;
  std::atomic<std::uint32_t> key_{0};
  std::unique_ptr<Stack::Attachment> attachment_;
  std::uint32_t swallow_ = 0;

  ToolbarLook toolbar_look_;
  Toolbar toolbar_;
  CardLook card_look_;
  Card card_;
  std::shared_ptr<const graphics::OverlayBitmap> grip_;
  std::array<std::shared_ptr<const graphics::OverlayBitmap>, kButtonCount>
      glows_;
  EditLook look_;

  std::optional<Drag> drag_;
  std::optional<Pull> resize_;
  std::optional<Slide> slide_;
  Button hot_ = Button::kNone;
  bool pulls_ = false;
  Button pressed_ = Button::kNone;
  bool shift_ = false;
  bool unsaved_ = false;
  float scroll_ = 0.0F;
};

void SetEditor(std::shared_ptr<Editor> editor);
std::shared_ptr<Editor> CurrentEditor();

}  // namespace nightcap::overlay

#endif  // NIGHTCAP_OVERLAY_EDITOR_H_
