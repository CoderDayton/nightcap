#include "runtime/server_info_overlay.h"

#include <SDL3/SDL.h>
#include <SDL3_ttf/SDL_ttf.h>
#include <fontconfig/fontconfig.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include "overlay/editor.h"
#include "overlay/slot.h"
#include "overlay/source.h"
#include "overlay/text_drawer.h"
#include "runtime/bindable_keys.h"
#include "runtime/hud_font.h"
#include "window/window.h"

namespace mocktail::runtime {
namespace {

constexpr std::int64_t kSecondUs = 1000000;
constexpr std::int64_t kNoticeUs = 6 * kSecondUs;
constexpr std::int64_t kNoticeWaitForPlaceUs = 3 * kSecondUs;
constexpr auto kTick = std::chrono::milliseconds(250);
constexpr auto kFadeTick = std::chrono::milliseconds(16);
constexpr std::int64_t kFadeUs = 200000;
constexpr std::int64_t kFadeTickUs = 16000;
// Clicks this close together are saved as one.
constexpr auto kSaveAfter = std::chrono::milliseconds(200);

using nightcap::graphics::OverlayBitmap;
using nightcap::overlay::Item;
using nightcap::overlay::ItemLayer;
using nightcap::overlay::Stack;
using nightcap::overlay::Switches;

struct Color {
  float r;
  float g;
  float b;
  float a;
};

constexpr Color Hex(std::uint32_t rgb, float alpha = 1.0F) {
  return {static_cast<float>((rgb >> 16) & 0xFF) / 255.0F,
          static_cast<float>((rgb >> 8) & 0xFF) / 255.0F,
          static_cast<float>(rgb & 0xFF) / 255.0F, alpha};
}

// Matches the Roblox top bar capsule.
constexpr Color Panel(float opacity) { return Hex(0x121215, opacity); }
constexpr Color kInk = Hex(0xFFFFFF);
constexpr Color kMuted = Hex(0xFFFFFF, 0.72F);
constexpr Color kBarOff = Hex(0xFFFFFF, 0.25F);
constexpr Color kGood = Hex(0x3FD47D);
constexpr Color kFair = Hex(0xF5C542);
constexpr Color kPoor = Hex(0xFF5A5F);

std::int64_t MonotonicMicros() {
  timespec now{};
  clock_gettime(CLOCK_MONOTONIC, &now);
  return static_cast<std::int64_t>(now.tv_sec) * kSecondUs + now.tv_nsec / 1000;
}

std::mutex g_instance_mutex;
ServerInfoOverlay* g_instance = nullptr;

class Canvas {
 public:
  Canvas(int width, int height)
      : width_(width),
        height_(height),
        pixels_(static_cast<std::size_t>(width) * height * 4, 0.0F) {}

  int width() const { return width_; }
  int height() const { return height_; }

  void Blend(int x, int y, const Color& color, float coverage) {
    if (x < 0 || y < 0 || x >= width_ || y >= height_) {
      return;
    }
    const float alpha = color.a * std::clamp(coverage, 0.0F, 1.0F);
    if (alpha <= 0.0F) {
      return;
    }
    float* pixel = &pixels_[(static_cast<std::size_t>(y) * width_ + x) * 4];
    pixel[0] = color.r * alpha + pixel[0] * (1.0F - alpha);
    pixel[1] = color.g * alpha + pixel[1] * (1.0F - alpha);
    pixel[2] = color.b * alpha + pixel[2] * (1.0F - alpha);
    pixel[3] = alpha + pixel[3] * (1.0F - alpha);
  }

  template <typename Distance>
  void Fill(float left, float top, float right, float bottom,
            const Color& color, Distance distance) {
    const int x0 = std::max(0, static_cast<int>(std::floor(left)));
    const int y0 = std::max(0, static_cast<int>(std::floor(top)));
    const int x1 = std::min(width_, static_cast<int>(std::ceil(right)));
    const int y1 = std::min(height_, static_cast<int>(std::ceil(bottom)));
    for (int y = y0; y < y1; ++y) {
      for (int x = x0; x < x1; ++x) {
        Blend(x, y, color, 0.5F - distance(x + 0.5F, y + 0.5F));
      }
    }
  }

  std::vector<std::uint8_t> StraightRgba() const {
    std::vector<std::uint8_t> bytes(pixels_.size());
    for (std::size_t index = 0; index < pixels_.size(); index += 4) {
      const float alpha = pixels_[index + 3];
      for (std::size_t channel = 0; channel < 3; ++channel) {
        const float straight =
            alpha > 0.0F ? pixels_[index + channel] / alpha : 0.0F;
        bytes[index + channel] = static_cast<std::uint8_t>(
            std::lround(std::clamp(straight, 0.0F, 1.0F) * 255.0F));
      }
      bytes[index + 3] = static_cast<std::uint8_t>(std::lround(alpha * 255.0F));
    }
    return bytes;
  }

