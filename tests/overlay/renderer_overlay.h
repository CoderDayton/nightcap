#ifndef NIGHTCAP_TESTS_OVERLAY_RENDERER_OVERLAY_H_
#define NIGHTCAP_TESTS_OVERLAY_RENDERER_OVERLAY_H_

#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <memory>
#include <vector>

#include "overlay/source.h"

// What both renderers must draw the same.
namespace nightcap::test_support {

class FakeOverlay final : public graphics::OverlaySource {
 public:
  void NoteView(std::uint32_t, std::uint32_t, float) override { ++views; }
  std::shared_ptr<const graphics::OverlayFrame> Frame()
      const override {
    return frame;
  }

  std::shared_ptr<graphics::OverlayFrame> frame =
      std::make_shared<graphics::OverlayFrame>();
  int views = 0;
};

// Red, green, blue and white, left to right and top to bottom.
inline std::shared_ptr<const graphics::OverlayBitmap> FourPixels() {
  auto bitmap = std::make_shared<graphics::OverlayBitmap>();
  bitmap->id = 1;
  bitmap->width = 2;
  bitmap->height = 2;
  bitmap->rgba = {255, 0, 0,   255, 0,   255, 0,   255,
                  0,   0, 255, 255, 255, 255, 255, 255};
  return bitmap;
}

// Half see-through at (10, 10), stretched at (40, 10), and at (70, 10) its
// white pixel, then its green one half see-through.
inline std::shared_ptr<FakeOverlay> TestOverlay() {
  auto source = std::make_shared<FakeOverlay>();
  graphics::OverlayFrame& frame = *source->frame;
  frame.count = 3;
  frame.layers[0].bitmap = FourPixels();
  frame.layers[0].x = 10;
  frame.layers[0].y = 10;
  frame.layers[0].opacity = 0.5F;
  frame.layers[1].bitmap = FourPixels();
  frame.layers[1].x = 40;
  frame.layers[1].y = 10;
  frame.layers[1].width = 20;
  frame.layers[1].height = 10;
  graphics::OverlayPiece white, green;
  white.from_x = 1;
  white.from_y = 1;
  white.width = white.height = 1;
  green.from_x = 1;
  green.width = green.height = 1;
  green.x = 3;
  green.y = 2;
  green.opacity = 0.5F;
  frame.layers[2].bitmap = FourPixels();
  frame.layers[2].x = 70;
  frame.layers[2].y = 10;
  frame.layers[2].width = 5;
  frame.layers[2].height = 5;
  frame.layers[2].pieces =
      std::make_shared<const std::vector<graphics::OverlayPiece>>(
          std::vector<graphics::OverlayPiece>{white, green});
  return source;
}

using Rgba = std::array<std::uint8_t, 4>;

// Over solid blue.
template <typename PixelAt>
void ExpectTestOverlay(PixelAt&& at) {
  const Rgba blue{0, 0, 255, 255};
  const Rgba half_red = at(10, 10);
  EXPECT_NEAR(half_red[0], 128, 2);
  EXPECT_NEAR(half_red[2], 127, 2);
  EXPECT_EQ(half_red[3], 255);
  EXPECT_NEAR(at(11, 10)[1], 128, 2);
  EXPECT_EQ(at(12, 10), blue);
  EXPECT_EQ(at(9, 10), blue);

  EXPECT_EQ(at(40, 10), (Rgba{255, 0, 0, 255}));
  EXPECT_EQ(at(41, 10), (Rgba{0, 255, 0, 255}));
  EXPECT_EQ(at(59, 10), (Rgba{0, 255, 0, 255})) << "the last column";
  EXPECT_EQ(at(59, 19), (Rgba{255, 255, 255, 255})) << "the last row";
  EXPECT_EQ(at(60, 10), blue);
  EXPECT_EQ(at(59, 20), blue);

  EXPECT_EQ(at(70, 10), (Rgba{255, 255, 255, 255}));
  EXPECT_EQ(at(71, 10), blue);
  EXPECT_NEAR(at(73, 12)[1], 128, 2);
  EXPECT_NEAR(at(73, 12)[2], 127, 2);
}

}  // namespace nightcap::test_support

#endif  // NIGHTCAP_TESTS_OVERLAY_RENDERER_OVERLAY_H_
