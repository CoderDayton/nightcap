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

// How lit each one is. True while any fades.
template <std::size_t kCount>
bool Light(std::array<float, kCount>& all, std::uint32_t held, std::uint32_t tapped,
           float seconds) {
  bool moving = false;
  for (std::size_t i = 0; i < all.size(); ++i) {
    const std::uint32_t bit = 1U << i;
    if (((tapped | held) & bit) != 0) {
      all[i] = 1.0F;
      // A tap shorter than a frame is already over: it still has to fade.
      moving |= (held & bit) == 0;
    } else {
      moving |= Toward(all[i], 0.0F, seconds / kLetGoSeconds);
    }
  }
  return moving;
}

bool Show(KeysPose& pose, float seconds) {
  return Toward(pose.shown,
                pose.wanted.load(std::memory_order_relaxed) ? 1.0F : 0.0F,
                seconds / kShowSeconds);
}

// Unchanged pieces stay the same object, which the stack takes as nothing to
// redraw.
void Replace(graphics::OverlayPieces& pieces,
             const graphics::OverlayPiece* next, std::size_t count) {
  if (pieces != nullptr &&
      std::equal(pieces->begin(), pieces->end(), next, next + count)) {
    return;
  }
  pieces = std::make_shared<const std::vector<graphics::OverlayPiece>>(
      next, next + count);
}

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
  pose.pad.fill(0.0F);
  bool moving = Show(pose, seconds);
  moving |= Light(pose.lit, taken.held, taken.tapped, seconds);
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
  Replace(pieces, next.data(), count);
  return moving;
}

bool LivePad::Step(float seconds, graphics::OverlayPieces& pieces) {
  KeysPose& pose = *pose_;
  const Feed::TakenPad taken = feed_->TakePad();
  pose.lit.fill(0.0F);
  pose.pull = pose.dot = {};
  bool moving = Show(pose, seconds);
  moving |= Light(pose.pad, taken.now.held, taken.tapped, seconds);

  std::array<graphics::OverlayPiece, 2 * kPadKeyCount + 1> next;
  std::size_t count = 0;
  if (pose.shown > 0.0F) {
    const float shown = Eased(pose.shown);
    const auto add = [&](const graphics::OverlayPiece& piece, float opacity) {
      if (opacity <= 0.0F) return;
      next[count] = piece;
      next[count++].opacity = opacity * shown;
    };
    const auto lit = [&](PadKey key) {
      return Eased(pose.pad[static_cast<std::size_t>(key)]);
    };
    add({0, 0, picture_.size.width, picture_.size.height, 0, 0}, 1.0F);
    for (const PadPicture::Part& part : picture_.loose)
      add(part.piece, 1.0F - lit(part.key));
    for (const PadPicture::Part& part : picture_.lit)
      add(part.piece, lit(part.key));
    for (std::size_t i = 0; i < picture_.sticks.size(); ++i) {
      PadPicture::Stick stick = picture_.sticks[i];
      const auto along = [&](std::size_t axis, float reach) {
        return static_cast<std::int32_t>(
            std::lround(static_cast<float>(taken.now.sticks[i * 2 + axis]) /
                        32767.0F * reach));
      };
      const std::int32_t x = along(0, stick.reach.x),
                         y = along(1, stick.reach.y);
      for (graphics::OverlayPiece* piece : {&stick.rest, &stick.pressed}) {
        piece->x += x;
        piece->y += y;
      }
      const float pressed =
          lit(i == 0 ? PadKey::kLeftStick : PadKey::kRightStick);
      add(stick.rest, 1.0F - pressed);
      add(stick.pressed, pressed);
    }
  }
  Replace(pieces, next.data(), count);
  return moving;
}

}  // namespace nightcap::overlay
