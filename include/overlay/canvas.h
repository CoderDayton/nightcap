#ifndef NIGHTCAP_OVERLAY_CANVAS_H_
#define NIGHTCAP_OVERLAY_CANVAS_H_

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "overlay/path.h"
#include "overlay/source.h"
#include "overlay/spot.h"

namespace nightcap::overlay {

struct Color {
  std::uint8_t r = 0, g = 0, b = 0;
  float a = 1.0F;
};

struct TextMask {
  std::uint32_t width = 0;
  std::uint32_t height = 0;
  std::vector<std::uint8_t> alpha;
};

// Text as tall as `size`, in pixels. Nothing when there is no font to draw it
// with.
using TextDrawer =
    std::function<std::optional<TextMask>(const std::string& text, float size)>;

// A bitmap drawn from smooth-edged shapes, in pixels.
class Canvas {
 public:
  Canvas(std::uint32_t width, std::uint32_t height);

  void Round(Point from, Point to, float radius, Color color);
  void Outline(Point from, Point to, float radius, float thickness,
               Color color);
  // The same, broken into dashes of about these lengths. They meet evenly all
  // the way round.
  void Dashes(Point from, Point to, float radius, float thickness, float dash,
              float gap, Color color);
  // Takes away what is drawn inside.
  void Carve(Point from, Point to, float radius);
  void Disc(Point center, float radius, Color color);
  void Line(Point from, Point to, float thickness, Color color);
  void Paint(const Path& path, Color color, const Path* only_inside = nullptr);
  // Another canvas on top, with a soft black shadow around what's drawn on it.
  void Stack(const Canvas& layer, float blur, float opacity);
  void Stack(const Canvas& layer);
  // Replaces what is there; `from` has to fit.
  void Copy(const Canvas& from, std::uint32_t left, std::uint32_t top);

  std::uint32_t width() const { return bitmap_->width; }
  std::uint32_t height() const { return bitmap_->height; }
  void Text(const TextMask& text, float left, float middle, Color color);

  std::shared_ptr<const graphics::OverlayBitmap> Take(std::uint64_t id);

 private:
  template <typename Distance>
  void Fill(Point from, Point to, Color color, Distance distance);
  // Calls `draw(x, y, coverage)` on each pixel near the box.
  template <typename Distance, typename Draw>
  void Cover(Point from, Point to, Distance distance, Draw draw);
  void Blend(std::uint32_t x, std::uint32_t y, Color color, float coverage);

  std::shared_ptr<graphics::OverlayBitmap> bitmap_;
};

}  // namespace nightcap::overlay

#endif  // NIGHTCAP_OVERLAY_CANVAS_H_
