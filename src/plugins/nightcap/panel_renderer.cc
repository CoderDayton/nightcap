#include "plugins/nightcap/panel_renderer.h"

#include <SDL3/SDL.h>
#include <SDL3_ttf/SDL_ttf.h>
#include <fontconfig/fontconfig.h>
#include <png.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <set>
#include <tuple>
#include <vector>

#include "plugins/host/plugin_files.h"
#include "runtime/hud_font.h"
#include "runtime/hud_panel_layers.h"

namespace nightcap::plugins {
namespace {

using mocktail::runtime::HudPanelLayers;

constexpr std::size_t kMaxImageFileBytes = 1024 * 1024;
// Decoded images kept per panel: at most 256x256x4 bytes each.
constexpr std::size_t kMaxCachedImages = 16;
constexpr std::size_t kMaxOpenFonts = 24;
constexpr auto kViewportPoll = std::chrono::milliseconds(250);
constexpr double kSlowDrawMs = 2.0;

std::string Format(const char* format, double value) {
  char text[32];
  std::snprintf(text, sizeof(text), format, value);
  return text;
}

class TtfGlyphs : public panel::GlyphSource {
 public:
  TtfGlyphs() : ready_(TTF_Init()) {}
  ~TtfGlyphs() override {
    CloseAll();
    if (ready_) TTF_Quit();
  }

  int LineHeight(const panel::Font& font, float scale) override {
    TTF_Font* opened = Open(font, scale);
    return opened != nullptr ? TTF_GetFontHeight(opened) : 0;
  }

  bool Render(std::string_view text, const panel::Font& font, float scale,
              panel::AlphaMask* out) override {
    TTF_Font* opened = Open(font, scale);
    if (opened == nullptr || text.empty()) return false;
    // A panel is cut at its width anyway; don't rasterise what can't show.
    const int max_width =
        static_cast<int>(std::ceil(panel::kHudMaxWidth * std::max(scale, 0.0F)));
    int fits_width = 0;
    std::size_t fits = text.size();
    if (max_width > 0 &&
        TTF_MeasureString(opened, text.data(), text.size(), max_width, &fits_width, &fits)) {
      if (fits == 0) return false;
      text = text.substr(0, fits);
    }
    SDL_Surface* rendered = TTF_RenderText_Blended(opened, text.data(), text.size(),
                                                   SDL_Color{255, 255, 255, 255});
    if (rendered == nullptr) return false;
    SDL_Surface* surface = SDL_ConvertSurface(rendered, SDL_PIXELFORMAT_RGBA32);
    SDL_DestroySurface(rendered);
    if (surface == nullptr) return false;
    out->width = surface->w;
    out->height = surface->h;
    out->alpha.resize(static_cast<std::size_t>(surface->w) * surface->h);
    const auto* pixels = static_cast<const std::uint8_t*>(surface->pixels);
    for (int y = 0; y < surface->h; ++y) {
      const std::uint8_t* row = pixels + static_cast<std::size_t>(y) * surface->pitch;
      for (int x = 0; x < surface->w; ++x) {
        out->alpha[static_cast<std::size_t>(y) * surface->w + x] = row[x * 4 + 3];
      }
    }
    SDL_DestroySurface(surface);
    return true;
  }

 private:
  using Key = std::tuple<panel::Family, panel::Weight, int>;

  static std::string Path(panel::Family family, panel::Weight weight) {
    if (family == panel::Family::kMono) {
      return weight == panel::Weight::kBold
                 ? mocktail::runtime::HudFontPath("BuilderMono-Bold.otf", "monospace",
                                                  FC_WEIGHT_BOLD)
                 : mocktail::runtime::HudFontPath("BuilderMono-Regular.otf", "monospace",
                                                  FC_WEIGHT_REGULAR);
    }
    switch (weight) {
      case panel::Weight::kRegular:
        return mocktail::runtime::OverlaidHudFontPath("BuilderSans-Regular.otf",
                                                      "sans-serif", FC_WEIGHT_REGULAR);
      case panel::Weight::kMedium:
        return mocktail::runtime::OverlaidHudFontPath("BuilderSans-Medium.otf",
                                                      "sans-serif", FC_WEIGHT_MEDIUM);
      case panel::Weight::kBold:
        break;
    }
    return mocktail::runtime::OverlaidHudFontPath("BuilderSans-Bold.otf", "sans-serif",
                                                  FC_WEIGHT_BOLD);
  }

  TTF_Font* Open(const panel::Font& font, float scale) {
    if (!ready_) return nullptr;
    const int size = std::max(1, static_cast<int>(std::lround(font.size * scale)));
    const Key key{font.family, font.weight, size};
    if (const auto found = fonts_.find(key); found != fonts_.end()) return found->second;
    if (fonts_.size() >= kMaxOpenFonts) CloseAll();
    auto [path, fresh] = paths_.try_emplace({font.family, font.weight});
    if (fresh) path->second = Path(font.family, font.weight);
    TTF_Font* opened = path->second.empty()
                           ? nullptr
                           : mocktail::runtime::OpenTtfFont(path->second.c_str(),
                                                             static_cast<float>(size));
    fonts_[key] = opened;
    return opened;
  }

