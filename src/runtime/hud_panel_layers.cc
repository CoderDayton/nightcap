#include "runtime/hud_panel_layers.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <mutex>

namespace mocktail::runtime {
namespace {

struct Layer {
  std::string key;
  MocktailTextOverlayFrameInfo frame;
  std::vector<std::uint8_t> rgba;
};

std::mutex g_mutex;
std::vector<Layer> g_layers;
std::uint64_t g_revision = 0;
std::atomic<bool> g_any{false};

}

bool HudPanelLayers::Publish(const std::string& key, int screen_width,
                             int screen_height, int x, int y, int width,
                             int height, std::vector<std::uint8_t> rgba) {
  if (screen_width <= 0 || screen_height <= 0 || width <= 0 || height <= 0 ||
      rgba.size() != static_cast<std::size_t>(width) * height * 4) {
    return false;
  }
  std::lock_guard<std::mutex> lock(g_mutex);
  auto found = std::find_if(g_layers.begin(), g_layers.end(),
                            [&](const Layer& layer) { return layer.key == key; });
  if (found == g_layers.end()) {
    if (g_layers.size() >= kMaxLayers) return false;
    g_layers.push_back({key, {}, {}});
    found = g_layers.end() - 1;
  }
  MocktailTextOverlayFrameInfo& frame = found->frame;
  frame = {};
  frame.visible = 1;
  frame.revision = kRevisionBit | ++g_revision;
  frame.coordinate_width = static_cast<std::uint32_t>(screen_width);
  frame.coordinate_height = static_cast<std::uint32_t>(screen_height);
  frame.x = x;
  frame.y = y;
  frame.width = static_cast<std::uint32_t>(width);
  frame.height = static_cast<std::uint32_t>(height);
  frame.row_bytes = frame.width * 4U;
  frame.rgba_bytes = static_cast<std::uint64_t>(frame.row_bytes) * frame.height;
  found->rgba = std::move(rgba);
  g_any.store(true, std::memory_order_release);
  return true;
}

void HudPanelLayers::Remove(const std::string& key) {
  std::lock_guard<std::mutex> lock(g_mutex);
  g_layers.erase(std::remove_if(g_layers.begin(), g_layers.end(),
                                [&](const Layer& layer) { return layer.key == key; }),
                 g_layers.end());
  g_any.store(!g_layers.empty(), std::memory_order_release);
}

bool HudPanelLayers::Any() { return g_any.load(std::memory_order_acquire); }

std::uint32_t HudPanelLayers::Query(MocktailTextOverlayFrameInfo* frames,
                                    std::uint32_t capacity) {
  std::lock_guard<std::mutex> lock(g_mutex);
  std::uint32_t count = 0;
  for (const Layer& layer : g_layers) {
    if (count == capacity) break;
    frames[count++] = layer.frame;
  }
  return count;
}

bool HudPanelLayers::Copy(std::uint64_t revision, void* rgba,
                          std::size_t capacity) {
  std::lock_guard<std::mutex> lock(g_mutex);
  for (const Layer& layer : g_layers) {
    if (layer.frame.revision != revision) continue;
    if (rgba == nullptr || capacity != layer.rgba.size()) return false;
    std::memcpy(rgba, layer.rgba.data(), capacity);
    return true;
  }
  return false;
}

}
