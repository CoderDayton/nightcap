#ifndef NIGHTCAP_OVERLAY_INPUT_MOTION_H_
#define NIGHTCAP_OVERLAY_INPUT_MOTION_H_

#include <array>
#include <atomic>
#include <memory>

#include "overlay/input/feed.h"
#include "overlay/input/pad.h"
#include "overlay/input/picture.h"
#include "overlay/stack.h"

namespace nightcap::overlay {

// How lit each key is and where the dot is. It outlives a picture, so changing
// the size doesn't let go of a held key.
struct KeysPose {
  std::atomic<bool> wanted{false};
  // The rest is only touched while the stack steps.
  float shown = 0.0F;
  std::array<float, kKeyCount> lit{};
  std::array<float, kPadKeyCount> pad{};
  Point pull;  // what the mouse did lately, dying down
  Point dot;   // from its rest, 0 to 1 of its reach
};

class LiveKeys final : public Live {
 public:
  LiveKeys(KeysPicture picture, std::shared_ptr<KeysPose> pose,
           std::shared_ptr<Feed> feed)
      : picture_(std::move(picture)),
        pose_(std::move(pose)),
        feed_(std::move(feed)) {}

  bool Step(float seconds, graphics::OverlayPieces& pieces) override;

 private:
  bool MoveDot(float seconds, float x, float y);

  KeysPicture picture_;
  std::shared_ptr<KeysPose> pose_;
  std::shared_ptr<Feed> feed_;
};

class LivePad final : public Live {
 public:
  LivePad(PadPicture picture, std::shared_ptr<KeysPose> pose,
          std::shared_ptr<Feed> feed)
      : picture_(std::move(picture)),
        pose_(std::move(pose)),
        feed_(std::move(feed)) {}

  bool Step(float seconds, graphics::OverlayPieces& pieces) override;

 private:
  PadPicture picture_;
  std::shared_ptr<KeysPose> pose_;
  std::shared_ptr<Feed> feed_;
};

}  // namespace nightcap::overlay

#endif  // NIGHTCAP_OVERLAY_INPUT_MOTION_H_