 private:
  int width_;
  int height_;
  std::vector<float> pixels_;
};

float RoundedBox(float x, float y, float center_x, float center_y,
                 float half_width, float half_height, float radius) {
  const float qx = std::fabs(x - center_x) - half_width + radius;
  const float qy = std::fabs(y - center_y) - half_height + radius;
  return std::hypot(std::max(qx, 0.0F), std::max(qy, 0.0F)) +
         std::min(std::max(qx, qy), 0.0F) - radius;
}

float Circle(float x, float y, float center_x, float center_y, float radius) {
  return std::hypot(x - center_x, y - center_y) - radius;
}

float Triangle(float x, float y, const float (&points)[3][2]) {
  float distance = std::numeric_limits<float>::max();
  float sign = 1.0F;
  for (int index = 0, previous = 2; index < 3; previous = index++) {
    const float edge_x = points[previous][0] - points[index][0];
    const float edge_y = points[previous][1] - points[index][1];
    const float to_x = x - points[index][0];
    const float to_y = y - points[index][1];
    const float along = std::clamp(
        (to_x * edge_x + to_y * edge_y) / (edge_x * edge_x + edge_y * edge_y),
        0.0F, 1.0F);
    const float off_x = to_x - edge_x * along;
    const float off_y = to_y - edge_y * along;
    distance = std::min(distance, off_x * off_x + off_y * off_y);
    const bool above = y >= points[index][1];
    const bool below = y < points[previous][1];
    const bool left = edge_x * to_y > edge_y * to_x;
    if ((above && below && left) || (!above && !below && !left)) {
      sign = -sign;
    }
  }
  return sign * std::sqrt(distance);
}

struct Fonts {
  TTF_Font* bold = nullptr;
  TTF_Font* emoji = nullptr;
  float scale = 0.0F;

