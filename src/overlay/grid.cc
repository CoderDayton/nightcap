#include "overlay/grid.h"

#include <algorithm>
#include <cmath>

namespace nightcap::overlay {
namespace {

constexpr double kCell = 24.0;

}

std::int32_t SnapToGrid(std::int32_t at, std::uint32_t size, std::uint32_t view,
                        float scale) {
  const double middle = at + size / 2.0;
  double hold = size / 2.0;
  if (middle < view / 3.0) hold = 0.0;
  if (middle > view * 2.0 / 3.0) hold = size;
  const double cell = kCell * static_cast<double>(scale);
  const double line =
      view / 2.0 + std::round((at + hold - view / 2.0) / cell) * cell;
  const auto snapped = static_cast<std::int32_t>(std::lround(line - hold));
  return std::clamp(snapped, 0,
                    std::max(0, static_cast<std::int32_t>(view) -
                                    static_cast<std::int32_t>(size)));
}

}  // namespace nightcap::overlay
