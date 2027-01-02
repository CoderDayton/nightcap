#ifndef NIGHTCAP_OVERLAY_SOURCE_H_
#define NIGHTCAP_OVERLAY_SOURCE_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

namespace nightcap::graphics {

inline constexpr std::size_t kMaxOverlayLayers = 20;

struct OverlayBitmap {
  std::uint64_t id = 0;
  std::uint32_t width = 0;
  std::uint32_t height = 0;
  std::vector<std::uint8_t> rgba;
};

struct OverlayPiece {
  std::int32_t from_x = 0;
  std::int32_t from_y = 0;
  std::uint32_t width = 0;
  std::uint32_t height = 0;
  std::int32_t x = 0;
  std::int32_t y = 0;
  float opacity = 1.0F;
  friend bool operator==(const OverlayPiece& a, const OverlayPiece& b) {
    return a.from_x == b.from_x &&
           a.from_y == b.from_y &&
           a.width == b.width &&
           a.height == b.height &&
           a.x == b.x &&
           a.y == b.y &&
           a.opacity == b.opacity;
  }
  friend bool operator!=(const OverlayPiece& a, const OverlayPiece& b) {
    return !(a == b);
  }
};

using OverlayPieces = std::shared_ptr<const std::vector<OverlayPiece>>;

struct OverlayLayer {
  std::shared_ptr<const OverlayBitmap> bitmap;
  std::int32_t x = 0;
  std::int32_t y = 0;
  float opacity = 1.0F;
  // Drawn larger than the bitmap, its last column and row fill the rest. 0 is
  // the bitmap's own size.
  std::uint32_t width = 0;
  std::uint32_t height = 0;
  // Drawn in order in place of the whole bitmap, cut off at the layer's size.
  // What moves or lights up is then one upload, however often it changes.
  OverlayPieces pieces = nullptr;
};

struct OverlayFrame {
  std::array<OverlayLayer, kMaxOverlayLayers> layers{};
  std::size_t count = 0;
};

class OverlaySource {
 public:
  virtual ~OverlaySource() = default;
  virtual void NoteView(std::uint32_t pixel_width, std::uint32_t pixel_height,
                        float scale) = 0;
  virtual std::shared_ptr<const OverlayFrame> Frame() const = 0;
};

void SetOverlaySource(std::shared_ptr<OverlaySource> source);
std::shared_ptr<OverlaySource> CurrentOverlaySource();
bool HasOverlaySource();

void SetOverlayScale(float scale);
// Once per presented frame: null with every overlay off.
std::shared_ptr<const OverlayFrame> PresentOverlay(std::uint32_t pixel_width,
                                                   std::uint32_t pixel_height);

enum class LayerAction { kKeep, kUpload, kRecreate };

struct LayerTexture {
  std::uint64_t id = 0;
  std::uint32_t width = 0;
  std::uint32_t height = 0;
  std::uint32_t format = 0;
};

struct LayerExtent {
  std::uint32_t width = 0;
  std::uint32_t height = 0;
  friend bool operator==(const LayerExtent& a, const LayerExtent& b) {
    return a.width == b.width &&
           a.height == b.height;
  }
  friend bool operator!=(const LayerExtent& a, const LayerExtent& b) {
    return !(a == b);
  }
};

struct LayerClip {
  std::int32_t left = 0;
  std::int32_t top = 0;
  std::uint32_t width = 0;
  std::uint32_t height = 0;
  friend bool operator==(const LayerClip& a, const LayerClip& b) {
    return a.left == b.left &&
           a.top == b.top &&
           a.width == b.width &&
           a.height == b.height;
  }
  friend bool operator!=(const LayerClip& a, const LayerClip& b) {
    return !(a == b);
  }
};

// One draw: the bitmap's pixel at the view's (x, y) - `origin`, no further than
// `last`.
struct LayerDraw {
  LayerClip clip;
  std::int32_t origin_x = 0;
  std::int32_t origin_y = 0;
  std::int32_t last_x = 0;
  std::int32_t last_y = 0;
  float opacity = 1.0F;
};

bool UsableBitmap(const OverlayBitmap* bitmap);
LayerAction PlanLayer(const LayerTexture& have, const OverlayBitmap& next,
                      std::uint32_t format);
LayerExtent GrownExtent(std::uint32_t width, std::uint32_t height);
std::optional<LayerClip> ClipLayer(const OverlayLayer& layer,
                                   std::uint32_t view_width,
                                   std::uint32_t view_height);
inline std::size_t DrawCount(const OverlayLayer& layer) {
  return layer.pieces != nullptr ? layer.pieces->size() : 1;
}
std::optional<LayerDraw> DrawAt(const OverlayLayer& layer,
                                const LayerClip& clip, std::size_t index);

}  // namespace nightcap::graphics

// PresentOverlay for the Vulkan adapter, which is a library of its own and
// finds this through dlsym. False draws nothing.
extern "C" bool nightcap_overlay_present(
    std::uint32_t pixel_width, std::uint32_t pixel_height,
    std::shared_ptr<const nightcap::graphics::OverlayFrame>* frame);

#endif  // NIGHTCAP_OVERLAY_SOURCE_H_