  void Close() {
    CloseTtfFont(bold);
    CloseTtfFont(emoji);
    bold = nullptr;
    emoji = nullptr;
    scale = 0.0F;
  }
};

bool OpenFonts(Fonts* fonts, float scale) {
  if (fonts->bold != nullptr && fonts->scale == scale) {
    return true;
  }
  fonts->Close();
  static const std::string bold_file =
      HudFontPath("BuilderSans-Bold.otf", "sans-serif", FC_WEIGHT_BOLD);
  if (bold_file.empty()) {
    return false;
  }
  fonts->bold = OpenTtfFont(bold_file.c_str(), 15.0F * scale);
  if (fonts->bold == nullptr) {
    return false;
  }
  fonts->scale = scale;
  return true;
}

int TextWidth(TTF_Font* font, const std::string& text) {
  int width = 0;
  int height = 0;
  if (!TTF_GetStringSize(font, text.c_str(), 0, &width, &height)) {
    return 0;
  }
  return width;
}

void DrawText(Canvas* canvas, TTF_Font* font, const std::string& text,
              float left, float center_y, const Color& color) {
  SDL_Surface* rendered = TTF_RenderText_Blended(font, text.c_str(), 0,
                                                 SDL_Color{255, 255, 255, 255});
  if (rendered == nullptr) {
    return;
  }
  SDL_Surface* surface = SDL_ConvertSurface(rendered, SDL_PIXELFORMAT_RGBA32);
  SDL_DestroySurface(rendered);
  if (surface == nullptr) {
    return;
  }
  const int top = static_cast<int>(std::lround(center_y - surface->h / 2.0F));
  const int x0 = static_cast<int>(std::lround(left));
  const auto* pixels = static_cast<const std::uint8_t*>(surface->pixels);
  for (int y = 0; y < surface->h; ++y) {
    const std::uint8_t* row =
        pixels + static_cast<std::size_t>(y) * surface->pitch;
    for (int x = 0; x < surface->w; ++x) {
      canvas->Blend(x0 + x, top + y, color, row[x * 4 + 3] / 255.0F);
    }
  }
  SDL_DestroySurface(surface);
}

struct SurfaceDeleter {
  void operator()(SDL_Surface* surface) const { SDL_DestroySurface(surface); }
};
using Surface = std::unique_ptr<SDL_Surface, SurfaceDeleter>;

// Flags are drawn this much larger and averaged down. At their final size, font
// hinting leaves see-through lines between a flag's stripes.
constexpr int kFlagSamples = 4;

// kFlagSamples times the size to draw it at, with premultiplied alpha. Null
// when the font has no such flag. `fonts` is already open.
Surface RenderFlag(Fonts* fonts, const std::string& flag) {
  if (fonts->emoji == nullptr) {
    const std::string file = RobloxFontPath("TwemojiMozilla.ttf");
    if (!file.empty()) {
      fonts->emoji =
          OpenTtfFont(file.c_str(), 18.0F * fonts->scale * kFlagSamples);
    }
  }
  if (fonts->emoji == nullptr) {
    return nullptr;
  }
  // An unknown country stays two letter tiles instead of joining into one.
  const int letter_width =
      TextWidth(fonts->emoji, flag.substr(0, flag.size() / 2));
  if (TextWidth(fonts->emoji, flag) * 2 > letter_width * 3) {
    return nullptr;
  }
  const Surface rendered(TTF_RenderText_Blended(fonts->emoji, flag.c_str(), 0,
                                                SDL_Color{255, 255, 255, 255}));
  return rendered == nullptr ? nullptr
                             : Surface(SDL_ConvertSurface(
                                   rendered.get(), SDL_PIXELFORMAT_RGBA32));
}

// Centers the visible rows on center_y; a flag is shorter than its glyph box.
// Averaging starts at the first of them, which keeps thin stripes sharp.
void DrawFlag(Canvas* canvas, const SDL_Surface& flag, float left,
              float center_y) {
  const auto pixel = [&flag](int x, int y) {
    return static_cast<const std::uint8_t*>(flag.pixels) +
           static_cast<std::size_t>(y) * flag.pitch + x * 4;
  };
  int first = flag.h;
  int last = -1;
  for (int y = 0; y < flag.h; ++y) {
    for (int x = 0; x < flag.w; ++x) {
      if (pixel(x, y)[3] >= 128) {
        first = std::min(first, y);
        last = y;
      }
    }
  }
  const int top = static_cast<int>(
      std::lround(center_y - (last + 1 - first) / 2.0F / kFlagSamples));
  const int x0 = static_cast<int>(std::lround(left));
  for (int y = first; y <= last; y += kFlagSamples) {
    for (int x = 0; x < flag.w; x += kFlagSamples) {
      float sum[4] = {};
      for (int row = y; row < std::min(y + kFlagSamples, flag.h); ++row) {
        for (int column = x; column < std::min(x + kFlagSamples, flag.w);
             ++column) {
          const std::uint8_t* source = pixel(column, row);
          // SDL_ttf fills empty pixels with the text color.
          if (source[3] == 0) {
            continue;
          }
          for (int channel = 0; channel < 4; ++channel) {
            sum[channel] += source[channel];
          }
        }
      }
      if (sum[3] > 0.0F) {
        canvas->Blend(x0 + x / kFlagSamples, top + (y - first) / kFlagSamples,
                      {sum[0] / sum[3], sum[1] / sum[3], sum[2] / sum[3], 1.0F},
                      sum[3] / (255.0F * kFlagSamples * kFlagSamples));
      }
    }
  }
}

struct Card {
  std::vector<std::uint8_t> rgba;
  int width = 0;
  int height = 0;
};

Card Finish(const Canvas& canvas) {
  return {canvas.StraightRgba(), canvas.width(), canvas.height()};
}

void DrawCapsule(Canvas* canvas, float width, float height,
                 const Color& panel) {
  const float center_y = height / 2.0F;
  canvas->Fill(0, 0, width, height, panel, [&](float x, float y) {
    return RoundedBox(x, y, width / 2.0F, center_y, width / 2.0F, height / 2.0F,
                      height / 2.0F);
  });
}

std::string ReadingText(int value, const char* unit) {
  return (value >= 0 ? std::to_string(value) : std::string("--")) + unit;
}

std::optional<Card> DrawPopup(Fonts* fonts, float scale, float opacity,
                              const std::string& place, bool show_flag) {
  if (!OpenFonts(fonts, scale)) {
    return std::nullopt;
  }
  std::string title = place;
  Surface flag;
  if (show_flag) {
    FlaggedPlace split = SplitCountryFlag(place);
    if (!split.flag.empty()) {
      flag = RenderFlag(fonts, split.flag);
    }
    if (flag != nullptr) {
      title = std::move(split.name);
    }
  }
  const float unit = scale;
  const float height = std::round(44.0F * unit);
  const float pad_left = 14.0F * unit;
  const float pad_right = 18.0F * unit;
  const float pin_width = 20.0F * unit;
  const float pin_gap = 6.0F * unit;
  const float title_width =
      title.empty() ? 0.0F : static_cast<float>(TextWidth(fonts->bold, title));
  const float flag_gap = flag != nullptr && !title.empty() ? 7.0F * unit : 0.0F;
  const float flag_width =
      flag != nullptr ? std::ceil(static_cast<float>(flag->w) / kFlagSamples)
                      : 0.0F;
  const float width = std::ceil(pad_left + pin_width + pin_gap + title_width +
                                flag_gap + flag_width + pad_right);
  Canvas canvas(static_cast<int>(width), static_cast<int>(height));
  const float center_y = height / 2.0F;
  DrawCapsule(&canvas, width, height, Panel(opacity));

  float cursor = pad_left;
  const float pin_x = cursor + pin_width / 2.0F;
  const float head_y = center_y - 2.5F * unit;
  const float tip[3][2] = {{pin_x - 5.0F * unit, head_y + 2.2F * unit},
                           {pin_x + 5.0F * unit, head_y + 2.2F * unit},
                           {pin_x, center_y + 8.0F * unit}};
  canvas.Fill(cursor - 1, center_y - 10.0F * unit, cursor + pin_width + 1,
              center_y + 10.0F * unit, kInk, [&](float x, float y) {
                const float pin =
                    std::min(Circle(x, y, pin_x, head_y, 5.6F * unit),
                             Triangle(x, y, tip));
                return std::max(pin, -Circle(x, y, pin_x, head_y, 2.2F * unit));
              });
  cursor += pin_width + pin_gap;
  if (!title.empty()) {
    DrawText(&canvas, fonts->bold, title, cursor, center_y, kInk);
  }
  if (flag != nullptr) {
    DrawFlag(&canvas, *flag, cursor + title_width + flag_gap, center_y);
  }
  return Finish(canvas);
}

std::optional<Card> DrawHud(Fonts* fonts, float scale, float opacity,
                            bool show_fps, int fps, bool show_ping,
                            int ping_ms) {
  if (!OpenFonts(fonts, scale)) {
    return std::nullopt;
  }
  const float unit = scale;
  const float height = std::round(44.0F * unit);
  const float pad = 16.0F * unit;
  const float group_gap = 16.0F * unit;
  const float bars_width = 14.0F * unit;
  const float bars_gap = 6.0F * unit;
  const std::string fps_text = ReadingText(fps, " fps");
  const std::string ping_text = ReadingText(ping_ms, " ms");
  const float fps_text_width =
      static_cast<float>(TextWidth(fonts->bold, fps_text));
  const float ping_text_width =
      static_cast<float>(TextWidth(fonts->bold, ping_text));
  const float fps_width = std::max(
      fps_text_width, static_cast<float>(TextWidth(fonts->bold, "999 fps")));
  const float ping_width = std::max(
      ping_text_width, static_cast<float>(TextWidth(fonts->bold, "999 ms")));
  float width = pad * 2.0F;
  if (show_fps) {
    width += fps_width;
  }
  if (show_ping) {
    width += bars_width + bars_gap + ping_width;
  }
  if (show_fps && show_ping) {
    width += group_gap;
  }
  width = std::ceil(width);
  Canvas canvas(static_cast<int>(width), static_cast<int>(height));
  const float center_y = height / 2.0F;
  DrawCapsule(&canvas, width, height, Panel(opacity));

  float cursor = pad;
  if (show_fps) {
    DrawText(&canvas, fonts->bold, fps_text,
             cursor + (fps_width - fps_text_width) / 2.0F, center_y, kInk);
    cursor += fps_width + group_gap;
  }
  if (!show_ping) {
    return Finish(canvas);
  }

  Color ping_color = kMuted;
  int lit_bars = 0;
  if (ping_ms >= 0) {
    switch (RatePing(ping_ms)) {
      case PingRating::kGood:
        ping_color = kGood;
        lit_bars = 3;
        break;
      case PingRating::kFair:
        ping_color = kFair;
        lit_bars = 2;
        break;
      case PingRating::kPoor:
        ping_color = kPoor;
        lit_bars = 1;
        break;
    }
  }
  const float bar_heights[3] = {4.5F, 8.0F, 12.0F};
  const float bar_bottom = center_y + 6.0F * unit;
  const float ping_slack = (ping_width - ping_text_width) / 2.0F;
  cursor += ping_slack;
  for (int bar = 0; bar < 3; ++bar) {
    const float bar_width = 3.5F * unit;
    const float bar_left = cursor + bar * 5.25F * unit;
    const float bar_height = bar_heights[bar] * unit;
    canvas.Fill(bar_left - 1, bar_bottom - bar_height - 1,
                bar_left + bar_width + 1, bar_bottom + 1,
                bar < lit_bars ? ping_color : kBarOff, [&](float x, float y) {
                  return RoundedBox(x, y, bar_left + bar_width / 2.0F,
                                    bar_bottom - bar_height / 2.0F,
                                    bar_width / 2.0F, bar_height / 2.0F,
                                    bar_width / 2.0F);
                });
  }
  cursor += bars_width + bars_gap;
  DrawText(&canvas, fonts->bold, ping_text, cursor, center_y, kInk);
  return Finish(canvas);
}

float Eased(float progress) {
  return progress * progress * (3.0F - 2.0F * progress);
}

// How one overlay is drawn. Edit mode sets each its own.
struct Look {
  float scale = 0.0F;
  float opacity = 0.0F;
  bool operator==(const Look& other) const {
    return scale == other.scale && opacity == other.opacity;
  }
};

struct PopupContent {
  Look look;
  std::string place;
  bool flag = false;
  bool operator==(const PopupContent& other) const {
    return look == other.look && place == other.place && flag == other.flag;
  }
};

struct HudContent {
  Look look;
  bool show_fps = false;
  int fps = -1;
  bool show_ping = false;
  int ping_ms = -1;
  bool operator==(const HudContent& other) const {
    return look == other.look && show_fps == other.show_fps &&
           fps == other.fps && show_ping == other.show_ping &&
           ping_ms == other.ping_ms;
  }
};

// Draws one overlay again only when what it shows changes.
template <typename Content>
class Picture {
 public:
  ~Picture() { fonts_.Close(); }

