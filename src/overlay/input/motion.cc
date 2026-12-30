#include "overlay/input/motion.h"

#include <algorithm>
#include <cmath>
#include <vector>

#include "overlay/fade.h"

namespace nightcap::overlay {
namespace {

constexpr float kShowSeconds = 0.2F;
constexpr float kLetGoSeconds = 0.14F;
constexpr float kPullSeconds = 0.09F;
constexpr float kFollowSeconds = 0.028F;
// Mouse travel within kPullSeconds that takes the dot three quarters of the way
// out.
constexpr float kFullPull = 60.0F;
constexpr float kFarthestPull = 2.5F;
constexpr float kAtRest = 0.01F;

}  // namespace

bool LiveKeys::MoveDot(float seconds, float x, float y) {
  Point& pull = pose_->pull;
  Point& dot = pose_->dot;
  pull.x += x / kFullPull;
  pull.y += y / kFullPull;
  const float far = std::hypot(pull.x, pull.y);
  if (far > kFarthestPull) {
    pull.x *= kFarthestPull / far;
    pull.y *= kFarthestPull / far;
  }
  const float length = std::hypot(pull.x, pull.y);
  const float bent = length > 0.0F ? std::tanh(length) / length : 0.0F;
  const float near = 1.0F - std::exp(-seconds / kFollowSeconds);
  dot.x += (pull.x * bent - dot.x) * near;
  dot.y += (pull.y * bent - dot.y) * near;
  const float left = std::exp(-seconds / kPullSeconds);
  pull.x *= left;
  pull.y *= left;
  if (std::hypot(pull.x, pull.y) > kAtRest ||
      std::hypot(dot.x, dot.y) > kAtRest)
    return true;
  pull = dot = {};
  return false;
}

bool LiveKeys::Step(float seconds, graphics::OverlayPieces& pieces) {
  KeysPose& pose = *pose_;
  const Feed::Taken taken = feed_->Take();
  bool moving = Toward(
      pose.shown, pose.wanted.load(std::memory_order_relaxed) ? 1.0F : 0.0F,
      seconds / kShowSeconds);
  for (std::size_t i = 0; i < kKeyCount; ++i) {
    float& lit = pose.lit[i];
    const std::uint32_t bit = 1U << i;
    if ((taken.tapped & bit) != 0 || (taken.held & bit) != 0) {
      lit = 1.0F;
      // A tap shorter than a frame is already over: it still has to fade.
      moving |= (taken.held & bit) == 0;
    } else {
      moving |= Toward(lit, 0.0F, seconds / kLetGoSeconds);
    }
  }
  moving |= MoveDot(seconds, taken.x, taken.y);

  std::array<graphics::OverlayPiece, kKeyCount + 2> next;
  std::size_t count = 0;
  if (pose.shown > 0.0F) {
    const float shown = Eased(pose.shown);
    next[count++] = {0, 0,    picture_.size.width, picture_.size.height, 0,
                     0, shown};
    for (const KeysPicture::Lit& key : picture_.lit) {
      const float lit = pose.lit[static_cast<std::size_t>(key.key)];
      if (lit <= 0.0F) continue;
      next[count] = key.piece;
      next[count++].opacity = Eased(lit) * shown;
    }
    if (picture_.dot) {
      graphics::OverlayPiece& dot = next[count++] = *picture_.dot;
      dot.x +=
          static_cast<std::int32_t>(std::lround(pose.dot.x * picture_.reach));
      dot.y +=
          static_cast<std::int32_t>(std::lround(pose.dot.y * picture_.reach));
      dot.opacity = shown;
    }
  }
  if (pieces == nullptr || !std::equal(pieces->begin(), pieces->end(),
                                       next.begin(), next.begin() + count)) {
    pieces = std::make_shared<const std::vector<graphics::OverlayPiece>>(
        next.begin(), next.begin() + count);
  }
  return moving;
}

}  // namespace nightcap::overlay
