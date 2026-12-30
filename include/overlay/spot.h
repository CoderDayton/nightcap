#ifndef NIGHTCAP_OVERLAY_SPOT_H_
#define NIGHTCAP_OVERLAY_SPOT_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>

namespace nightcap::overlay {

enum class Item : std::uint8_t { kLocation, kStats, kKeys };
inline constexpr std::size_t kItemCount = 3;

struct Size {
  std::uint32_t width = 0;
  std::uint32_t height = 0;
  friend bool operator==(const Size& a, const Size& b) {
    return a.width == b.width &&
           a.height == b.height;
  }
  friend bool operator!=(const Size& a, const Size& b) {
    return !(a == b);
  }
};

struct Point {
  float x = 0.0F;
  float y = 0.0F;
};

struct Rect {
  std::int32_t x = 0;
  std::int32_t y = 0;
  std::uint32_t width = 0;
  std::uint32_t height = 0;

  bool Contains(std::int32_t px, std::int32_t py) const {
    return px >= x && py >= y && px - x < static_cast<std::int64_t>(width) &&
           py - y < static_cast<std::int64_t>(height);
  }
  friend bool operator==(const Rect& a, const Rect& b) {
    return a.x == b.x &&
           a.y == b.y &&
           a.width == b.width &&
           a.height == b.height;
  }
  friend bool operator!=(const Rect& a, const Rect& b) {
    return !(a == b);
  }
};

enum class Corner : std::uint8_t {
  kTopLeft,
  kTopRight,
  kBottomLeft,
  kBottomRight
};

constexpr Corner Opposite(Corner corner) {
  return static_cast<Corner>(3 - static_cast<int>(corner));
}

enum class Edge : std::uint8_t { kNear, kMiddle, kFar };

// Where the player dragged an item: how far it is from the closest edge or
// middle of the view on each axis, in points, so it keeps its place when the
// resolution or the scale changes.
struct Spot {
  Edge x_edge = Edge::kNear;
  float x = 0.0F;
  Edge y_edge = Edge::kNear;
  float y = 0.0F;
  // The position setting it was dragged from. Choosing another in Settings
  // takes the item back.
  std::string base;
  friend bool operator==(const Spot& a, const Spot& b) {
    return a.x_edge == b.x_edge &&
           a.x == b.x &&
           a.y_edge == b.y_edge &&
           a.y == b.y &&
           a.base == b.base;
  }
  friend bool operator!=(const Spot& a, const Spot& b) {
    return !(a == b);
  }
};

using Spots = std::array<std::optional<Spot>, kItemCount>;

Spot SpotOf(const Rect& item, Size view, float scale);
// Keeps `corner`, or without one the middle, where it is while the item changes
// size.
Spot SpotHolding(const Rect& item, std::optional<Corner> corner, Size view,
                 float scale);
Rect PlaceAt(const Spot& spot, Size item, Size view, float scale);

}  // namespace nightcap::overlay

#endif  // NIGHTCAP_OVERLAY_SPOT_H_
