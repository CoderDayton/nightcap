#ifndef NIGHTCAP_OVERLAY_SLOT_H_
#define NIGHTCAP_OVERLAY_SLOT_H_

#include <cstdint>
#include <memory>
#include <optional>
#include <string>

#include "overlay/canvas.h"

namespace nightcap::overlay {

struct SlotLook {
  Size size;  // of the item, in pixels
  float radius = 0.0F;
  float scale = 1.0F;
  std::string name;
  friend bool operator==(const SlotLook& a, const SlotLook& b) {
    return a.size == b.size &&
           a.radius == b.radius &&
           a.scale == b.scale &&
           a.name == b.name;
  }
  friend bool operator!=(const SlotLook& a, const SlotLook& b) {
    return !(a == b);
  }
};

// What edit mode shows where an item that is off would be: a dashed outline
// with a plus and the item's name.
class Slot {
 public:
  // Draws again only when the look changes, and then uses `id`.
  std::shared_ptr<const graphics::OverlayBitmap> Paint(const SlotLook& look,
                                                       const TextDrawer& text,
                                                       std::uint64_t id);

 private:
  std::optional<SlotLook> drawn_;
  std::shared_ptr<const graphics::OverlayBitmap> bitmap_;
};

}  // namespace nightcap::overlay

#endif  // NIGHTCAP_OVERLAY_SLOT_H_