  template <typename Draw>
  bool Show(const Content& content, std::uint64_t* last_id, Draw draw) {
    if (bitmap_ != nullptr && content == content_) return true;
    std::optional<Card> card = draw(&fonts_, content);
    if (!card.has_value()) return false;
    content_ = content;
    if (solid_ == nullptr || size_.width != card->width ||
        size_.height != card->height) {
      size_ = {card->width, card->height};
      Canvas canvas(size_.width, size_.height);
      DrawCapsule(&canvas, static_cast<float>(size_.width),
                  static_cast<float>(size_.height), Panel(1.0F));
      solid_ = ToBitmap(Finish(canvas), ++*last_id);
    }
    bitmap_ = ToBitmap(std::move(*card), ++*last_id);
    return true;
  }

  bool drawn() const { return bitmap_ != nullptr; }
  OverlaySize size() const { return size_; }
  const Content& content() const { return content_; }

  ItemLayer Layer(Item item, std::string_view name, const OverlayRect& at,
                  float opacity) const {
    ItemLayer layer;
    layer.item = item;
    layer.layer.bitmap = bitmap_;
    layer.layer.x = at.x;
    layer.layer.y = at.y;
    layer.layer.opacity = Eased(opacity);
    layer.radius = static_cast<float>(size_.height) / 2.0F;
    layer.solid = solid_;
    layer.name = name;
    return layer;
  }

