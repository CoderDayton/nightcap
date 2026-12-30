#include "overlay/spot.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace nightcap::overlay {
namespace {

std::pair<Edge, float> Along(std::int32_t at, std::uint32_t size,
                             std::uint32_t view, float scale) {
  const double middle = at + size / 2.0;
  const auto points = [&](double pixels) {
    return static_cast<float>(pixels / static_cast<double>(scale));
  };
  if (middle < view / 3.0) return {Edge::kNear, points(at)};
  if (middle > view * 2.0 / 3.0)
    return {Edge::kFar, points(static_cast<double>(view) - at - size)};
  return {Edge::kMiddle, points(middle - view / 2.0)};
}

std::int32_t Back(Edge edge, float points, std::uint32_t size,
                  std::uint32_t view, float scale) {
  const double pixels =
      static_cast<double>(points) * static_cast<double>(scale);
  double at = pixels;
  if (edge == Edge::kFar) at = static_cast<double>(view) - size - pixels;
  if (edge == Edge::kMiddle)
    at = (static_cast<double>(view) - size) / 2.0 + pixels;
  const double room = std::max(0.0, static_cast<double>(view) - size);
  return static_cast<std::int32_t>(std::lround(std::clamp(at, 0.0, room)));
}

}  // namespace

Spot SpotOf(const Rect& item, Size view, float scale) {
  const auto [x_edge, x] = Along(item.x, item.width, view.width, scale);
  const auto [y_edge, y] = Along(item.y, item.height, view.height, scale);
  return Spot{x_edge, x, y_edge, y, {}};
}

Spot SpotHolding(const Rect& item, std::optional<Corner> corner, Size view,
                 float scale) {
  if (!corner) {
    const auto off_middle = [&](std::int32_t at, std::uint32_t size,
                                std::uint32_t whole) {
      return static_cast<float>((at + size / 2.0 - whole / 2.0) /
                                static_cast<double>(scale));
    };
    return Spot{Edge::kMiddle,
                off_middle(item.x, item.width, view.width),
                Edge::kMiddle,
                off_middle(item.y, item.height, view.height),
                {}};
  }
  const bool right =
      corner == Corner::kTopRight || corner == Corner::kBottomRight;
  const bool bottom =
      corner == Corner::kBottomLeft || corner == Corner::kBottomRight;
  const auto far_off = [](std::uint32_t whole, std::int32_t at,
                          std::uint32_t size) {
    return static_cast<float>(static_cast<std::int64_t>(whole) - at - size);
  };
  return Spot{right ? Edge::kFar : Edge::kNear,
              (right ? far_off(view.width, item.x, item.width)
                     : static_cast<float>(item.x)) /
                  scale,
              bottom ? Edge::kFar : Edge::kNear,
              (bottom ? far_off(view.height, item.y, item.height)
                      : static_cast<float>(item.y)) /
                  scale,
              {}};
}

Rect PlaceAt(const Spot& spot, Size item, Size view, float scale) {
  return Rect{Back(spot.x_edge, spot.x, item.width, view.width, scale),
              Back(spot.y_edge, spot.y, item.height, view.height, scale),
              item.width, item.height};
}

}  // namespace nightcap::overlay