  void CloseAll() {
    for (auto& [key, font] : fonts_) {
      mocktail::runtime::CloseTtfFont(font);
    }
    fonts_.clear();
  }

  bool ready_;
  std::map<Key, TTF_Font*> fonts_;
  std::map<std::pair<panel::Family, panel::Weight>, std::string> paths_;
};

class FolderImages : public panel::ImageSource {
 public:
  FolderImages(std::filesystem::path folder,
               std::map<std::string, CachedPanelImage>* cache)
      : folder_(std::move(folder)), cache_(cache) {}

  bool Load(std::string_view file, panel::Image* out, std::string* error) override {
    // A panel that cycles through many files keeps only the latest ones.
    if (cache_->size() >= kMaxCachedImages && cache_->count(std::string(file)) == 0) {
      cache_->clear();
    }
    auto [found, fresh] = cache_->try_emplace(std::string(file));
    CachedPanelImage& cached = found->second;
    if (fresh) {
      const host::FileRead read = host::ReadInside(folder_, file, kMaxImageFileBytes);
      if (read.missing) {
        cached.error = "the plugin has no such file";
      } else if (!read.ok) {
        cached.error = read.error;
      } else {
        DecodePng(read.contents, &cached.image, &cached.error);
      }
    }
    if (!cached.error.empty()) {
      *error = cached.error;
      return false;
    }
    *out = cached.image;
    return true;
  }

