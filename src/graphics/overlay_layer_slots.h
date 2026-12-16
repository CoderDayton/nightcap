#ifndef NIGHTCAP_GRAPHICS_OVERLAY_LAYER_SLOTS_H_
#define NIGHTCAP_GRAPHICS_OVERLAY_LAYER_SLOTS_H_

#include <array>
#include <cstdint>

#include "mocktail/graphics/text_overlay_frame.h"

namespace mocktail::graphics {

using OverlaySlots = std::array<std::uint32_t, kNightcapTextOverlayMaxLayers>;

// A layer keeps the slot already holding its revision, so reordering layers
// never re-uploads; new revisions take the slots nothing this frame holds.
// `held` is each slot's cached revision (0 when empty).
inline OverlaySlots AssignOverlaySlots(
    const std::array<std::uint64_t, kNightcapTextOverlayMaxLayers>& held,
    const MocktailTextOverlayFrameInfo* frames, std::uint32_t count) {
  constexpr std::uint32_t kNone = kNightcapTextOverlayMaxLayers;
  OverlaySlots slots;
  slots.fill(kNone);
  std::array<bool, kNightcapTextOverlayMaxLayers> taken{};
  for (std::uint32_t i = 0; i < count; ++i) {
    for (std::uint32_t slot = 0; slot < kNone; ++slot) {
      if (!taken[slot] && held[slot] != 0 && held[slot] == frames[i].revision) {
        slots[i] = slot;
        taken[slot] = true;
        break;
      }
    }
  }
  std::uint32_t next = 0;
  for (std::uint32_t i = 0; i < count; ++i) {
    if (slots[i] != kNone) continue;
    while (taken[next]) ++next;
    slots[i] = next;
    taken[next] = true;
  }
  return slots;
}

}  // namespace mocktail::graphics

#endif
