#include "overlay/snap.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>

#include "overlay/grid.h"

namespace nightcap::overlay {
namespace {

constexpr float kReach = 10.0F;
constexpr float kMargin = 24.0F;
constexpr float kGap = 8.0F;

}  // namespace

Snapped Snap(std::int32_t at, std::uint32_t size, std::uint32_t view,
             float scale, bool grid, const std::vector<Neighbour>& others) {
  const auto pixels = [&](float points) {
    return static_cast<std::int32_t>(std::lround(points * scale));
  };
  const auto wide = static_cast<std::int32_t>(size),
             whole = static_cast<std::int32_t>(view);
  const std::int32_t room = std::max(0, whole - wide);
  if (grid) {
    const std::int32_t to = SnapToGrid(at, size, view, scale);
    return {to, std::abs(to - room / 2) <= 1 ? std::optional(whole / 2)
                                             : std::nullopt};
  }
  Snapped best{std::clamp(at, 0, room), std::nullopt};
  std::int32_t closest = pixels(kReach) + 1;
  const auto offer = [&](std::int32_t to, std::optional<std::int32_t> guide) {
    const std::int32_t away = std::abs(at - to);
    if (away >= closest || to < 0 || to > room) return;
    closest = away;
    best = {to, guide};
  };
  const std::int32_t margin = std::min(pixels(kMargin), room / 2),
                     gap = pixels(kGap);
  offer(room / 2, whole / 2);
  offer(margin, std::nullopt);
  offer(room - margin, std::nullopt);
  for (const Neighbour& other : others) {
    const auto long_ = static_cast<std::int32_t>(other.size);
    offer(other.at, other.at);
    offer(other.at + long_ - wide, other.at + long_);
    offer(other.at + (long_ - wide) / 2, other.at + long_ / 2);
    if (!other.beside) continue;
    offer(other.at + long_ + gap, std::nullopt);
    offer(other.at - wide - gap, std::nullopt);
  }
  return best;
}

}  // namespace nightcap::overlay
