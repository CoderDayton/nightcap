#include <algorithm>

#include "overlay/source.h"

namespace nightcap::graphics {
namespace {

constexpr std::uint32_t kExtentStep = 64;

std::uint32_t RoundUp(std::uint32_t value) {
  const std::uint32_t at_least = std::max(value, kExtentStep);
  return (at_least + kExtentStep - 1) / kExtentStep * kExtentStep;
}

}  // namespace

bool UsableBitmap(const OverlayBitmap* bitmap) {
  return bitmap != nullptr && bitmap->width > 0 && bitmap->height > 0 &&
         bitmap->rgba.size() >= std::size_t{bitmap->width} * bitmap->height * 4;
}

LayerAction PlanLayer(const LayerTexture& have, const OverlayBitmap& next,
                      std::uint32_t format) {
  if (have.format != format || have.width < next.width ||
      have.height < next.height)
    return LayerAction::kRecreate;
  return next.id != 0 && have.id == next.id ? LayerAction::kKeep
                                            : LayerAction::kUpload;
}

LayerExtent GrownExtent(std::uint32_t width, std::uint32_t height) {
  return {RoundUp(width), RoundUp(height)};
}

std::optional<LayerClip> ClipLayer(const OverlayLayer& layer,
                                   std::uint32_t view_width,
                                   std::uint32_t view_height) {
  if (!UsableBitmap(layer.bitmap.get()) || !(layer.opacity > 0.0F) ||
      DrawCount(layer) == 0)
    return std::nullopt;
  const std::uint32_t width =
      layer.width != 0 ? layer.width : layer.bitmap->width;
  const std::uint32_t height =
      layer.height != 0 ? layer.height : layer.bitmap->height;
  const std::int64_t left = std::max<std::int64_t>(layer.x, 0);
  const std::int64_t top = std::max<std::int64_t>(layer.y, 0);
  const std::int64_t right =
      std::min<std::int64_t>(std::int64_t{layer.x} + width, view_width);
  const std::int64_t bottom =
      std::min<std::int64_t>(std::int64_t{layer.y} + height, view_height);
  if (right <= left || bottom <= top) return std::nullopt;
  return LayerClip{static_cast<std::int32_t>(left),
                   static_cast<std::int32_t>(top),
                   static_cast<std::uint32_t>(right - left),
                   static_cast<std::uint32_t>(bottom - top)};
}

std::optional<LayerDraw> DrawAt(const OverlayLayer& layer,
                                const LayerClip& clip, std::size_t index) {
  const auto wide = static_cast<std::int32_t>(layer.bitmap->width);
  const auto high = static_cast<std::int32_t>(layer.bitmap->height);
  if (layer.pieces == nullptr)
    return LayerDraw{clip, layer.x, layer.y, wide - 1, high - 1, layer.opacity};
  const OverlayPiece& piece = (*layer.pieces)[index];
  const float opacity = layer.opacity * piece.opacity;
  const auto piece_wide = static_cast<std::int32_t>(piece.width),
             piece_high = static_cast<std::int32_t>(piece.height);
  const std::int32_t x = layer.x + piece.x, y = layer.y + piece.y;
  const std::int32_t left = std::max(x, clip.left), top = std::max(y, clip.top);
  const std::int32_t right = std::min(
      x + piece_wide, clip.left + static_cast<std::int32_t>(clip.width));
  const std::int32_t bottom = std::min(
      y + piece_high, clip.top + static_cast<std::int32_t>(clip.height));
  if (!(opacity > 0.0F) || right <= left || bottom <= top) return std::nullopt;
  return LayerDraw{{left, top, static_cast<std::uint32_t>(right - left),
                    static_cast<std::uint32_t>(bottom - top)},
                   x - piece.from_x,
                   y - piece.from_y,
                   std::min(piece.from_x + piece_wide, wide) - 1,
                   std::min(piece.from_y + piece_high, high) - 1,
                   opacity};
}

}  // namespace nightcap::graphics
