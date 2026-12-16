#ifndef NIGHTCAP_RUNTIME_HUD_PANEL_LAYERS_H_
#define NIGHTCAP_RUNTIME_HUD_PANEL_LAYERS_H_

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "mocktail/graphics/text_overlay_frame.h"

namespace mocktail::runtime {

// Coordinates are device pixels of a `screen_width` x `screen_height` window.
class HudPanelLayers {
 public:
  static constexpr std::uint64_t kRevisionBit = 1ULL << 62;
  static constexpr std::size_t kMaxLayers = 6;

  // Adds or replaces the layer `key`; a replaced layer keeps its place in the
  // stack. False when all layers are taken or `rgba` isn't width*height*4.
  static bool Publish(const std::string& key, int screen_width, int screen_height,
                      int x, int y, int width, int height,
                      std::vector<std::uint8_t> rgba);
  static void Remove(const std::string& key);
  static bool Any();
  static std::uint32_t Query(MocktailTextOverlayFrameInfo* frames,
                             std::uint32_t capacity);
  static bool Copy(std::uint64_t revision, void* rgba, std::size_t capacity);
};

}

#endif