 private:
  static std::shared_ptr<const OverlayBitmap> ToBitmap(Card card,
                                                       std::uint64_t id) {
    auto bitmap = std::make_shared<OverlayBitmap>();
    bitmap->id = id;
    bitmap->width = static_cast<std::uint32_t>(card.width);
    bitmap->height = static_cast<std::uint32_t>(card.height);
    bitmap->rgba = std::move(card.rgba);
    return bitmap;
  }

  Fonts fonts_;
  Content content_;
  OverlaySize size_;
  std::shared_ptr<const OverlayBitmap> bitmap_;
  std::shared_ptr<const OverlayBitmap> solid_;
};

void LogSettings(const OverlayConfig& config) {
  std::fprintf(
      stderr,
      "  [server-info] location %s, flag %s, fps %s, ping %s, stats at %s "
      "every %d ms, keys %s, edit key %s\n",
      config.location ? "on" : "off", config.location_flag ? "on" : "off",
      config.fps ? "on" : "off", config.ping ? "on" : "off",
      std::string(OverlayPositionName(config.position)).c_str(),
      config.update_interval_ms, config.keys ? "on" : "off",
      std::string(OverlayEditKeyName(config.edit_key)).c_str());
}

// The settings in use: the launch's, then what config.yaml and edit mode
// change.
class LiveSettings {
 public:
  LiveSettings(const ServerInfoOverlay::Options& options, Switches& switches)
      : file_(options.config_file),
        switches_(switches),
        config_(options.config),
        reloader_(options.baseline
                      ? OverlayConfigReloader(file_, *options.baseline)
                      : OverlayConfigReloader(file_, config_)) {}

  const OverlayConfig& config() const { return config_; }
  bool unsaved() const { return !unsaved_.empty(); }

  // True when they changed.
  bool Step(std::int64_t now) {
    bool changed = TakeClicks(now);
    if (unsaved() &&
        now - clicked_at_ >= std::chrono::microseconds(kSaveAfter).count()) {
      Save();
    }
    std::string error;
    if (const std::optional<OverlayConfig> next =
            reloader_.Reload(config_, &error)) {
      config_ = *next;
      changed = true;
    } else if (!error.empty()) {
      std::fprintf(stderr, "  [server-info] config not applied: %s\n",
                   error.c_str());
    }
    return changed;
  }

  void Finish() {
    TakeClicks(0);
    if (unsaved()) Save();
  }

 private:
  bool TakeClicks(std::int64_t now) {
    const std::vector<Switches::Change> changes = switches_.Take();
    if (changes.empty()) return false;
    const OverlayConfig before = config_;
    for (const Switches::Change& change : changes) change(config_);
    for (auto& edit : nightcap::overlay::EditsBetween(before, config_)) {
      const auto same = std::find_if(
          unsaved_.begin(), unsaved_.end(),
          [&](const auto& old) { return old.first == edit.first; });
      if (same == unsaved_.end()) {
        unsaved_.push_back(std::move(edit));
      } else {
        *same = std::move(edit);
      }
    }
    clicked_at_ = now;
    return true;
  }

  void Save() {
    const auto edits = std::exchange(unsaved_, {});
    if (file_.empty()) return;
    const std::string error = nightcap::overlay::SaveEdits(file_, edits);
    if (!error.empty()) {
      std::fprintf(stderr, "  [server-info] overlay settings not saved: %s\n",
                   error.c_str());
    }
  }

