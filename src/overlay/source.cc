#include "overlay/source.h"

#include <atomic>
#include <utility>

#include "overlay/shared_slot.h"

namespace nightcap::graphics {
namespace {

overlay::SharedSlot<OverlaySource>& Slot() {
  static auto* slot = new overlay::SharedSlot<OverlaySource>();
  return *slot;
}

std::atomic<bool> g_has_source{false};
std::atomic<float> g_scale{1.0F};

}  // namespace

void SetOverlaySource(std::shared_ptr<OverlaySource> source) {
  const bool has = source != nullptr;
  Slot().store(std::move(source));
  g_has_source.store(has, std::memory_order_release);
}

std::shared_ptr<OverlaySource> CurrentOverlaySource() {
  if (!g_has_source.load(std::memory_order_acquire)) return nullptr;
  return Slot().load();
}

bool HasOverlaySource() { return g_has_source.load(std::memory_order_relaxed); }

void SetOverlayScale(float scale) {
  g_scale.store(scale, std::memory_order_relaxed);
}

std::shared_ptr<const OverlayFrame> PresentOverlay(std::uint32_t pixel_width,
                                                   std::uint32_t pixel_height) {
  const std::shared_ptr<OverlaySource> source = CurrentOverlaySource();
  if (source == nullptr) return nullptr;
  source->NoteView(pixel_width, pixel_height,
                   g_scale.load(std::memory_order_relaxed));
  return source->Frame();
}

}  // namespace nightcap::graphics

extern "C" bool nightcap_overlay_present(
    std::uint32_t pixel_width, std::uint32_t pixel_height,
    std::shared_ptr<const nightcap::graphics::OverlayFrame>* frame) {
  *frame = nightcap::graphics::PresentOverlay(pixel_width, pixel_height);
  return *frame != nullptr && (*frame)->count > 0;
}
