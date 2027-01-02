#include "overlay/editor.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

#include "overlay/shared_slot.h"
#include "overlay/snap.h"

namespace nightcap::overlay {
namespace {

constexpr std::uint32_t kEscape = 41;
constexpr std::uint32_t kF1 = 58;
constexpr std::uint32_t kF12 = 69;
constexpr std::uint32_t kF13 = 104;
constexpr std::uint32_t kF24 = 115;
constexpr std::uint32_t kLeftCtrl = 224;
constexpr std::uint32_t kRightSuper = 231;
constexpr float kGripReach = 8.0F;
constexpr float kCardReach = 12.0F;
constexpr float kNotch = 0.05F;
constexpr std::array kCorners = {Corner::kTopLeft, Corner::kTopRight,
                                 Corner::kBottomLeft, Corner::kBottomRight};

SharedSlot<Editor>& Slot() {
  static auto* slot = new SharedSlot<Editor>();
  return *slot;
}

bool Within(const std::optional<Rect>& at, std::int32_t x, std::int32_t y,
            std::int32_t reach = 0) {
  if (!at) return false;
  const auto more = static_cast<std::uint32_t>(2 * reach);
  return Rect{at->x - reach, at->y - reach, at->width + more, at->height + more}
      .Contains(x, y);
}

// Whether a text box has no use for it, unlike letters or Insert and Home,
// which move its caret.
bool FreeWhileTyping(std::uint32_t code) {
  return (code >= kF1 && code <= kF12) || (code >= kF13 && code <= kF24) ||
         code >= kMouseKeys;
}

bool Overlap(std::int32_t a, std::uint32_t a_size, std::int32_t b,
             std::uint32_t b_size) {
  return a < b + static_cast<std::int32_t>(b_size) &&
         b < a + static_cast<std::int32_t>(a_size);
}

}  // namespace

void SetEditor(std::shared_ptr<Editor> editor) {
  Slot().store(std::move(editor));
}

std::shared_ptr<Editor> CurrentEditor() { return Slot().load(); }

void Editor::Open(float scale) {
  const std::uint32_t key = key_.load(std::memory_order_relaxed);
  toolbar_look_ = {};
  toolbar_look_.scale = scale;
  if (name_key_) toolbar_look_.key = name_key_(key);
  card_look_ = {};
  attachment_ = stack_->Attach([] {});
  look_ = {};
  hot_ = pressed_ = Button::kNone;
  shift_ = unsaved_ = pulls_ = false;
  scroll_ = 0.0F;
  Resize(scale);
  if (controls_.toggled) controls_.toggled();
}

void Editor::Resize(float scale) {
  toolbar_look_.scale = card_look_.scale = scale;
  card_ = {};
  grip_ = panels_.PaintGrip(scale);
  for (std::size_t i = 1; i < kButtonCount; ++i)
    glows_[i] = panels_.PaintGlow(static_cast<Button>(i), scale);
  look_.grip = nullptr;
  pulls_ = false;
  PaintToolbar();
  PaintCard();
  Publish();
}

void Editor::PaintToolbar() {
  toolbar_look_.pulling = resize_.has_value();
  toolbar_look_.nothing_on = true;
  for (std::size_t i = 0; i < kItemCount; ++i) {
    if (stack_->on(static_cast<Item>(i))) toolbar_look_.nothing_on = false;
  }
  toolbar_ = panels_.PaintToolbar(toolbar_look_);
  look_.toolbar = toolbar_.bitmap;
}

void Editor::Close() {
  if (!open()) return;
  Finish();
  if (unsaved_) stack_->SaveChanges();
  stack_->Edit(std::nullopt);
  attachment_.reset();
  if (controls_.toggled) controls_.toggled();
}

void Editor::Publish() {
  look_.glow = GlowNow();
  stack_->Edit(look_);
}

Glow Editor::GlowNow() const {
  const Button hot = slide_   ? slide_->slider
                     : pulls_ ? Button::kGrip
                     : drag_  ? Button::kNone
                              : hot_;
  const bool option = hot >= Button::kFirstOption;
  if (option && OptionOf(hot) >= card_.options.size()) return {};
  const Button like = !option ? hot
                      : card_.options[OptionOf(hot)].is_switch
                          ? Button::kSwitch
                          : Button::kFirstOption;
  Glow glow{glows_[static_cast<std::size_t>(like)]};
  if (glow.bitmap == nullptr) return {};
  const auto middle = [](const Rect& at) {
    return Point{
        static_cast<float>(at.x) + static_cast<float>(at.width) / 2.0F,
        static_cast<float>(at.y) + static_cast<float>(at.height) / 2.0F};
  };
  Point over;
  switch (hot) {
    case Button::kReset:
      over = middle(toolbar_.reset);
      break;
    case Button::kClose:
      over = toolbar_.cross;
      break;
    case Button::kSwitch:
      over = middle(card_.toggle);
      break;
    case Button::kSize:
      over = card_.size_knob;
      break;
    case Button::kOpacity:
      over = card_.opacity_knob;
      break;
    default:
      if (option) over = middle(card_.options[OptionOf(hot)].at);
      break;
  }
  const bool bar = hot == Button::kReset || hot == Button::kClose;
  glow.on = hot == Button::kGrip ? Glow::On::kCorner
            : bar                ? Glow::On::kToolbar
                                 : Glow::On::kCard;
  glow.x = static_cast<std::int32_t>(
      std::lround(over.x - static_cast<float>(glow.bitmap->width) / 2.0F));
  glow.y = static_cast<std::int32_t>(
      std::lround(over.y - static_cast<float>(glow.bitmap->height) / 2.0F));
  return glow;
}

void Editor::PaintCard() {
  if (!look_.hover || drag_ || !stack_->on(*look_.hover)) {
    look_.card = nullptr;
    return;
  }
  CardLook next{card_look_.scale,
                stack_->NameOf(*look_.hover),
                stack_->StyleOf(*look_.hover),
                {}};
  if (controls_.choices) next.choices = controls_.choices(*look_.hover);
  if (card_.bitmap == nullptr || next != card_look_) {
    card_look_ = std::move(next);
    card_ = panels_.PaintCard(card_look_);
  }
  look_.card = card_.bitmap;
}

bool Editor::OnKey(const KeyInput& key) {
  if (open()) HoldShift(key.shift);
  if (!key.pressed) {
    if (swallow_ != 0 && key.scancode == swallow_) {
      swallow_ = 0;
      return true;
    }
    return open();
  }
  if (key.repeat && swallow_ != 0 && key.scancode == swallow_) return true;
  const std::uint32_t wanted = this->key();
  const bool free = !key.typing || FreeWhileTyping(key.scancode);
  // Ctrl going down counts as modified by itself.
  const bool alone = !key.modified ||
                     (key.scancode >= kLeftCtrl && key.scancode <= kRightSuper);
  const bool toggles = wanted != 0 && key.scancode == wanted && !key.repeat &&
                       alone && (free || open());
  if (toggles || (open() && key.scancode == kEscape && !key.repeat)) {
    swallow_ = key.scancode;
    open() ? Close()
           : Open(PanelScale(key.scale > 0.0F ? key.scale : 1.0F, key.height));
    return true;
  }
  return open();
}

bool Editor::OnPointer(const PointerInput& pointer) {
  using Kind = PointerInput::Kind;
  if (!open()) return false;
  if (const float scale = stack_->panel_scale();
      scale != toolbar_look_.scale && stack_->height() > 0 && !Busy()) {
    Resize(scale);
  }
  const Pixel at{static_cast<std::int32_t>(std::lround(
                     pointer.x * static_cast<float>(stack_->width()))),
                 static_cast<std::int32_t>(std::lround(
                     pointer.y * static_cast<float>(stack_->height())))};
  if (pointer.kind == Kind::kMove) {
    // The release can happen where this window never hears of it.
    if (Busy() && !pointer.left) Finish();
    shift_ = pointer.shift;
    if (drag_) {
      DragTo(at);
    } else if (resize_) {
      ResizeTo(at);
    } else if (slide_) {
      SlideTo(at);
    } else {
      Hover(at);
    }
    return true;
  }
  if (pointer.kind == Kind::kScroll) {
    Scroll(at, pointer.scroll);
  } else if (pointer.left) {
    shift_ = pointer.shift;
    pointer.kind == Kind::kPress ? Press(at) : Release(at);
  }
  return true;
}

Button Editor::ButtonAt(Pixel at) const {
  if (const std::optional<Rect> bar = stack_->ToolbarRect()) {
    const std::int32_t x = at.x - bar->x, y = at.y - bar->y;
    if (toolbar_.reset.Contains(x, y)) return Button::kReset;
    if (toolbar_.close.Contains(x, y)) return Button::kClose;
  }
  if (const std::optional<Rect> card = stack_->CardRect()) {
    const std::int32_t x = at.x - card->x, y = at.y - card->y;
    if (card_.toggle.Contains(x, y)) return Button::kSwitch;
    if (card_.size.Contains(x, y)) return Button::kSize;
    if (card_.opacity.Contains(x, y)) return Button::kOpacity;
    for (std::size_t i = 0; i < card_.options.size(); ++i) {
      if (card_.options[i].at.Contains(x, y)) {
        return static_cast<Button>(
            static_cast<std::size_t>(Button::kFirstOption) + i);
      }
    }
  }
  return Button::kNone;
}

std::optional<Item> Editor::ItemAt(Pixel at) const {
  if (ButtonAt(at) != Button::kNone || Within(stack_->CardRect(), at.x, at.y))
    return std::nullopt;
  for (std::size_t i = kItemCount; i-- > 0;) {
    const auto item = static_cast<Item>(i);
    if (Within(stack_->Where(item), at.x, at.y)) return item;
  }
  return std::nullopt;
}

std::optional<Item> Editor::FocusAt(Pixel at) const {
  const Button button = ButtonAt(at);
  if (button == Button::kReset || button == Button::kClose) return std::nullopt;
  const std::optional<Rect> card = stack_->CardRect();
  if (look_.hover && (Within(card, at.x, at.y) || GripAt(*look_.hover, at)))
    return look_.hover;
  if (const std::optional<Item> item = ItemAt(at)) return item;
  // The card stays while the pointer crosses the gap to it.
  const auto reach = static_cast<std::int32_t>(
      std::lround(kCardReach * stack_->panel_scale()));
  return Within(card, at.x, at.y, reach) ? look_.hover : std::nullopt;
}

Corner Editor::ClosestCorner(Item item, Pixel at) const {
  const auto away = [&](Corner corner) {
    const Point point = stack_->CornerOf(item, corner).value_or(Point{});
    return std::hypot(point.x - static_cast<float>(at.x),
                      point.y - static_cast<float>(at.y));
  };
  return *std::min_element(
      kCorners.begin(), kCorners.end(),
      [&](Corner a, Corner b) { return away(a) < away(b); });
}

std::optional<Corner> Editor::GripAt(Item item, Pixel at) const {
  const Corner corner = ClosestCorner(item, at);
  const std::optional<Point> point = stack_->CornerOf(item, corner);
  if (!point) return std::nullopt;
  const float away = std::hypot(point->x - static_cast<float>(at.x),
                                point->y - static_cast<float>(at.y));
  return away <= kGripReach * stack_->panel_scale() ? std::optional(corner)
                                                    : std::nullopt;
}

void Editor::Hover(Pixel at) {
  const Button hot = ButtonAt(at);
  const std::optional<Item> focus = FocusAt(at);
  EditLook next = look_;
  next.hover = focus;
  next.grip = nullptr;
  if (!Within(stack_->CardRect(), at.x, at.y)) next.card_at.reset();
  // The launcher can switch it on or off under the pointer.
  const bool carded = focus && stack_->on(*focus);
  bool pulls = false;
  if (carded && hot == Button::kNone) {
    pulls = GripAt(*focus, at).has_value();
    if (pulls || Within(stack_->Where(*focus), at.x, at.y)) {
      next.corner = ClosestCorner(*focus, at);
      next.grip = grip_;
    }
  }
  if (hot == hot_ && pulls == pulls_ && next.hover == look_.hover &&
      next.grip == look_.grip && next.corner == look_.corner &&
      next.card_at == look_.card_at && carded == (look_.card != nullptr))
    return;
  if (next.hover != look_.hover && unsaved_) {
    stack_->SaveChanges();
    unsaved_ = false;
  }
  look_ = std::move(next);
  hot_ = hot;
  pulls_ = pulls;
  PaintCard();
  Publish();
}

void Editor::Press(Pixel at) {
  Hover(at);
  pressed_ = hot_;
  const std::optional<Item> item = look_.hover;
  if (item && (pressed_ == Button::kSize || pressed_ == Button::kOpacity)) {
    slide_ = Slide{*item, pressed_, stack_->CardRect().value_or(Rect{})};
    look_.card_at = slide_->card;
    if (pressed_ == Button::kOpacity) look_.preview = item;
    SlideTo(at);
    Publish();
    return;
  }
  if (!item || pressed_ != Button::kNone) return;
  const std::optional<Rect> rect = stack_->Where(*item);
  if (!rect) return;
  const bool was_on = stack_->on(*item);
  if (!was_on) Turn(*item, true);
  look_.card_at.reset();
  if (const std::optional<Corner> corner =
          was_on ? GripAt(*item, at) : std::nullopt) {
    resize_ = Pull{
        *item, stack_->StyleOf(*item).size, *rect, Opposite(*corner), at, at,
        shift_};
    stack_->Hold(*item, *rect,
                 shift_ ? std::nullopt : std::optional(resize_->fixed));
    look_.held = item;
    PaintToolbar();
  } else if (rect->Contains(at.x, at.y)) {
    drag_ = Drag{*item, {at.x - rect->x, at.y - rect->y}, at};
    look_.held = item;
    look_.grip = nullptr;
    PaintCard();
  }
  Publish();
}

void Editor::Release(Pixel at) {
  const Button pressed = std::exchange(pressed_, Button::kNone);
  if (Busy()) {
    Finish();
  } else if (pressed != Button::kNone && pressed == ButtonAt(at)) {
    if (pressed == Button::kClose) {
      Close();
      return;
    }
    if (pressed == Button::kReset) {
      stack_->Reset();
      unsaved_ = false;
    }
    if (pressed == Button::kSwitch && look_.hover) Turn(*look_.hover, false);
    if (pressed >= Button::kFirstOption && look_.hover)
      Choose(*look_.hover, card_.options[OptionOf(pressed)]);
  }
  Hover(at);
}

void Editor::Scroll(Pixel at, float notches) {
  if (Busy()) return;
  Hover(at);
  if (!look_.hover || !stack_->on(*look_.hover)) return;
  // Touchpads send parts of a notch.
  scroll_ += notches;
  const float whole = std::trunc(scroll_);
  scroll_ -= whole;
  if (whole == 0.0F) return;
  Style style = stack_->StyleOf(*look_.hover);
  style.size += whole * kNotch;
  ChangeStyle(*look_.hover, style);
}

void Editor::ChangeStyle(Item item, const Style& style) {
  stack_->SetStyle(item, style);
  unsaved_ = true;
  PaintCard();
  Publish();
}

void Editor::Turn(Item item, bool on) {
  stack_->Switch(item, on);
  if (controls_.turn) controls_.turn(item, on);
  PaintToolbar();
  PaintCard();
  Publish();
}

void Editor::Choose(Item item, const Card::Option& option) {
  if (!controls_.choose) return;
  // The item changes size, and the card would move out from under the pointer
  // with it.
  look_.card_at = stack_->CardRect();
  controls_.choose(item, option.choice, option.option);
  // It may have turned the item off.
  PaintToolbar();
  PaintCard();
  Publish();
}

void Editor::DragTo(Pixel at) {
  const std::optional<Rect> rect = stack_->Where(drag_->item);
  if (!rect) {
    Finish();
    return;
  }
  drag_->pointer = at;
  const std::int32_t x = at.x - drag_->grab.x, y = at.y - drag_->grab.y;
  std::vector<Neighbour> across, down;
  for (std::size_t i = 0; i < kItemCount; ++i) {
    const auto item = static_cast<Item>(i);
    if (item == drag_->item || !stack_->on(item)) continue;
    const std::optional<Rect> other = stack_->Where(item);
    if (!other) continue;
    across.push_back({other->x, other->width,
                      Overlap(y, rect->height, other->y, other->height)});
    down.push_back({other->y, other->height,
                    Overlap(x, rect->width, other->x, other->width)});
  }
  const float scale = stack_->scale();
  const Snapped to_x =
      Snap(x, rect->width, stack_->width(), scale, shift_, across);
  const Snapped to_y =
      Snap(y, rect->height, stack_->height(), scale, shift_, down);
  stack_->Move(drag_->item, {to_x.at, to_y.at, rect->width, rect->height});
  if (look_.guide_x == to_x.guide && look_.guide_y == to_y.guide) return;
  look_.guide_x = to_x.guide;
  look_.guide_y = to_y.guide;
  Publish();
}

void Editor::ResizeTo(Pixel at) {
  Pull& pull = *resize_;
  pull.pointer = at;
  if (std::exchange(pull.centered, shift_) != shift_) {
    stack_->Hold(pull.item, pull.from,
                 shift_ ? std::nullopt : std::optional(pull.fixed));
  }
  const bool right =
      pull.fixed == Corner::kTopRight || pull.fixed == Corner::kBottomRight;
  const bool bottom =
      pull.fixed == Corner::kBottomLeft || pull.fixed == Corner::kBottomRight;
  const float across = shift_  ? 0.5F
                       : right ? 1.0F
                               : 0.0F,
              down = shift_   ? 0.5F
                     : bottom ? 1.0F
                              : 0.0F;
  const Point still{static_cast<float>(pull.from.x) +
                        across * static_cast<float>(pull.from.width),
                    static_cast<float>(pull.from.y) +
                        down * static_cast<float>(pull.from.height)};
  const float from_x = static_cast<float>(pull.start.x) - still.x,
              from_y = static_cast<float>(pull.start.y) - still.y;
  const float length = from_x * from_x + from_y * from_y;
  if (length <= 0.0F) return;
  const float along = (static_cast<float>(at.x) - still.x) * from_x +
                      (static_cast<float>(at.y) - still.y) * from_y;
  Style style = stack_->StyleOf(pull.item);
  style.size = pull.size * along / length;
  ChangeStyle(pull.item, style);
}

void Editor::SlideTo(Pixel at) {
  if (card_.track_length <= 0.0F) return;
  const float along =
      std::clamp((static_cast<float>(at.x - slide_->card.x) - card_.track) /
                     card_.track_length,
                 0.0F, 1.0F);
  Style style = stack_->StyleOf(slide_->item);
  if (slide_->slider == Button::kSize) {
    style.size = SizeAt(along);
    if (std::abs(style.size - 1.0F) < 1.5F * kNotch) style.size = 1.0F;
  } else {
    style.opacity = along;
  }
  ChangeStyle(slide_->item, style);
}

void Editor::Finish() {
  if (!Busy()) return;
  drag_.reset();
  if (const std::optional<Pull> pulled = std::exchange(resize_, std::nullopt)) {
    stack_->Settle(pulled->item);
    PaintToolbar();
  }
  slide_.reset();
  look_.held = look_.preview = std::nullopt;
  look_.guide_x = look_.guide_y = std::nullopt;
  look_.card_at.reset();
  PaintCard();
  Publish();
  stack_->SaveChanges();
  unsaved_ = false;
}

void Editor::HoldShift(bool held) {
  if (std::exchange(shift_, held) == held) return;
  if (drag_) DragTo(drag_->pointer);
  if (resize_) ResizeTo(resize_->pointer);
}

}  // namespace nightcap::overlay
