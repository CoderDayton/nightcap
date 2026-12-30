#include "overlay/stack.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <utility>

#include "overlay/fade.h"

namespace nightcap::overlay {
namespace {

constexpr float kDim = 0.6F;
constexpr float kGuide = 0.6F;
constexpr float kSlot = 0.6F;
constexpr float kSlotBright = 0.9F;
constexpr float kToolbarMargin = 16.0F;
constexpr float kCardGap = 10.0F;
constexpr float kCardMargin = 8.0F;
constexpr float kCornerGap = 8.0F;
constexpr float kFadeSeconds = 0.2F;
constexpr float kCardSeconds = 0.12F;
// What the first frame after a rest counts as, so a mouse that starts moving
// shows in it.
constexpr auto kFirstStep = std::chrono::milliseconds(8);

bool SameLayer(const graphics::OverlayLayer& a,
               const graphics::OverlayLayer& b) {
  return a.bitmap == b.bitmap && a.x == b.x && a.y == b.y &&
         a.opacity == b.opacity;
}

// One pixel, stretched to whatever it fills.
std::shared_ptr<const graphics::OverlayBitmap> Pixel(std::uint8_t shade) {
  auto bitmap = std::make_shared<graphics::OverlayBitmap>();
  bitmap->id = 1;
  bitmap->width = bitmap->height = 1;
  bitmap->rgba = {shade, shade, shade, 255};
  return bitmap;
}

graphics::OverlayLayer Filled(const Rect& at, std::uint8_t shade,
                              float opacity) {
  static const auto black = Pixel(0), white = Pixel(255);
  graphics::OverlayLayer layer{shade == 0 ? black : white, at.x, at.y, opacity};
  layer.width = at.width;
  layer.height = at.height;
  return layer;
}

Size SizeOf(const graphics::OverlayLayer& layer) {
  return {layer.width != 0 ? layer.width : layer.bitmap->width,
          layer.height != 0 ? layer.height : layer.bitmap->height};
}

std::uint32_t BitsOf(float value) {
  std::uint32_t bits = 0;
  std::memcpy(&bits, &value, sizeof bits);
  return bits;
}

std::int32_t Pixels(float points, float scale) {
  return std::max(1, static_cast<std::int32_t>(std::lround(points * scale)));
}

}  // namespace

std::shared_ptr<Stack> Stack::Create(std::filesystem::path file) {
  std::shared_ptr<Stack> stack(new Stack());
  stack->file_ = std::move(file);
  if (stack->file_.empty()) return stack;
  std::string error;
  if (std::optional<Saved> loaded = Load(stack->file_, &error)) {
    stack->saved_ = std::move(*loaded);
  } else {
    std::fprintf(stderr, "  [overlay] saved places ignored: %s\n",
                 error.c_str());
  }
  stack->NoteSaved();
  return stack;
}

Stack::Attachment::~Attachment() { stack_->Detach(id_); }

std::unique_ptr<Stack::Attachment> Stack::Attach(
    std::function<void()> changed) {
  const std::lock_guard<std::mutex> guard(lock_);
  if (attached_.empty()) {
    // Frames went uncounted while nothing was attached, so a count carried over
    // would read as a low frame rate.
    presented_.store(0, std::memory_order_relaxed);
    if (graphics::CurrentOverlaySource().get() != this)
      view_.store(0, std::memory_order_relaxed);
    graphics::SetOverlaySource(shared_from_this());
  }
  const std::uint64_t id = ++last_id_;
  attached_.emplace(id, std::move(changed));
  return std::unique_ptr<Attachment>(new Attachment(shared_from_this(), id));
}

void Stack::Detach(std::uint64_t id) {
  const std::lock_guard<std::mutex> guard(lock_);
  attached_.erase(id);
  // Edit mode still fading out lets go of the renderer itself.
  if (!attached_.empty() || (open_ > 0.0F && width() > 0)) return;
  open_ = 0.0F;
  animating_.store(false, std::memory_order_relaxed);
  if (graphics::CurrentOverlaySource().get() == this)
    graphics::SetOverlaySource(nullptr);
  Rebuild();
}

bool Stack::HasAttachments() const {
  const std::lock_guard<std::mutex> guard(lock_);
  return !attached_.empty();
}

void Stack::Tell() const {
  for (const auto& [id, changed] : attached_) changed();
}

void Stack::Nudge() const {
  const std::lock_guard<std::mutex> guard(lock_);
  Tell();
}

void Stack::Show(const ItemLayer* layers, std::size_t count) {
  const std::lock_guard<std::mutex> guard(lock_);
  bool changed = false;
  for (std::size_t at = 0; at < count; ++at) {
    const ItemLayer& next = layers[at];
    Shown& item = items_[static_cast<std::size_t>(next.item)];
    item.radius = next.radius;
    if (!next.name.empty()) item.name = next.name;
    changed |= std::exchange(item.corner, next.corner) != next.corner;
    if (next.slot != nullptr && next.slot != item.slot) {
      item.slot = next.slot;
      if (edit_) StartAnimating();
      changed = true;
    }
    if (SameLayer(item.layer, next.layer) && item.solid == next.solid &&
        item.live == next.live)
      continue;
    const Size before =
        item.layer.bitmap != nullptr ? SizeOf(item.layer) : Size{};
    item.layer = next.layer;
    item.solid = next.solid;
    item.live = next.live;
    if (item.live != nullptr) {
      item.live->Step(0.0F, item.layer.pieces);
      Stir();
    }
    const auto index = static_cast<std::size_t>(next.item);
    if (held_[index] && held_[index]->settled && item.layer.bitmap != nullptr) {
      // Only a new size changes the height; longer text just makes it wider.
      if (SizeOf(item.layer).height != before.height) {
        Rest(index);
        unwritten_ = true;
      }
    }
    changed = true;
  }
  if (changed) Rebuild();
}

Rect Stack::Placed(std::size_t item) const {
  const graphics::OverlayLayer& layer = items_[item].layer;
  const Size size = SizeOf(layer);
  const std::optional<Spot>& spot = saved_.spots[item];
  if (!spot || width() == 0 || height() == 0) return Started(item);
  return PlaceAt(*spot, size, {width(), height()}, scale());
}

// Where it is until it is dragged.
Rect Stack::Started(std::size_t item) const {
  const graphics::OverlayLayer& layer = items_[item].layer;
  const Size size = SizeOf(layer);
  Rect at{layer.x, layer.y, size.width, size.height};
  constexpr auto kStats = static_cast<std::size_t>(Item::kStats),
                 kKeys = static_cast<std::size_t>(Item::kKeys);
  if (!items_[item].corner || (item != kStats && item != kKeys)) return at;
  const std::size_t other = item == kStats ? kKeys : kStats;
  const bool shown = on(static_cast<Item>(other)) || edit_ || open_ > 0.0F;
  if (!shown || !items_[other].corner ||
      items_[other].layer.bitmap == nullptr || saved_.spots[other])
    return at;
  const bool stats_first = on(Item::kStats) && !on(Item::kKeys);
  if (stats_first == (item == kStats)) return at;
  const graphics::OverlayLayer& first = items_[other].layer;
  const std::int32_t gap = Pixels(kCornerGap, scale());
  const std::int32_t right = static_cast<std::int32_t>(width()) - layer.x -
                             static_cast<std::int32_t>(size.width);
  if (right >= first.x + static_cast<std::int32_t>(SizeOf(first).width) + gap) {
    at.x = right;
  } else {
    at.y = first.y - gap - static_cast<std::int32_t>(size.height);
  }
  return at;
}

std::optional<Rect> Stack::Where(Item item) const {
  const std::lock_guard<std::mutex> guard(lock_);
  const auto index = static_cast<std::size_t>(item);
  if (items_[index].layer.bitmap == nullptr) return std::nullopt;
  return Placed(index);
}

std::string Stack::NameOf(Item item) const {
  const std::lock_guard<std::mutex> guard(lock_);
  return std::string(items_[static_cast<std::size_t>(item)].name);
}

std::optional<Rect> Stack::PlacedToolbar() const {
  if (!edit_ || edit_->toolbar == nullptr) return std::nullopt;
  const std::uint32_t wide = edit_->toolbar->width,
                      high = edit_->toolbar->height;
  const std::int32_t margin = Pixels(kToolbarMargin, panel_scale());
  return Rect{static_cast<std::int32_t>(width()) -
                  static_cast<std::int32_t>(wide) - margin,
              margin, wide, high};
}

std::optional<Rect> Stack::ToolbarRect() const {
  const std::lock_guard<std::mutex> guard(lock_);
  return PlacedToolbar();
}

std::optional<Rect> Stack::PlacedCard() const {
  if (!edit_ || edit_->card == nullptr || !edit_->hover) return std::nullopt;
  if (edit_->card_at) return edit_->card_at;
  const auto index = static_cast<std::size_t>(*edit_->hover);
  if (items_[index].layer.bitmap == nullptr || !on(*edit_->hover))
    return std::nullopt;
  const Rect item = Placed(index);
  const std::uint32_t wide = edit_->card->width, high = edit_->card->height;
  const std::int32_t gap = Pixels(kCardGap, panel_scale()),
                     margin = Pixels(kCardMargin, panel_scale());
  const auto inside = [&](std::int32_t at, std::uint32_t size,
                          std::uint32_t view) {
    const std::int32_t last = static_cast<std::int32_t>(view) -
                              static_cast<std::int32_t>(size) - margin;
    return std::max(margin, std::min(at, last));
  };
  const std::int32_t below =
      item.y + static_cast<std::int32_t>(item.height) + gap;
  const std::int32_t above = item.y - gap - static_cast<std::int32_t>(high);
  const bool fits_below = below + static_cast<std::int32_t>(high) + margin <=
                          static_cast<std::int32_t>(height());
  const bool fits_above = above >= margin;
  // Towards the middle of the screen, unless only the other side has room.
  const bool low = 2 * item.y + static_cast<std::int32_t>(item.height) >
                   static_cast<std::int32_t>(height());
  const bool up = low ? fits_above || !fits_below : fits_above && !fits_below;
  const std::int32_t left = item.x + (static_cast<std::int32_t>(item.width) -
                                      static_cast<std::int32_t>(wide)) /
                                         2;
  return Rect{inside(left, wide, width()),
              inside(up ? above : below, high, height()), wide, high};
}

std::optional<Rect> Stack::CardRect() const {
  const std::lock_guard<std::mutex> guard(lock_);
  return PlacedCard();
}

std::optional<Point> Stack::PlacedCorner(std::size_t item,
                                         Corner corner) const {
  if (items_[item].layer.bitmap == nullptr) return std::nullopt;
  const Rect at = Placed(item);
  // On the curve of a rounded corner, not out where the square one would be.
  const float inset = items_[item].radius * (1.0F - std::sqrt(0.5F));
  const bool right =
      corner == Corner::kTopRight || corner == Corner::kBottomRight;
  const bool bottom =
      corner == Corner::kBottomLeft || corner == Corner::kBottomRight;
  const auto left = static_cast<float>(at.x), top = static_cast<float>(at.y);
  return Point{
      right ? left + static_cast<float>(at.width) - inset : left + inset,
      bottom ? top + static_cast<float>(at.height) - inset : top + inset};
}

std::optional<Point> Stack::CornerOf(Item item, Corner corner) const {
  const std::lock_guard<std::mutex> guard(lock_);
  return PlacedCorner(static_cast<std::size_t>(item), corner);
}

void Stack::StartAnimating() {
  if (!animating_.exchange(true, std::memory_order_relaxed))
    stepped_at_ = std::chrono::steady_clock::now();
}

void Stack::Animate() {
  const auto now = std::chrono::steady_clock::now();
  const float seconds = std::chrono::duration<float>(now - stepped_at_).count();
  stepped_at_ = now;
  const float step = seconds / kFadeSeconds, quick = seconds / kCardSeconds;
  const bool edits = edit_.has_value();
  bool moving = Toward(open_, edits ? 1.0F : 0.0F, step);
  moving |= Toward(toolbar_.shown,
                   edits && edit_->toolbar != nullptr ? 1.0F : 0.0F, step);
  moving |=
      Toward(card_.shown, edits && edit_->card != nullptr ? 1.0F : 0.0F, quick);
  moving |=
      Toward(grip_.shown, edits && edit_->grip != nullptr ? 1.0F : 0.0F, quick);
  moving |= Toward(glows_[0].shown,
                   edits && edit_->glow.bitmap != nullptr ? 1.0F : 0.0F, quick);
  moving |= Toward(glows_[1].shown, 0.0F, quick);
  for (std::size_t i = 0; i < kItemCount; ++i) {
    Shown& item = items_[i];
    const auto which = static_cast<Item>(i);
    const bool shown = on(which),
               slot = edits && !shown && item.slot != nullptr;
    const bool solid = edits && shown && edit_->preview != which;
    moving |= item.border.Step(seconds);
    moving |= Toward(item.solidity, solid ? 1.0F : 0.0F, step);
    moving |= Toward(item.presence, shown ? 1.0F : 0.0F, step);
    moving |= Toward(item.slot_shown, slot ? 1.0F : 0.0F, step);
    moving |= Toward(item.slot_bright,
                     slot && edit_->hover == which ? 1.0F : 0.0F, quick);
    if (item.live != nullptr)
      moving |= item.live->Step(seconds, item.layer.pieces);
  }
  if (open_ == 0.0F && !edits) {
    toolbar_ = card_ = grip_ = {};
    glows_ = {};
    for (Shown& item : items_) {
      item.slot.reset();
      item.slot_layer = {};
      item.slot_shown = item.slot_bright = 0.0F;
    }
    if (attached_.empty() && graphics::CurrentOverlaySource().get() == this)
      graphics::SetOverlaySource(nullptr);
  }
  animating_.store(moving, std::memory_order_relaxed);
}

void Stack::DrawEditor(graphics::OverlayFrame& frame) {
  const float open = Eased(open_);
  frame.count = kFirstGlowLayer + kGlowCount;
  frame.layers[0] = Filled({0, 0, width(), height()}, 0, kDim * open);
  if (edit_) {
    const std::int32_t line = Pixels(1.0F, scale());
    const auto thick = static_cast<std::uint32_t>(line);
    if (edit_->guide_x) {
      frame.layers[kFirstGuideLayer] =
          Filled({*edit_->guide_x - line / 2, 0, thick, height()}, 255, kGuide);
    }
    if (edit_->guide_y) {
      frame.layers[kFirstGuideLayer + 1] =
          Filled({0, *edit_->guide_y - line / 2, width(), thick}, 255, kGuide);
    }
    if (const std::optional<Rect> at = PlacedToolbar())
      toolbar_.layer = {edit_->toolbar, at->x, at->y, 1.0F};
    if (const std::optional<Rect> at = PlacedCard())
      card_.layer = {edit_->card, at->x, at->y, 1.0F};
    const std::optional<Point> corner =
        edit_->grip != nullptr && edit_->hover
            ? PlacedCorner(static_cast<std::size_t>(*edit_->hover),
                           edit_->corner)
            : std::nullopt;
    if (corner) {
      const float half = static_cast<float>(edit_->grip->width) / 2.0F;
      grip_.layer = {
          edit_->grip, static_cast<std::int32_t>(std::lround(corner->x - half)),
          static_cast<std::int32_t>(std::lround(corner->y - half)), 1.0F};
    }
  }
  if (edit_ && edit_->glow.bitmap != nullptr) {
    const Glow& glow = edit_->glow;
    std::optional<Point> from;
    if (glow.on == Glow::On::kCorner) {
      if (edit_->hover)
        from = PlacedCorner(static_cast<std::size_t>(*edit_->hover),
                            edit_->corner);
    } else if (const std::optional<Rect> at = glow.on == Glow::On::kCard
                                                  ? PlacedCard()
                                                  : PlacedToolbar()) {
      from = Point{static_cast<float>(at->x), static_cast<float>(at->y)};
    }
    if (from) {
      glows_[0].layer = {glow.bitmap,
                         static_cast<std::int32_t>(
                             std::lround(from->x + static_cast<float>(glow.x))),
                         static_cast<std::int32_t>(
                             std::lround(from->y + static_cast<float>(glow.y))),
                         1.0F};
    }
  }
  const auto draw = [&](std::size_t layer, const Fading& fading) {
    if (fading.shown <= 0.0F) return;
    frame.layers[layer] = fading.layer;
    frame.layers[layer].opacity = Eased(fading.shown) * open;
  };
  draw(kGripLayer, grip_);
  draw(kCardLayer, card_);
  draw(kToolbarLayer, toolbar_);
  draw(kFirstGlowLayer, glows_[1]);
  draw(kFirstGlowLayer + 1, glows_[0]);
}

void Stack::Rebuild() {
  const bool any = std::any_of(items_.begin(), items_.end(), [](const Shown& item) {
    return item.layer.bitmap != nullptr && item.presence > 0.0F &&
           graphics::DrawCount(item.layer) > 0;
  });
  const bool edits =
      (edit_.has_value() || open_ > 0.0F) && width() > 0 && height() > 0;
  if (!any && !edits) {
    frame_.store(nullptr);
    return;
  }
  auto frame = std::make_shared<graphics::OverlayFrame>();
  frame->count = kFirstBorderLayer;
  for (std::size_t i = 0; i < kItemCount; ++i) {
    Shown& item = items_[i];
    if (edits && item.slot_shown > 0.0F) {
      if (item.layer.bitmap != nullptr) {
        const Rect at = Placed(i);
        item.slot_layer = {item.slot, at.x, at.y, 1.0F, at.width, at.height};
      }
      graphics::OverlayLayer& slot = frame->layers[kFirstSlotLayer + i] =
          item.slot_layer;
      slot.opacity = Mix(kSlot, kSlotBright, item.slot_bright) *
                     Eased(item.slot_shown) * Eased(open_);
    }
    if (item.layer.bitmap == nullptr || item.presence <= 0.0F) continue;
    const Rect at = Placed(i);
    graphics::OverlayLayer& layer = frame->layers[kFirstItemLayer + i] =
        item.layer;
    layer.x = at.x;
    layer.y = at.y;
    layer.opacity *= item.presence;
    if (item.solidity > 0.0F && item.solid != nullptr) {
      frame->layers[kFirstSolidLayer + i] = {
          item.solid, at.x, at.y, Eased(item.solidity) * layer.opacity};
    }
    if (edits) {
      frame->layers[kFirstBorderLayer + i] =
          item.border.Around(at, item.radius, scale());
      frame->layers[kFirstBorderLayer + i].opacity *= Eased(open_);
    }
  }
  if (edits) DrawEditor(*frame);
  frame_.store(std::move(frame));
}

void Stack::NoteSaved() {
  std::uint32_t moved = 0;
  for (std::size_t i = 0; i < kItemCount; ++i)
    moved |= (saved_.spots[i] ? 1U : 0U) << i;
  if (moved_.exchange(moved, std::memory_order_relaxed) != moved) Tell();
}

Style Stack::StyleOf(Item item) const {
  const std::lock_guard<std::mutex> guard(lock_);
  return saved_.styles[static_cast<std::size_t>(item)];
}

void Stack::SetStyle(Item item, const Style& style) {
  const std::lock_guard<std::mutex> guard(lock_);
  Style& have = saved_.styles[static_cast<std::size_t>(item)];
  const Style next = Stepped(style);
  if (have == next) return;
  have = next;
  std::optional<Held>& held = held_[static_cast<std::size_t>(item)];
  if (held && held->settled) held.reset();
  StartAnimating();
  NoteSaved();
  Rebuild();
  Tell();
}

void Stack::SetOn(Item item, bool on) {
  const std::lock_guard<std::mutex> guard(lock_);
  if (!TurnOn(item, on)) return;
  Rebuild();
  Tell();
}

void Stack::Switch(Item item, bool on) {
  const std::lock_guard<std::mutex> guard(lock_);
  std::array<std::optional<Rect>, kItemCount> before;
  for (std::size_t i = 0; i < kItemCount; ++i) {
    if (items_[i].corner && items_[i].layer.bitmap != nullptr)
      before[i] = Placed(i);
  }
  if (!TurnOn(item, on)) return;
  const Spots had = saved_.spots;
  if (width() > 0 && height() > 0) {
    for (std::size_t i = 0; i < kItemCount; ++i) {
      if (before[i]) saved_.spots[i].reset();
    }
    // Without a spot an item still follows the other's size, so only what would
    // move gets one. Each spot can move another item, hence once per item.
    for (std::size_t pass = 0; pass < kItemCount; ++pass) {
      for (std::size_t i = 0; i < kItemCount; ++i) {
        if (!before[i] || saved_.spots[i] || Placed(i) == *before[i]) continue;
        saved_.spots[i] =
            had[i] ? *had[i] : SpotOf(*before[i], {width(), height()}, scale());
        saved_.spots[i]->base = bases_[i];
      }
    }
  }
  if (saved_.spots != had) Write();
  NoteSaved();
  Rebuild();
  Tell();
}

// False when it already was.
bool Stack::TurnOn(Item item, bool on) {
  const std::uint32_t bit = 1U << static_cast<unsigned>(item),
                      had = on_.load(std::memory_order_relaxed);
  const std::uint32_t now = on ? had | bit : had & ~bit;
  if (now == had) return false;
  on_.store(now, std::memory_order_relaxed);
  if (attached_.empty()) {
    // No frames go by to fade it over.
    items_[static_cast<std::size_t>(item)].presence = on ? 1.0F : 0.0F;
  } else {
    StartAnimating();
  }
  return true;
}

std::uint32_t Stack::PartsOf(Item item) const {
  const std::lock_guard<std::mutex> guard(lock_);
  return saved_.parts[static_cast<std::size_t>(item)];
}

void Stack::SetParts(Item item, std::uint32_t parts) {
  const std::lock_guard<std::mutex> guard(lock_);
  if (std::exchange(saved_.parts[static_cast<std::size_t>(item)], parts) !=
      parts)
    Write();
}

void Stack::SetBase(Item item, const std::string& base) {
  const std::lock_guard<std::mutex> guard(lock_);
  const auto index = static_cast<std::size_t>(item);
  bases_[index] = base;
  std::optional<Spot>& spot = saved_.spots[index];
  if (!spot || spot->base == base) return;
  spot.reset();
  held_[index].reset();
  NoteSaved();
  Rebuild();
  Write();
}

void Stack::Move(Item item, const Rect& to) {
  const std::lock_guard<std::mutex> guard(lock_);
  if (width() == 0 || height() == 0) return;
  const auto index = static_cast<std::size_t>(item);
  held_[index].reset();
  Spot spot = SpotOf(to, {width(), height()}, scale());
  spot.base = bases_[index];
  if (saved_.spots[index] == spot) return;
  saved_.spots[index] = std::move(spot);
  NoteSaved();
  Rebuild();
}

void Stack::Hold(Item item, const Rect& from, std::optional<Corner> corner) {
  const std::lock_guard<std::mutex> guard(lock_);
  const auto index = static_cast<std::size_t>(item);
  if (width() == 0 || height() == 0 || items_[index].layer.bitmap == nullptr)
    return;
  Spot spot = SpotHolding(from, corner, {width(), height()}, scale());
  spot.base = bases_[index];
  held_[index] = Held{spot};
  saved_.spots[index] = std::move(spot);
  NoteSaved();
  Rebuild();
}

void Stack::Settle(Item item) {
  const std::lock_guard<std::mutex> guard(lock_);
  const auto index = static_cast<std::size_t>(item);
  if (!held_[index]) return;
  if (items_[index].layer.bitmap == nullptr || width() == 0 || height() == 0) {
    held_[index].reset();
    return;
  }
  held_[index]->settled = true;
  Rest(index);
  NoteSaved();
  Rebuild();
}

// Where what is held puts it, told from the closest edges again.
void Stack::Rest(std::size_t item) {
  const Size view{width(), height()};
  const Spot& held = held_[item]->spot;
  Spot spot = SpotOf(PlaceAt(held, SizeOf(items_[item].layer), view, scale()),
                     view, scale());
  spot.base = held.base;
  saved_.spots[item] = std::move(spot);
}

void Stack::Reset() {
  const std::lock_guard<std::mutex> guard(lock_);
  saved_.spots = {};
  saved_.styles = {};
  held_ = {};
  StartAnimating();
  NoteSaved();
  Rebuild();
  Tell();
  Write();
}

void Stack::SaveChanges() {
  const std::lock_guard<std::mutex> guard(lock_);
  Write();
}

void Stack::FinishSaving() {
  const std::lock_guard<std::mutex> guard(lock_);
  if (saving_.valid()) saving_.wait();
}

void Stack::Write() {
  unwritten_ = false;
  if (file_.empty()) return;
  // One write at a time, so the newest is the one left on disk. One still
  // running takes this up itself: waiting for it here would hold up the frame.
  {
    const std::lock_guard<std::mutex> guard(writer_->lock);
    writer_->next = saved_;
    if (std::exchange(writer_->busy, true)) return;
  }
  saving_ = std::async(std::launch::async, [file = file_, writer = writer_] {
    for (;;) {
      Saved saved;
      {
        const std::lock_guard<std::mutex> guard(writer->lock);
        if (!writer->next) {
          writer->busy = false;
          return;
        }
        saved = std::move(*writer->next);
        writer->next.reset();
      }
      if (std::string error; !Save(file, saved, &error)) {
        std::fprintf(stderr, "  [overlay] places not saved: %s\n",
                     error.c_str());
      }
    }
  });
}

void Stack::Edit(std::optional<EditLook> look) {
  const std::lock_guard<std::mutex> guard(lock_);
  const bool toggled = look.has_value() != edit_.has_value();
  edit_ = std::move(look);
  editing_.store(edit_.has_value(), std::memory_order_relaxed);
  if (edit_ && edit_->glow.bitmap != nullptr &&
      edit_->glow.bitmap != glows_[0].layer.bitmap) {
    std::swap(glows_[0], glows_[1]);
    if (glows_[0].layer.bitmap != edit_->glow.bitmap)
      glows_[0] = {{edit_->glow.bitmap, 0, 0, 1.0F}, 0.0F};
  }
  for (std::size_t i = 0; i < kItemCount; ++i) {
    const auto item = static_cast<Item>(i);
    items_[i].border.Set(edit_ && edit_->hover == item && on(item),
                         edit_ && edit_->held == item);
  }
  if (!edit_) {
    held_ = {};
    if (unwritten_) Write();
  }
  StartAnimating();
  Rebuild();
  if (toggled) Tell();
}

void Stack::NoteView(std::uint32_t pixel_width, std::uint32_t pixel_height,
                     float scale) {
  presented_.fetch_add(1, std::memory_order_relaxed);
  const std::uint64_t packed =
      (std::uint64_t{pixel_width} << 32) | pixel_height;
  const auto scale_bits =
      BitsOf(scale > 0.0F ? scale : 1.0F);
  const bool resized =
      view_.exchange(packed, std::memory_order_relaxed) != packed;
  const bool rescaled =
      scale_.exchange(scale_bits, std::memory_order_relaxed) != scale_bits;
  const bool animating = animating_.load(std::memory_order_relaxed);
  const bool stirred = stirred_.load(std::memory_order_relaxed) &&
                       stirred_.exchange(false, std::memory_order_acquire);
  if (!resized && !rescaled && !animating && !stirred) return;
  const std::lock_guard<std::mutex> guard(lock_);
  if (stirred && !animating)
    stepped_at_ = std::chrono::steady_clock::now() - kFirstStep;
  if (animating || stirred) Animate();
  if (resized || rescaled) {
    for (std::optional<Held>& held : held_) {
      if (held && held->settled) held.reset();
    }
  }
  Rebuild();
  if (resized || rescaled) Tell();
}

float Stack::scale() const {
  const std::uint32_t bits = scale_.load(std::memory_order_relaxed);
  float scale = 1.0F;
  if (bits != 0) std::memcpy(&scale, &bits, sizeof scale);
  return scale;
}

}  // namespace nightcap::overlay
