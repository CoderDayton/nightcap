#ifndef MOCKTAIL_GRAPHICS_TEXTURE_OVERRIDE_H_
#define MOCKTAIL_GRAPHICS_TEXTURE_OVERRIDE_H_

#include <cstddef>
#include <cstdint>
#include <vector>

namespace mocktail::graphics {

// Tightly packed RGBA8 pixels, row-major, top row first.
struct RgbaImage {
  std::uint32_t width = 0;
  std::uint32_t height = 0;
  std::vector<std::uint8_t> pixels;
};

// Writes width x height RGBA8 pixels to destination, each destination pixel
// the average of the source box it covers. Growing repeats source pixels.
void ResampleRgba(const RgbaImage& source, std::uint32_t width,
                  std::uint32_t height, std::uint8_t* destination);
void ResampleRgba(const std::uint8_t* source, std::uint32_t source_width,
                  std::uint32_t source_height, std::uint32_t width,
                  std::uint32_t height, std::uint8_t* destination);
void ResampleRgba(const std::uint8_t* source, std::uint32_t source_width,
                  std::uint32_t source_height, std::size_t source_stride_bytes,
                  std::uint32_t width, std::uint32_t height,
                  std::uint8_t* destination);

// Grows a texture with a sharpened bicubic filter in premultiplied alpha. The
// sharpening is clamped to the 2x2 source texels around each output texel so
// it cannot ring, and texels whose 3x3 neighbourhood holds just two flat
// colours stay nearest-neighbour so hard edges stay hard. width and height
// must each be at least the source's.
void UpscaleRgba(const std::uint8_t* source, std::uint32_t source_width,
                 std::uint32_t source_height, std::size_t source_stride_bytes,
                 std::uint32_t width, std::uint32_t height,
                 std::uint8_t* destination);

}  // namespace mocktail::graphics

#endif  // MOCKTAIL_GRAPHICS_TEXTURE_OVERRIDE_H_
