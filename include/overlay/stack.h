#ifndef NIGHTCAP_OVERLAY_STACK_H_
#define NIGHTCAP_OVERLAY_STACK_H_

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>

#include "overlay/border.h"
#include "overlay/saved.h"
#include "overlay/shared_slot.h"
#include "overlay/source.h"
#include "overlay/spot.h"

namespace nightcap::overlay {

// Each thing drawn keeps its own layer, and so its texture: the dimmed game, a
// solid backing per item, the items, and then what only edit mode draws.
inline constexpr std::size_t kFirstSolidLayer = 1;
inline constexpr std::size_t kFirstItemLayer = kFirstSolidLayer + kItemCount;
inline constexpr std::size_t kFirstBorderLayer = kFirstItemLayer + kItemCount;
inline constexpr std::size_t kFirstSlotLayer = kFirstBorderLayer + kItemCount;
inline constexpr std::size_t kFirstGuideLayer = kFirstSlotLayer + kItemCount;
inline constexpr std::size_t kGripLayer = kFirstGuideLayer + 2;
inline constexpr std::size_t kCardLayer = kGripLayer + 1;
inline constexpr std::size_t kToolbarLayer = kCardLayer + 1;
inline constexpr std::size_t kFirstGlowLayer = kToolbarLayer + 1;
inline constexpr std::size_t kGlowCount = 2;
static_assert(kFirstGlowLayer + kGlowCount <= graphics::kMaxOverlayLayers);

constexpr std::size_t LayerOf(Item item) {
  return kFirstItemLayer + static_cast<std::size_t>(item);
}

class Live {
 public:
  virtual ~Live() = default;
  // On the rendering thread with the stack locked, so it must not call the
  // stack. True while it still moves; at rest it is not called again until
  // Stack::Stir.
  virtual bool Step(float seconds, graphics::OverlayPieces& pieces) = 0;
};

struct ItemLayer {
  Item item = Item::kLocation;
  graphics::OverlayLayer layer;  // no bitmap hides the item
  float radius = 0.0F;           // of its corners, in pixels, for the border
  // The item's own shape, opaque. It fades in behind the item in edit mode, so
  // nothing shows through.
  std::shared_ptr<const graphics::OverlayBitmap> solid = nullptr;
  std::string_view name = {};  // on its card; must outlive the stack
  std::shared_ptr<Live> live = nullptr;
  // Drawn in its place in edit mode while it is off. Only needed then.
  std::shared_ptr<const graphics::OverlayBitmap> slot = nullptr;
  // It starts in the bottom left. Of two that do, one goes to the bottom right.
  bool corner = false;
};

struct Glow {
  enum class On : std::uint8_t { kToolbar, kCard, kCorner };
  std::shared_ptr<const graphics::OverlayBitmap> bitmap;
  On on = On::kToolbar;
  std::int32_t x = 0;
  std::int32_t y = 0;
};

struct EditLook {
  std::optional<Item> hover;
  std::optional<Item> held;
  std::optional<Item> preview;
  std::optional<std::int32_t> guide_x;
  std::optional<std::int32_t> guide_y;
  std::shared_ptr<const graphics::OverlayBitmap> toolbar;
  std::shared_ptr<const graphics::OverlayBitmap> card;
  std::optional<Rect> card_at;
  std::shared_ptr<const graphics::OverlayBitmap> grip;
  Corner corner = Corner::kTopLeft;
  Glow glow;
};

// Edit mode's own controls also grow with the screen, from 1080 pixels high up.
inline float PanelScale(float scale, std::uint32_t height) {
  return std::max(scale, static_cast<float>(height) / 1080.0F);
}

// The one frame that every overlay draws into. It is the renderers' overlay
// source while anything is attached, so with every overlay off a frame costs
// one atomic read.
class Stack final : public graphics::OverlaySource,
                    public std::enable_shared_from_this<Stack> {
 public:
  // Spots and styles are read from `file` and saved there; without one they
  // last as long as the stack.
  static std::shared_ptr<Stack> Create(std::filesystem::path file = {});

  class Attachment {
   public:
    ~Attachment();
    Attachment(const Attachment&) = delete;
    Attachment& operator=(const Attachment&) = delete;

   private:
    friend class Stack;
    Attachment(std::shared_ptr<Stack> stack, std::uint64_t id)
        : stack_(std::move(stack)), id_(id) {}

    std::shared_ptr<Stack> stack_;
    std::uint64_t id_;
  };

  // `changed` runs with the stack locked, on the rendering or input thread:
  // call only the atomic readers below from it, or it deadlocks.
  std::unique_ptr<Attachment> Attach(std::function<void()> changed);
  bool HasAttachments() const;

  void Show(const ItemLayer* layers, std::size_t count);
  void Show(const ItemLayer& layer) { Show(&layer, 1); }
  // Steps every live item on the next frame. Takes no lock, so any thread may
  // call it, however often.
  void Stir() { stirred_.store(true, std::memory_order_release); }
  // Runs every `changed`, for what the stack can't see change itself.
  void Nudge() const;
  std::optional<Rect> Where(Item item) const;
  std::string NameOf(Item item) const;

  Style StyleOf(Item item) const;
  void SetStyle(Item item, const Style& style);
  // Off, an item is drawn only as its slot, and only in edit mode. Every item
  // starts on.
  void SetOn(Item item, bool on);
  // The same from edit mode, where nothing may move because of it.
  void Switch(Item item, bool on);
  std::uint32_t PartsOf(Item item) const;
  void SetParts(Item item, std::uint32_t parts);

  // The position setting an item starts from. A spot dragged from another one
  // is dropped.
  void SetBase(Item item, const std::string& base);
  void Move(Item item, const Rect& to);
  // Until it is moved again, the item grows and shrinks from `from`, away from
  // its `corner` or without one its middle.
  void Hold(Item item, const Rect& from, std::optional<Corner> corner);
  // Ends that. A picture still being drawn at the last size is held too.
  void Settle(Item item);
  void Reset();
  // Writes on another thread: the input thread also renders, and the write
  // waits for the disk.
  void SaveChanges();
  void FinishSaving();

  // It fades out after the last look, still drawn but taking no input.
  void Edit(std::optional<EditLook> look);
  std::optional<Rect> ToolbarRect() const;
  std::optional<Rect> CardRect() const;
  std::optional<Point> CornerOf(Item item, Corner corner) const;

  void NoteView(std::uint32_t pixel_width, std::uint32_t pixel_height,
                float scale) override;
  std::shared_ptr<const graphics::OverlayFrame> Frame() const override {
    return frame_.load();
  }

  bool editing() const { return editing_.load(std::memory_order_relaxed); }
  bool moved(Item item) const { return Has(moved_, item); }
  bool on(Item item) const { return Has(on_, item); }
  // Frames since the first overlay attached.
  std::uint64_t presented() const {
    return presented_.load(std::memory_order_relaxed);
  }
  // Zero until the first of those frames.
  std::uint32_t width() const {
    return static_cast<std::uint32_t>(view_.load(std::memory_order_relaxed) >>
                                      32);
  }
  std::uint32_t height() const {
    return static_cast<std::uint32_t>(view_.load(std::memory_order_relaxed));
  }
  float scale() const;
  float panel_scale() const { return PanelScale(scale(), height()); }

 private:
  struct Shown {
    graphics::OverlayLayer layer;
    std::shared_ptr<const graphics::OverlayBitmap> solid;
    float radius = 0.0F;
    std::string_view name;
    std::shared_ptr<Live> live;
    Border border;
    float solidity = 0.0F;
    float presence = 1.0F;
    std::shared_ptr<const graphics::OverlayBitmap> slot;
    graphics::OverlayLayer slot_layer;
    float slot_shown = 0.0F;
    float slot_bright = 0.0F;
    bool corner = false;
  };

  struct Held {
    Spot spot;
    bool settled = false;
  };

  struct Writer {
    std::mutex lock;
    std::optional<Saved> next;
    bool busy = false;
  };

  struct Fading {
    graphics::OverlayLayer layer;
    float shown = 0.0F;
  };

  static bool Has(const std::atomic<std::uint32_t>& items, Item item) {
    return ((items.load(std::memory_order_relaxed) >>
             static_cast<unsigned>(item)) &
            1U) != 0;
  }

  Stack() = default;
  void Detach(std::uint64_t id);
  // The rest need `lock_`.
  void Rebuild();
  void DrawEditor(graphics::OverlayFrame& frame);
  void Animate();
  void StartAnimating();
  Rect Placed(std::size_t item) const;
  Rect Started(std::size_t item) const;
  bool TurnOn(Item item, bool on);
  std::optional<Rect> PlacedToolbar() const;
  std::optional<Rect> PlacedCard() const;
  std::optional<Point> PlacedCorner(std::size_t item, Corner corner) const;
  void Rest(std::size_t item);
  void NoteSaved();
  void Write();
  void Tell() const;

  std::atomic<std::uint64_t> presented_{0};
  std::atomic<std::uint64_t> view_{0};
  std::atomic<std::uint32_t> scale_{0};
  std::atomic<bool> editing_{false};
  std::atomic<bool> animating_{false};
  std::atomic<bool> stirred_{false};
  std::atomic<std::uint32_t> moved_{0};
  std::atomic<std::uint32_t> on_{(1U << kItemCount) - 1U};
  SharedSlot<const graphics::OverlayFrame> frame_;

  mutable std::mutex lock_;
  std::array<Shown, kItemCount> items_{};
  std::array<std::string, kItemCount> bases_{};
  Saved saved_;
  std::array<std::optional<Held>, kItemCount> held_{};
  bool unwritten_ = false;  // a place that changed after its save
  std::filesystem::path file_;
  std::shared_ptr<Writer> writer_ = std::make_shared<Writer>();
  std::future<void> saving_;

  std::optional<EditLook> edit_;
  float open_ = 0.0F;
  Fading toolbar_;
  Fading card_;
  Fading grip_;
  std::array<Fading, kGlowCount>
      glows_{};  // the current one, then the one it took over from
  std::chrono::steady_clock::time_point stepped_at_;

  std::map<std::uint64_t, std::function<void()>> attached_;
  std::uint64_t last_id_ = 0;
};

}  // namespace nightcap::overlay

#endif  // NIGHTCAP_OVERLAY_STACK_H_
