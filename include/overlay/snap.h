#ifndef NIGHTCAP_OVERLAY_SNAP_H_
#define NIGHTCAP_OVERLAY_SNAP_H_

#include <cstdint>
#include <optional>
#include <vector>

namespace nightcap::overlay {

// All along one axis, in pixels.
struct Neighbour {
  std::int32_t at = 0;
  std::uint32_t size = 0;
  bool beside = false;  // level with the item on the other axis, so they can
                        // sit next to each other
};

struct Snapped {
  std::int32_t at = 0;
  std::optional<std::int32_t> guide;  // the line it lined up with
  friend bool operator==(const Snapped& a, const Snapped& b) {
    return a.at == b.at &&
           a.guide == b.guide;
  }
  friend bool operator!=(const Snapped& a, const Snapped& b) {
    return !(a == b);
  }
};

// To the middle and the margins of the view and to the other items, whichever
// is closest, or with `grid` to the grid.
Snapped Snap(std::int32_t at, std::uint32_t size, std::uint32_t view,
             float scale, bool grid, const std::vector<Neighbour>& others);

}  // namespace nightcap::overlay

#endif  // NIGHTCAP_OVERLAY_SNAP_H_
