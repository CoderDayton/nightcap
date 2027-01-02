#include "overlay/slot.h"

#include <algorithm>
#include <cmath>

namespace nightcap::overlay {
namespace {

constexpr Color kInk{0xff, 0xff, 0xff, 1.0F};
constexpr float kStroke = 1.5F;
constexpr float kDash = 6.0F;
constexpr float kGap = 5.0F;
constexpr float kText = 13.0F;
constexpr float kSmallestText = 10.0F;
constexpr float kPlus = 4.5F;
constexpr float kPlusStroke = 1.75F;
constexpr float kPlusGap = 8.0F;
constexpr float kPadding = 10.0F;

}  // namespace

std::shared_ptr<const graphics::OverlayBitmap> Slot::Paint(
    const SlotLook& look, const TextDrawer& text, std::uint64_t id) {
  if (drawn_ == look) return bitmap_;
  drawn_ = look;
  const float wide = static_cast<float>(look.size.width),
              high = static_cast<float>(look.size.height);
  const float scale = look.scale, stroke = std::max(1.0F, kStroke * scale);
  Canvas canvas(look.size.width, look.size.height);
  canvas.Dashes({0.0F, 0.0F}, {wide, high}, look.radius, stroke, kDash * scale,
                kGap * scale, kInk);

  const float arm = std::min(kPlus * scale, high / 4.0F),
              lead = 2.0F * arm + kPlusGap * scale;
  const float room = wide - 2.0F * kPadding * scale - lead;
  std::optional<TextMask> name;
  for (float size = kText; size >= kSmallestText && !name; size -= 1.0F) {
    name = text(look.name, size * scale);
    if (!name) break;
    if (static_cast<float>(name->width) > room ||
        static_cast<float>(name->height) > high)
      name.reset();
  }
  const float middle = high / 2.0F;
  const float left =
      name ? (wide - lead - static_cast<float>(name->width)) / 2.0F
           : wide / 2.0F - arm;
  const Point plus{left + arm, middle};
  canvas.Line({plus.x - arm, middle}, {plus.x + arm, middle},
              kPlusStroke * scale, kInk);
  canvas.Line({plus.x, middle - arm}, {plus.x, middle + arm},
              kPlusStroke * scale, kInk);
  if (name) canvas.Text(*name, left + lead, middle, kInk);
  bitmap_ = canvas.Take(id);
  return bitmap_;
}

}  // namespace nightcap::overlay