  std::filesystem::path file_;
  Switches& switches_;
  OverlayConfig config_;
  OverlayConfigReloader reloader_;
  nightcap::overlay::ConfigEdits unsaved_;
  std::int64_t clicked_at_ = 0;
};

// When the location popup is up.
class Notice {
 public:
  explicit Notice(std::uint64_t join) : join_(join) {}

  bool Step(const ServerSnapshot& server, bool wanted, bool again,
            std::int64_t now) {
    if (server.join != join_) {
      join_ = server.join;
      joined_at_ = now;
      armed_ = true;
    }
    const bool known = !server.location.empty();
    if (armed_ && server.in_game && wanted &&
        (known || now - joined_at_ >= kNoticeWaitForPlaceUs)) {
      armed_ = false;
      if (known) until_ = now + kNoticeUs;
    }
    if (again) {
      if (server.in_game && wanted && known) {
        until_ = now + kNoticeUs;
        std::fprintf(stderr, "  [server-info] showing the location again\n");
      } else {
        std::fprintf(stderr,
                     "  [server-info] no location to show (in game %s, "
                     "location %s)\n",
                     server.in_game ? "yes" : "no", wanted ? "on" : "off");
      }
    }
    return wanted && now < until_;
  }

 private:
  std::uint64_t join_;
  std::int64_t joined_at_ = 0;
  std::int64_t until_ = 0;
  bool armed_ = false;
};

// The numbers on screen, which change only every so often.
class Readout {
 public:
  void Step(std::uint64_t presented, std::optional<int> ping, int interval_ms,
            std::int64_t now) {
    const std::int64_t interval = std::int64_t{interval_ms} * 1000;
    if (frames_at_ == 0 || presented < frames_) {
      frames_ = presented;
      frames_at_ = now;
    } else if (now - frames_at_ >= interval) {
      fps_ = static_cast<int>(
          std::lround(static_cast<double>(presented - frames_) * kSecondUs /
                      static_cast<double>(now - frames_at_)));
      frames_ = presented;
      frames_at_ = now;
    }
    if (ping.has_value() != (ping_ >= 0) || now - ping_at_ >= interval) {
      ping_ = ping.value_or(-1);
      ping_at_ = now;
    }
  }

  int fps() const { return fps_; }
  int ping() const { return ping_; }

 private:
  std::uint64_t frames_ = 0;
  std::int64_t frames_at_ = 0;
  int fps_ = -1;
  int ping_ = -1;
  std::int64_t ping_at_ = 0;
};

class Fade {
 public:
  void Step(bool shown, std::int64_t elapsed) {
    shown_ = shown;
    opacity_ = StepFade(opacity_, shown, elapsed, kFadeUs);
  }
  void Clear() {
    opacity_ = 0.0F;
    shown_ = false;
  }
  bool moving() const { return opacity_ != (shown_ ? 1.0F : 0.0F); }
  float opacity() const { return opacity_; }
  bool visible() const { return opacity_ > 0.0F; }

 private:
  float opacity_ = 0.0F;
  bool shown_ = false;
};

// Draws the two into the stack.
class Bubbles {
 public:
  explicit Bubbles(Stack& stack)
      : stack_(stack), text_(nightcap::overlay::MakeTextDrawer()) {}

  bool fading() const { return popup_fade_.moving() || hud_fade_.moving(); }

  Look LookOf(Item item) const {
    const nightcap::overlay::Style style = stack_.StyleOf(item);
    return {stack_.scale() * style.size, style.opacity};
  }

  // Without a content that one fades out as it last was.
  void Show(const std::optional<PopupContent>& popup,
            const std::optional<HudContent>& hud, const OverlayConfig& config,
            std::int64_t now) {
    // A fade that starts after an idle tick advances by one fade frame, not by
    // the whole idle wait.
    const std::int64_t elapsed = fading() ? now - stepped_at_ : kFadeTickUs;
    stepped_at_ = now;
    popup_fade_.Step(popup.has_value(), elapsed);
    hud_fade_.Step(hud.has_value(), elapsed);
    const bool drawn =
        (!popup || popup_.Show(*popup, &last_id_,
                               [](Fonts* fonts, const PopupContent& content) {
                                 return DrawPopup(fonts, content.look.scale,
                                                  content.look.opacity,
                                                  content.place, content.flag);
                               })) &&
        (!hud || hud_.Show(*hud, &last_id_,
                           [](Fonts* fonts, const HudContent& content) {
                             return DrawHud(fonts, content.look.scale,
                                            content.look.opacity,
                                            content.show_fps, content.fps,
                                            content.show_ping, content.ping_ms);
                           }));
    if (!drawn) {
      Hide();
      return;
    }
    Publish(config);
  }

  void Hide() {
    popup_fade_.Clear();
    hud_fade_.Clear();
    std::array<ItemLayer, 2> hidden;
    hidden[0].item = Item::kLocation;
    hidden[1].item = Item::kStats;
    stack_.Show(hidden.data(), hidden.size());
  }

