#include "mocktail/graphics/texture_override.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <set>
#include <vector>

namespace mocktail::graphics {
namespace {

RgbaImage Gradient(std::uint32_t width, std::uint32_t height) {
  RgbaImage image;
  image.width = width;
  image.height = height;
  image.pixels.resize(static_cast<std::size_t>(width) * height * 4);
  for (std::uint32_t y = 0; y < height; ++y) {
    for (std::uint32_t x = 0; x < width; ++x) {
      std::uint8_t* pixel = image.pixels.data() + (y * width + x) * 4;
      pixel[0] = static_cast<std::uint8_t>(x * 7);
      pixel[1] = static_cast<std::uint8_t>(y * 11);
      pixel[2] = static_cast<std::uint8_t>(x + y);
      pixel[3] = static_cast<std::uint8_t>(255 - x);
    }
  }
  return image;
}

TEST(TextureOverrideTest, ResampleAveragesSourceBoxes) {
  RgbaImage source;
  source.width = 2;
  source.height = 2;
  source.pixels = {0,   0,   0,   0,    100, 100, 100, 100,
                   200, 200, 200, 200,  100, 100, 100, 100};
  std::uint8_t one[4] = {};
  ResampleRgba(source, 1, 1, one);
  EXPECT_EQ(one[0], 100);
  EXPECT_EQ(one[3], 100);

  std::uint8_t four[16] = {};
  ResampleRgba(source, 2, 2, four);
  EXPECT_EQ(std::vector<std::uint8_t>(four, four + 16), source.pixels);

  RgbaImage single;
  single.width = 1;
  single.height = 1;
  single.pixels = {9, 8, 7, 6};
  std::uint8_t grown[16] = {};
  ResampleRgba(single, 2, 2, grown);
  for (int pixel = 0; pixel < 4; ++pixel) {
    EXPECT_EQ(grown[pixel * 4 + 0], 9);
    EXPECT_EQ(grown[pixel * 4 + 3], 6);
  }

  // 4x4 image with row stride = 16 bytes, but we only resample the top-left 2x2 region
  std::vector<std::uint8_t> padded(4 * 16, 0);
  for (std::uint32_t y = 0; y < 2; ++y) {
    for (std::uint32_t x = 0; x < 2; ++x) {
      padded[y * 16 + x * 4 + 0] = source.pixels[(y * 2 + x) * 4 + 0];
      padded[y * 16 + x * 4 + 1] = source.pixels[(y * 2 + x) * 4 + 1];
      padded[y * 16 + x * 4 + 2] = source.pixels[(y * 2 + x) * 4 + 2];
      padded[y * 16 + x * 4 + 3] = source.pixels[(y * 2 + x) * 4 + 3];
    }
  }
  std::uint8_t strided_four[16] = {};
  ResampleRgba(padded.data(), 2, 2, 16, 2, 2, strided_four);
  EXPECT_EQ(std::vector<std::uint8_t>(strided_four, strided_four + 16),
            source.pixels);
}

// Rounded mean of the source box [x*sw/w, (x+1)*sw/w) per axis, at least one
// texel wide.
std::vector<std::uint8_t> ReferenceBoxResample(const RgbaImage& source,
                                               std::uint32_t width,
                                               std::uint32_t height) {
  std::vector<std::uint8_t> out(static_cast<std::size_t>(width) * height * 4);
  const auto span = [](std::uint32_t i, std::uint32_t from, std::uint32_t to) {
    const std::uint64_t first = static_cast<std::uint64_t>(i) * from / to;
    const std::uint64_t last =
        std::max<std::uint64_t>(first + 1, (i + 1ULL) * from / to);
    return std::pair{first, last};
  };
  for (std::uint32_t y = 0; y < height; ++y) {
    const auto [y0, y1] = span(y, source.height, height);
    for (std::uint32_t x = 0; x < width; ++x) {
      const auto [x0, x1] = span(x, source.width, width);
      for (int channel = 0; channel < 4; ++channel) {
        std::uint64_t sum = 0;
        for (std::uint64_t sy = y0; sy < y1; ++sy) {
          for (std::uint64_t sx = x0; sx < x1; ++sx) {
            sum += source.pixels[(sy * source.width + sx) * 4 + channel];
          }
        }
        const std::uint64_t count = (y1 - y0) * (x1 - x0);
        out[(static_cast<std::size_t>(y) * width + x) * 4 + channel] =
            static_cast<std::uint8_t>((sum + count / 2) / count);
      }
    }
  }
  return out;
}

TEST(TextureOverrideTest, ResampleMatchesBoxFilterForMixedSizes) {
  const std::pair<std::uint32_t, std::uint32_t> sources[] = {
      {1, 1}, {3, 5}, {48, 48}, {60, 33}, {64, 17}};
  const std::pair<std::uint32_t, std::uint32_t> targets[] = {
      {1, 1}, {2, 7}, {5, 3}, {48, 48}, {192, 192}, {240, 132}, {31, 200}};
  for (const auto& [source_width, source_height] : sources) {
    const RgbaImage source = Gradient(source_width, source_height);
    for (const auto& [width, height] : targets) {
      std::vector<std::uint8_t> actual(
          static_cast<std::size_t>(width) * height * 4, 0);
      ResampleRgba(source, width, height, actual.data());
      ASSERT_EQ(actual, ReferenceBoxResample(source, width, height))
          << source_width << "x" << source_height << " -> " << width << "x"
          << height;
    }
  }
}

std::vector<std::uint8_t> Upscale(const RgbaImage& source, std::uint32_t width,
                                  std::uint32_t height) {
  std::vector<std::uint8_t> out(static_cast<std::size_t>(width) * height * 4);
  UpscaleRgba(source.pixels.data(), source.width, source.height,
              static_cast<std::size_t>(source.width) * 4, width, height,
              out.data());
  return out;
}

RgbaImage Filled(std::uint32_t width, std::uint32_t height) {
  RgbaImage image;
  image.width = width;
  image.height = height;
  image.pixels.resize(static_cast<std::size_t>(width) * height * 4);
  return image;
}

// Pixel-art style edges between two flat colours stay hard.
TEST(TextureOverrideTest, UpscaleKeepsTwoToneEdgesNearest) {
  RgbaImage source = Filled(4, 4);
  for (std::uint32_t i = 0; i < 16; ++i) {
    const bool red = (i % 4 + i / 4) % 2 == 0;
    const std::uint8_t texel[4] = {static_cast<std::uint8_t>(red ? 220 : 10),
                                   20, static_cast<std::uint8_t>(red ? 0 : 230),
                                   255};
    std::memcpy(source.pixels.data() + i * 4, texel, 4);
  }
  std::vector<std::uint8_t> nearest(16 * 16 * 4);
  ResampleRgba(source, 16, 16, nearest.data());
  EXPECT_EQ(Upscale(source, 16, 16), nearest);
}

// Smooth content is interpolated, and sharpening never overshoots the
// source texels around an output texel.
TEST(TextureOverrideTest, UpscaleSmoothsGradientsWithoutOvershoot) {
  RgbaImage source = Filled(8, 8);
  for (std::uint32_t y = 0; y < 8; ++y) {
    for (std::uint32_t x = 0; x < 8; ++x) {
      const std::uint8_t texel[4] = {static_cast<std::uint8_t>(x * x * 3 + 20),
                                     static_cast<std::uint8_t>(100 + y * 5),
                                     90, 255};
      std::memcpy(source.pixels.data() + (y * 8 + x) * 4, texel, 4);
    }
  }
  const std::vector<std::uint8_t> out = Upscale(source, 32, 32);
  std::set<int> reds;
  for (std::uint32_t y = 0; y < 32; ++y) {
    for (std::uint32_t x = 0; x < 32; ++x) {
      const std::uint8_t* texel = out.data() + (y * 32 + x) * 4;
      reds.insert(texel[0]);
      const int sx = std::clamp(static_cast<int>(std::floor((x + 0.5) / 4 - 0.5)), 0, 7);
      const int sy = std::clamp(static_cast<int>(std::floor((y + 0.5) / 4 - 0.5)), 0, 7);
      for (int c = 0; c < 3; ++c) {
        int low = 255;
        int high = 0;
        for (int dy = 0; dy < 2; ++dy) {
          for (int dx = 0; dx < 2; ++dx) {
            const int v = source.pixels[(std::min(sy + dy, 7) * 8 +
                                         std::min(sx + dx, 7)) * 4 + c];
            low = std::min(low, v);
            high = std::max(high, v);
          }
        }
        EXPECT_GE(texel[c], low - 1) << x << "," << y << " channel " << c;
        EXPECT_LE(texel[c], high + 1) << x << "," << y << " channel " << c;
      }
      if (x > 0) {
        EXPECT_GE(texel[0] + 1, texel[-4]) << x << "," << y;
      }
    }
  }
  EXPECT_GT(reds.size(), 24u);
}

TEST(TextureOverrideTest, UpscaleKeepsAFlatImageFlat) {
  RgbaImage source = Filled(5, 3);
  for (std::size_t i = 0; i < source.pixels.size(); i += 4) {
    source.pixels[i] = 10;
    source.pixels[i + 1] = 200;
    source.pixels[i + 2] = 30;
    source.pixels[i + 3] = 128;
  }
  const std::vector<std::uint8_t> out = Upscale(source, 20, 12);
  for (std::size_t i = 0; i < out.size(); i += 4) {
    ASSERT_NEAR(out[i], 10, 1) << i;
    ASSERT_NEAR(out[i + 1], 200, 1) << i;
    ASSERT_NEAR(out[i + 2], 30, 1) << i;
    ASSERT_EQ(out[i + 3], 128) << i;
  }
}

// Interpolation weighs colour by alpha, so the colour stored under
// transparent texels does not bleed into the visible ones.
TEST(TextureOverrideTest, UpscaleIgnoresTheColourOfTransparentTexels) {
  RgbaImage source = Filled(8, 8);
  for (std::uint32_t y = 0; y < 8; ++y) {
    for (std::uint32_t x = 0; x < 8; ++x) {
      const std::uint8_t alpha = static_cast<std::uint8_t>(x < 3 ? 0 : x * 30 + y);
      const std::uint8_t texel[4] = {static_cast<std::uint8_t>(alpha ? 200 : 0),
                                     static_cast<std::uint8_t>(alpha ? 0 : 255),
                                     0, alpha};
      std::memcpy(source.pixels.data() + (y * 8 + x) * 4, texel, 4);
    }
  }
  const std::vector<std::uint8_t> out = Upscale(source, 32, 32);
  for (std::size_t i = 0; i < out.size(); i += 4) {
    if (out[i + 3] >= 8) {
      EXPECT_LE(out[i + 1], 2) << i / 4;
    }
  }
}

}  // namespace
}  // namespace mocktail::graphics
