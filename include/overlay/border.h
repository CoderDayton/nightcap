#ifndef NIGHTCAP_OVERLAY_BORDER_H_
#define NIGHTCAP_OVERLAY_BORDER_H_

#include <cstdint>
#include <memory>

#include "overlay/source.h"
#include "overlay/spot.h"

namespace nightcap::overlay {

// An item's border: thin and faint while the pointer is over it, popping out in
// full while it is dragged.
class Border {
 public:
  void Set(bool hovered, bool held) {
    hovered_ = hovered;
    held_ = held;
  }

  // False once it has settled.
  bool Step(float seconds);

  // No bitmap while it is away. `radius` is the item's own corner radius, in
  // pixels.
  graphics::OverlayLayer Around(const Rect& item, float radius, float scale);

 private:
  bool hovered_ = false;
  bool held_ = false;
  float hover_ = 0.0F;  // 0 to 1, as is `out_`
  float out_ = 0.0F;
  float drawn_thickness_ = 0.0F;
  float drawn_radius_ = 0.0F;
  Size drawn_size_;
  std::uint64_t ids_ = 0;
  std::shared_ptr<const graphics::OverlayBitmap> bitmap_;
};

}  // namespace nightcap::overlay

#endif  // NIGHTCAP_OVERLAY_BORDER_H_