 private:
  void Publish(const OverlayConfig& config) {
    const bool popup_on = popup_fade_.visible() && popup_.drawn();
    const bool hud_on = hud_fade_.visible() && hud_.drawn();
    const auto lay_out = [&](bool with_popup, bool with_hud) {
      return LayOutOverlay(config.position, static_cast<int>(stack_.width()),
                           static_cast<int>(stack_.height()),
                           with_popup ? popup_.size() : OverlaySize{},
                           with_hud ? hud_.size() : OverlaySize{},
                           stack_.scale(), Eased(popup_fade_.opacity()),
                           config.location_offset);
    };
    // They make room for each other only while both sit where Settings puts
    // them.
    const bool apart =
        stack_.moved(Item::kLocation) || stack_.moved(Item::kStats);
    const OverlayLayout together = lay_out(popup_on, hud_on);
    const OverlayRect popup_at =
        apart ? lay_out(popup_on, false).popup : together.popup;
    const OverlayRect hud_at =
        apart ? lay_out(false, hud_on).hud : together.hud;

    std::array<ItemLayer, 2> layers;
    layers[0].item = Item::kLocation;
    layers[1].item = Item::kStats;
    if (popup_on) {
      layers[0] = popup_.Layer(Item::kLocation, "Server location", popup_at,
                               popup_fade_.opacity());
      AddSlot(&layers[0], &popup_slot_);
    }
    if (hud_on) {
      layers[1] =
          hud_.Layer(Item::kStats, "Ping/FPS", hud_at, hud_fade_.opacity());
      layers[1].corner = config.position == OverlayPosition::kBottomLeft;
      AddSlot(&layers[1], &hud_slot_);
    }
    stack_.Show(layers.data(), layers.size());
  }

  void AddSlot(ItemLayer* layer, nightcap::overlay::Slot* slot) {
    if (!stack_.editing()) return;
    const nightcap::overlay::SlotLook look{
        {layer->layer.bitmap->width, layer->layer.bitmap->height},
        layer->radius,
        stack_.panel_scale(),
        std::string(layer->name)};
    layer->slot = slot->Paint(look, text_, ++last_id_);
  }

