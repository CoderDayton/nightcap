#include "overlay/border.h"

#include <algorithm>
#include <cmath>

#include "overlay/fade.h"

namespace nightcap::overlay {
namespace {

constexpr float kThickness = 2.0F;
constexpr float kSeconds = 0.18F;
constexpr float kHoverThickness = 1.5F;
constexpr float kHoverOpacity = 0.55F;
constexpr float kHoverSeconds = 0.12F;
constexpr float kOvershoot = 2.6F;  // peaks a fifth past the full thickness

float Pop(float t) {
  const float back = t - 1.0F;
  return std::max(0.0F, 1.0F + (kOvershoot + 1.0F) * back * back * back +
                            kOvershoot * back * back);
}

std::shared_ptr<const graphics::OverlayBitmap> Ring(Size item, std::int32_t pad,
                                                    float radius,
                                                    float thickness,
                                                    std::uint64_t id) {
  auto ring = std::make_shared<graphics::OverlayBitmap>();
  ring->id = id;
  ring->width = item.width + 2 * static_cast<std::uint32_t>(pad);
  ring->height = item.height + 2 * static_cast<std::uint32_t>(pad);
  ring->rgba.assign(std::size_t{ring->width} * ring->height * 4, 255);
  const float half_x = static_cast<float>(item.width) / 2.0F,
              half_y = static_cast<float>(item.height) / 2.0F;
  const float corner = std::clamp(radius, 0.0F, std::min(half_x, half_y));
  const float middle_x = static_cast<float>(ring->width) / 2.0F,
              middle_y = static_cast<float>(ring->height) / 2.0F;
  for (std::uint32_t y = 0; y < ring->height; ++y) {
    const float dy =
        std::abs(static_cast<float>(y) + 0.5F - middle_y) - half_y + corner;
    for (std::uint32_t x = 0; x < ring->width; ++x) {
      const float dx =
          std::abs(static_cast<float>(x) + 0.5F - middle_x) - half_x + corner;
      const float away = std::hypot(std::max(dx, 0.0F), std::max(dy, 0.0F)) +
                         std::min(std::max(dx, dy), 0.0F) - corner;
      const float cover = std::clamp(thickness - away + 0.5F, 0.0F, 1.0F) *
                          std::clamp(away + 0.5F, 0.0F, 1.0F);
      ring->rgba[(std::size_t{y} * ring->width + x) * 4 + 3] =
          static_cast<std::uint8_t>(std::lround(cover * 255.0F));
    }
  }
  return ring;
}

}  // namespace

bool Border::Step(float seconds) {
  const bool hovering =
      Toward(hover_, hovered_ ? 1.0F : 0.0F, seconds / kHoverSeconds);
  return Toward(out_, held_ ? 1.0F : 0.0F, seconds / kSeconds) || hovering;
}

graphics::OverlayLayer Border::Around(const Rect& item, float radius,
                                      float scale) {
  const float soft = Eased(hover_), out = Pop(out_);
  const float thickness =
      Mix(kHoverThickness * soft, kThickness, out) * scale;
  const float opacity =
      Mix(kHoverOpacity * soft, 1.0F, std::min(out, 1.0F));
  if (thickness <= 0.0F || opacity <= 0.0F) return {};
  const auto pad = static_cast<std::int32_t>(std::ceil(thickness)) + 1;
  if (bitmap_ == nullptr || thickness != drawn_thickness_ ||
      radius != drawn_radius_ || item.width != drawn_size_.width ||
      item.height != drawn_size_.height) {
    drawn_thickness_ = thickness;
    drawn_radius_ = radius;
    drawn_size_ = {item.width, item.height};
    bitmap_ = Ring(drawn_size_, pad, radius, thickness, ++ids_);
  }
  return {bitmap_, item.x - pad, item.y - pad, opacity};
}

}  // namespace nightcap::overlay