 private:
  std::filesystem::path folder_;
  std::map<std::string, CachedPanelImage>* cache_;
};

}

std::unique_ptr<panel::GlyphSource> MakeTtfGlyphs() {
  return std::make_unique<TtfGlyphs>();
}

bool DecodePng(std::string_view bytes, panel::Image* out, std::string* error) {
  png_image image{};
  image.version = PNG_IMAGE_VERSION;
  if (!png_image_begin_read_from_memory(&image, bytes.data(), bytes.size())) {
    *error = "it is not a PNG";
    return false;
  }
  if (image.width == 0 || image.height == 0 ||
      image.width > static_cast<png_uint_32>(panel::kMaxImageSide) ||
      image.height > static_cast<png_uint_32>(panel::kMaxImageSide)) {
    *error = "it is " + std::to_string(image.width) + "x" +
             std::to_string(image.height) + "; images are at most 256x256";
    png_image_free(&image);
    return false;
  }
  image.format = PNG_FORMAT_RGBA;
  std::vector<std::uint8_t> rgba(PNG_IMAGE_SIZE(image));
  if (!png_image_finish_read(&image, nullptr, rgba.data(), 0, nullptr)) {
    *error = "it is damaged";
    png_image_free(&image);
    return false;
  }
  out->width = static_cast<int>(image.width);
  out->height = static_cast<int>(image.height);
  out->rgba = std::move(rgba);
  return true;
}

std::chrono::nanoseconds NextDrawDelay(std::chrono::nanoseconds cost,
                                       std::chrono::milliseconds min_interval) {
  return std::max<std::chrono::nanoseconds>(min_interval, cost * 50);
}

PanelRenderer::PanelRenderer(Options options) : options_(std::move(options)) {
  thread_ = std::thread([this] { Run(); });
}

PanelRenderer::~PanelRenderer() {
  {
    std::lock_guard<std::mutex> lock(mutex_);
    stopping_ = true;
  }
  wake_.notify_all();
  thread_.join();
  for (const auto& [key, entry] : entries_) {
    LogSummary(key, entry, "stopped");
    HudPanelLayers::Remove(key);
  }
}

void PanelRenderer::Show(const std::string& plugin, const std::string& plugin_name,
                         const std::string& id, const panel::HudPanel& panel) {
  {
    std::lock_guard<std::mutex> lock(mutex_);
    Entry& entry = entries_[plugin + "/" + id];
    if (entry.serial == 0) entry.serial = ++serials_;
    entry.plugin = plugin;
    entry.name = plugin_name;
    entry.panel = panel;
    entry.dirty = true;
  }
  wake_.notify_all();
}

void PanelRenderer::Close(const std::string& plugin, const std::string& id) {
  const std::string key = plugin + "/" + id;
  std::lock_guard<std::mutex> lock(mutex_);
  const auto found = entries_.find(key);
  if (found == entries_.end()) return;
  LogSummary(key, found->second, "closed");
  entries_.erase(found);
  HudPanelLayers::Remove(key);
  bool waiting = false;
  for (auto& [other, entry] : entries_) {
    if (!entry.waiting_for_room) continue;
    entry.waiting_for_room = false;
    entry.dirty = true;
    waiting = true;
  }
  if (waiting) wake_.notify_all();
}

void PanelRenderer::LogSummary(const std::string& key, const Entry& entry,
                               const char* verb) const {
  if (!options_.log || entry.draws == 0) return;
  options_.log("panel " + key + " " + verb + " after " + std::to_string(entry.draws) +
               " draws, " + Format("%.2f", entry.total_ms / entry.draws) +
               " ms on average, slowest " + Format("%.2f", entry.slowest_ms) + " ms");
}

void PanelRenderer::Run() {
  PanelViewport shown{};
  std::unique_lock<std::mutex> lock(mutex_);
  while (!stopping_) {
    if (entries_.empty()) {
      images_.clear();
      wake_.wait(lock, [this] { return stopping_ || !entries_.empty(); });
      continue;
    }
    lock.unlock();
    const PanelViewport viewport = options_.viewport ? options_.viewport() : PanelViewport{};
    lock.lock();
    if (stopping_) break;
    if (viewport.width != shown.width || viewport.height != shown.height ||
        viewport.scale != shown.scale) {
      for (auto& [key, entry] : entries_) entry.dirty = true;
      shown = viewport;
    }
    for (auto image = images_.begin(); image != images_.end();) {
      image = entries_.count(image->first) == 0 ? images_.erase(image) : std::next(image);
    }
    const Clock::time_point now = Clock::now();
    Clock::time_point wake_at = now + kViewportPoll;
    std::vector<std::pair<std::string, Entry>> due;
    if (viewport.width > 0 && viewport.height > 0 && viewport.scale > 0) {
      for (auto& [key, entry] : entries_) {
        if (!entry.dirty) continue;
        if (entry.next <= now) {
          due.emplace_back(key, entry);
          entry.dirty = false;
        } else {
          wake_at = std::min(wake_at, entry.next);
        }
      }
    }
    if (due.empty()) {
      wake_.wait_until(lock, wake_at);
      continue;
    }
    lock.unlock();
    for (const auto& [key, entry] : due) Draw(key, entry, viewport);
    lock.lock();
  }
}

void PanelRenderer::Draw(const std::string& key, const Entry& entry,
                         const PanelViewport& viewport) {
  const Clock::time_point start = Clock::now();
  FolderImages images(options_.plugins_dir / entry.plugin, &images_[key]);
  panel::Rendered out = panel::RenderHudPanel(entry.panel, entry.name, viewport.scale,
                                              *options_.glyphs, &images);
  const panel::Rect at = panel::Place(entry.panel.placement, out.image.width,
                                      out.image.height, viewport.width, viewport.height,
                                      viewport.scale);
  const auto cost = Clock::now() - start;
  const double cost_ms = std::chrono::duration<double, std::milli>(cost).count();

  std::lock_guard<std::mutex> lock(mutex_);
  const auto found = entries_.find(key);
  // Gone, or closed and opened again while this drew the old one.
  if (found == entries_.end() || found->second.serial != entry.serial) return;
  Entry& live = found->second;
  if (out.image.width > 0 && out.image.height > 0 &&
      !HudPanelLayers::Publish(key, viewport.width, viewport.height, at.x, at.y,
                               out.image.width, out.image.height,
                               std::move(out.image.rgba))) {
    // Every layer is taken; a Close makes room and draws it again.
    live.waiting_for_room = true;
    if (options_.log && live.notes.insert("no room").second) {
      options_.log("panel " + key + " is not shown: " +
                   std::to_string(HudPanelLayers::kMaxLayers) +
                   " HUD panels are already on screen");
    }
    return;
  }
  // The first draw opens fonts and images, so its cost would hold the next
  // one back for no reason.
  live.next = Clock::now() + (live.draws == 0 ? std::chrono::nanoseconds(options_.min_interval)
                                              : NextDrawDelay(cost, options_.min_interval));
  ++live.draws;
  live.total_ms += cost_ms;
  live.slowest_ms = std::max(live.slowest_ms, cost_ms);
  if (!options_.log) return;
  if (live.draws == 1) {
    options_.log("panel " + key + " drawn in " + Format("%.2f", cost_ms) + " ms (" +
                 std::to_string(at.width) + "x" + std::to_string(at.height) + " px)");
  }
  for (const std::string& note : out.notes) {
    if (live.notes.insert(note).second) options_.log("panel " + key + ": " + note);
  }
  if (out.clipped && live.notes.insert("clipped").second) {
    options_.log("panel " + key + " is cut to 360x200; make it smaller");
  }
  // The first draw opens fonts, so it says nothing about the panel's cost.
  if (live.draws > 1 && cost_ms > kSlowDrawMs && !live.slow_logged) {
    live.slow_logged = true;
    options_.log("panel " + key + " takes " + Format("%.2f", cost_ms) +
                 " ms to draw, so it is drawn less often");
  }
}

}