  Stack& stack_;
  nightcap::overlay::TextDrawer text_;
  Picture<PopupContent> popup_;
  Picture<HudContent> hud_;
  nightcap::overlay::Slot popup_slot_;
  nightcap::overlay::Slot hud_slot_;
  Fade popup_fade_;
  Fade hud_fade_;
  std::int64_t stepped_at_ = 0;
  std::uint64_t last_id_ = 0;
};

// What drawing them took, for reports of a slow game.
void LogCost(std::int64_t started) {
  timespec used{};
  if (clock_gettime(CLOCK_THREAD_CPUTIME_ID, &used) != 0) return;
  std::fprintf(stderr,
               "  [server-info] overlays used %.1f ms of CPU in %.0f s\n",
               static_cast<double>(used.tv_sec) * 1e3 +
                   static_cast<double>(used.tv_nsec) / 1e6,
               static_cast<double>(MonotonicMicros() - started) / kSecondUs);
}

std::string KeyLabel(std::uint32_t code) {
  const auto* key = nightcap::runtime::FindKeyByCode(static_cast<int>(code));
  return key != nullptr ? std::string(key->label) : std::string();
}

}  // namespace

ServerInfoOverlay::ServerInfoOverlay(ServerMonitor& monitor, Options options)
    : monitor_(monitor), options_(std::move(options)) {}

ServerInfoOverlay::~ServerInfoOverlay() { Stop(); }

void ServerInfoOverlay::Start() {
  if (started_) {
    return;
  }
  {
    std::lock_guard<std::mutex> lock(g_instance_mutex);
    if (g_instance != nullptr) {
      return;
    }
    g_instance = this;
  }
  started_ = true;
  stopping_ = false;
  stack_ = Stack::Create(options_.places_file);
  switches_ = std::make_shared<Switches>(stack_, [this] { Wake(); });
  keys_ = std::make_unique<nightcap::overlay::KeysOverlay>(
      stack_, nightcap::overlay::MakeTextDrawer());
  auto editor = std::make_shared<nightcap::overlay::Editor>(
      stack_, nightcap::overlay::MakeTextDrawer(), &KeyLabel);
  editor->SetControls(switches_->ForEditor());
  nightcap::overlay::SetEditor(std::move(editor));
  Apply(options_.config);
  worker_ = std::thread(&ServerInfoOverlay::Run, this);
}

void ServerInfoOverlay::Stop() {
  if (!started_) {
    return;
  }
  // Closes edit mode, which still wakes the worker.
  nightcap::overlay::SetEditor(nullptr);
  monitor_.WantLocation(ServerMonitor::Wanter::kOverlay, false);
  monitor_.WantPing(ServerMonitor::Wanter::kOverlay, false);
  {
    std::lock_guard<std::mutex> lock(wait_mutex_);
    stopping_ = true;
  }
  wake_.notify_all();
  if (worker_.joinable()) {
    worker_.join();
  }
  keys_.reset();
  stack_->FinishSaving();
  std::lock_guard<std::mutex> lock(g_instance_mutex);
  if (g_instance == this) {
    g_instance = nullptr;
  }
  started_ = false;
}

void ServerInfoOverlay::Wake() {
  {
    std::lock_guard<std::mutex> lock(wait_mutex_);
    woken_ = true;
  }
  wake_.notify_all();
}

void ServerInfoOverlay::Apply(const OverlayConfig& config) {
  stack_->SetBase(Item::kLocation, std::to_string(config.location_offset));
  stack_->SetBase(Item::kStats,
                  std::string(OverlayPositionName(config.position)));
  switches_->Note(config);
  if (const auto editor = nightcap::overlay::CurrentEditor()) {
    editor->SetKey(static_cast<std::uint32_t>(config.edit_key));
  }
  monitor_.WantLocation(ServerMonitor::Wanter::kOverlay, config.location);
  monitor_.WantPing(ServerMonitor::Wanter::kOverlay, config.ping);
}

void ServerInfoOverlay::Run() {
  const std::int64_t started = MonotonicMicros();
  const bool ttf_ready = TTF_Init();
  {
    LiveSettings settings(options_, *switches_);
    Notice notice(monitor_.Snapshot().join);
    Readout readout;
    Bubbles bubbles(*stack_);
    std::unique_ptr<Stack::Attachment> attachment;
    std::string place;
    bool was_editing = false;
    bool was_playing = false;
    LogSettings(settings.config());
    keys_->Apply(nightcap::overlay::KeysFrom(settings.config()));
    for (;;) {
      bool show_again = false;
      {
        std::unique_lock<std::mutex> lock(wait_mutex_);
        wake_.wait_for(lock,
                       bubbles.fading()     ? kFadeTick
                       : settings.unsaved() ? kSaveAfter
                                            : kTick,
                       [this] { return stopping_ || woken_ || show_again_; });
        if (stopping_) {
          break;
        }
        woken_ = false;
        show_again = std::exchange(show_again_, false);
      }
      const std::int64_t now = MonotonicMicros();
      const bool changed = settings.Step(now);
      const OverlayConfig& config = settings.config();
      const bool editing = stack_->editing();
      if (changed) {
        Apply(config);
        LogSettings(config);
      }
      if (changed || editing != was_editing) {
        keys_->Apply(nightcap::overlay::KeysFrom(config));
        was_editing = editing;
      }
      const ServerSnapshot server = monitor_.Snapshot();
      if (server.in_session != was_playing) {
        was_playing = server.in_session;
        keys_->SetInGame(was_playing);
      }
      const window::WindowViewportSnapshot viewport =
          window::GetWindowViewportSnapshot();
      if (viewport.valid()) {
        nightcap::graphics::SetOverlayScale(
            static_cast<float>(viewport.pixel_width) /
            static_cast<float>(viewport.logical_width));
      }
      const bool notice_up =
          notice.Step(server, config.location, show_again, now);
      if (!config.location && !config.fps && !config.ping && !editing) {
        if (attachment != nullptr) {
          bubbles.Hide();
          attachment.reset();
        }
        continue;
      }
      if (attachment == nullptr) {
        attachment = stack_->Attach([this] { Wake(); });
      }
      readout.Step(stack_->presented(), server.ping_ms,
                   config.update_interval_ms, now);
      if (!ttf_ready || stack_->width() == 0 || stack_->height() == 0) {
        bubbles.Hide();
        continue;
      }
      // Edit mode also needs the picture of what is off, for where and how
      // large it would be.
      const OverlayConfig shown =
          editing ? switches_->Previewed(config) : config;
      std::optional<PopupContent> popup;
      if (editing || notice_up) {
        if (!server.location.empty()) {
          place = server.location;
        } else if (place.empty()) {
          place = options_.last_place.empty() ? "Server location"
                                              : options_.last_place;
        }
        popup = PopupContent{bubbles.LookOf(Item::kLocation), place,
                             config.location_flag};
      }
      std::optional<HudContent> hud;
      if ((shown.fps || shown.ping) && (editing || server.in_session)) {
        hud = HudContent{bubbles.LookOf(Item::kStats), shown.fps,
                         shown.fps ? readout.fps() : -1, shown.ping,
                         shown.ping ? readout.ping() : -1};
      }
      bubbles.Show(popup, hud, config, now);
    }
    bubbles.Hide();
    settings.Finish();
  }
  if (ttf_ready) {
    TTF_Quit();
  }
  LogCost(started);
}

void ServerInfoOverlay::ShowLocationAgain() {
  std::lock_guard<std::mutex> lock(g_instance_mutex);
  if (g_instance == nullptr) {
    std::fprintf(stderr, "  [server-info] no overlay to show the location\n");
    return;
  }
  {
    std::lock_guard<std::mutex> wait_lock(g_instance->wait_mutex_);
    g_instance->show_again_ = true;
  }
  g_instance->wake_.notify_all();
}

}  // namespace mocktail::runtime
