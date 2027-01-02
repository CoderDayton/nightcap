#ifndef NIGHTCAP_OVERLAY_INPUT_PICTURE_H_
#define NIGHTCAP_OVERLAY_INPUT_PICTURE_H_

#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

#include "overlay/canvas.h"
#include "overlay/input/keys.h"
#include "overlay/input/style.h"
#include "overlay/source.h"
#include "overlay/spot.h"

namespace nightcap::overlay {

struct KeysLook {
  KeyStyle style = KeyStyle::kKeycaps;
  KeyPreset preset = KeyPreset::kAction;
  MouseParts mouse = MouseParts::kMovement;
  float scale = 1.0F;  // pixels per point
  float opacity = 0.75F;
  Letters letters = CurrentLetters();
  friend bool operator==(const KeysLook& a, const KeysLook& b) {
    return a.style == b.style &&
           a.preset == b.preset &&
           a.mouse == b.mouse &&
           a.scale == b.scale &&
           a.opacity == b.opacity &&
           a.letters == b.letters;
  }
  friend bool operator!=(const KeysLook& a, const KeysLook& b) {
    return !(a == b);
  }
};

// Every key at rest and, beside that in the same bitmap, every key lit. Showing
// it takes one upload; from then on a press only adds a piece.
struct KeysPicture {
  struct Lit {
    Key key = Key::kW;
    graphics::OverlayPiece piece;
  };

  std::shared_ptr<const graphics::OverlayBitmap> bitmap;
  std::shared_ptr<const graphics::OverlayBitmap> solid;
  Size size;
  float radius = 0.0F;
  std::vector<Lit> lit;
  std::optional<graphics::OverlayPiece> dot;
  float reach = 0.0F;
};

// Nothing without a font. `id` is the bitmap's; the solid one takes the next.
std::optional<KeysPicture> PaintKeys(const KeysLook& look,
                                     const TextDrawer& text, std::uint64_t id);

}  // namespace nightcap::overlay

#endif  // NIGHTCAP_OVERLAY_INPUT_PICTURE_H_
