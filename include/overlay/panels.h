#ifndef NIGHTCAP_OVERLAY_PANELS_H_
#define NIGHTCAP_OVERLAY_PANELS_H_

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "overlay/canvas.h"
#include "overlay/controls.h"
#include "overlay/saved.h"
#include "overlay/spot.h"

namespace nightcap::overlay {

// Each option on a card is a button of its own, from kFirstOption up in the
// order of Card::options.
enum class Button : std::uint8_t {
  kNone,
  kReset,
  kClose,
  kSwitch,
  kSize,
  kOpacity,
  kGrip,
  kFirstOption
};
inline constexpr std::size_t kButtonCount = 8;

struct ToolbarLook {
  float scale = 1.0F;
  bool nothing_on = false;
  bool pulling = false;
  std::string key;  // the one that closes edit mode, named under the X
};

// Rectangles are inside the bitmap.
struct Toolbar {
  std::shared_ptr<const graphics::OverlayBitmap> bitmap;
  Rect reset;
  Rect close;
  Point cross;
};

struct CardLook {
  float scale = 1.0F;
  std::string name;
  Style style;
  std::vector<Choice> choices;
  friend bool operator==(const CardLook& a, const CardLook& b) {
    return a.scale == b.scale &&
           a.name == b.name &&
           a.style == b.style &&
           a.choices == b.choices;
  }
  friend bool operator!=(const CardLook& a, const CardLook& b) {
    return !(a == b);
  }
};

struct Card {
  struct Option {
    Rect at;
    std::size_t choice = 0;
    std::size_t option = 0;
    bool is_switch = false;
  };

  std::shared_ptr<const graphics::OverlayBitmap> bitmap;
  Rect toggle;
  std::vector<Option> options;
  Rect size;
  Rect opacity;
  Point size_knob;
  Point opacity_knob;
  float track = 0.0F;
  float track_length = 0.0F;
};

float SizeAt(float along);  // 0 to 1 along its slider
float AlongSize(float size);

// Edit mode's own pictures. Without a font they have no bitmap.
class Panels {
 public:
  explicit Panels(TextDrawer text) : text_(std::move(text)) {}

  Toolbar PaintToolbar(const ToolbarLook& look);
  Card PaintCard(const CardLook& look);
  std::shared_ptr<const graphics::OverlayBitmap> PaintGrip(float scale);
  std::shared_ptr<const graphics::OverlayBitmap> PaintGlow(Button button,
                                                           float scale);

 private:
  std::shared_ptr<const graphics::OverlayBitmap> PaintDot(float size,
                                                          float scale);

  TextDrawer text_;
  std::uint64_t ids_ = 0;
};

}  // namespace nightcap::overlay

#endif  // NIGHTCAP_OVERLAY_PANELS_H_
