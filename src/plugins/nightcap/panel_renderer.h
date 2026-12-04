#ifndef NIGHTCAP_PLUGINS_NIGHTCAP_PANEL_RENDERER_H_
#define NIGHTCAP_PLUGINS_NIGHTCAP_PANEL_RENDERER_H_

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <string_view>
#include <thread>

#include "plugins/host.h"
#include "plugins/panel.h"

namespace nightcap::plugins {

struct CachedPanelImage {
  panel::Image image;
  std::string error;
};

struct PanelViewport {
  int width = 0;   // device pixels
  int height = 0;
  float scale = 1.0F;  // device pixels per logical pixel
};

// Each panel draws at most once per `min_interval`, and less often when a draw
// costs over 2 ms.
class PanelRenderer : public PanelSink {
 public:
  struct Options {
    std::filesystem::path plugins_dir;
    std::function<PanelViewport()> viewport;
    std::unique_ptr<panel::GlyphSource> glyphs;
    std::function<void(std::string_view)> log;
    std::chrono::milliseconds min_interval{100};
  };

  explicit PanelRenderer(Options options);
  ~PanelRenderer() override;
  PanelRenderer(const PanelRenderer&) = delete;
  PanelRenderer& operator=(const PanelRenderer&) = delete;

  void Show(const std::string& plugin, const std::string& plugin_name,
            const std::string& id, const panel::HudPanel& panel) override;
  void Close(const std::string& plugin, const std::string& id) override;

 private:
  using Clock = std::chrono::steady_clock;
  struct Entry {
    std::string plugin;
    std::string name;
    panel::HudPanel panel;
    bool dirty = true;
    Clock::time_point next{};
    std::uint64_t draws = 0;
    double total_ms = 0;
    double slowest_ms = 0;
    bool slow_logged = false;
    // Set when every HUD layer was taken; a Close redraws it.
    bool waiting_for_room = false;
    // Tells a reopened panel from the one it replaced.
    std::uint64_t serial = 0;
    std::set<std::string> notes;
  };

  void Run();
  void LogSummary(const std::string& key, const Entry& entry, const char* verb) const;
  void Draw(const std::string& key, const Entry& entry, const PanelViewport& viewport);

  Options options_;
  std::mutex mutex_;
  std::condition_variable wake_;
  std::map<std::string, Entry> entries_;
  std::uint64_t serials_ = 0;
  // Only the drawing thread touches it.
  std::map<std::string, std::map<std::string, CachedPanelImage>> images_;
  bool stopping_ = false;
  std::thread thread_;
};

std::unique_ptr<panel::GlyphSource> MakeTtfGlyphs();

bool DecodePng(std::string_view bytes, panel::Image* out, std::string* error);

std::chrono::nanoseconds NextDrawDelay(std::chrono::nanoseconds cost,
                                       std::chrono::milliseconds min_interval);

}

#endif
