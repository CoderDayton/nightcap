#include "runtime/server_info_overlay.h"

#include <SDL3/SDL.h>
#include <SDL3_ttf/SDL_ttf.h>
#include <fontconfig/fontconfig.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <memory>
#include <optional>
#include <utility>

#include "runtime/hud_font.h"
#include "runtime/server_info.h"
#include "window/window.h"

namespace mocktail::runtime {
namespace {

constexpr std::int64_t kSecondUs = 1000000;
constexpr std::int64_t kNoticeUs = 6 * kSecondUs;
constexpr std::int64_t kNoticeWaitForPlaceUs = 3 * kSecondUs;
constexpr auto kTick = std::chrono::milliseconds(250);
constexpr auto kFadeTick = std::chrono::milliseconds(16);
constexpr std::int64_t kFadeUs = 200000;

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
constexpr Color kPanel = Hex(0x121215, 0.75F);
constexpr Color kInk = Hex(0xFFFFFF);
constexpr Color kMuted = Hex(0xFFFFFF, 0.72F);
constexpr Color kBarOff = Hex(0xFFFFFF, 0.25F);
constexpr Color kGood = Hex(0x3FD47D);
constexpr Color kFair = Hex(0xF5C542);
constexpr Color kPoor = Hex(0xFF5A5F);

std::int64_t MonotonicMicros() {
  timespec now{};
  clock_gettime(CLOCK_MONOTONIC, &now);
  return static_cast<std::int64_t>(now.tv_sec) * kSecondUs +
         now.tv_nsec / 1000;
}

std::mutex g_instance_mutex;
ServerInfoOverlay* g_instance = nullptr;
std::atomic<bool> g_may_present{false};

class Canvas {
 public:
  Canvas(int width, int height)
      : width_(width), height_(height),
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
      bytes[index + 3] =
          static_cast<std::uint8_t>(std::lround(alpha * 255.0F));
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
  SDL_Surface* rendered =
      TTF_RenderText_Blended(font, text.c_str(), 0, SDL_Color{255, 255, 255, 255});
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
    const std::uint8_t* row = pixels + static_cast<std::size_t>(y) * surface->pitch;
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

// kFlagSamples times the size to draw it at, with premultiplied alpha. Null when
// the font has no such flag. `fonts` is already open.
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
  const Surface rendered(TTF_RenderText_Blended(
      fonts->emoji, flag.c_str(), 0, SDL_Color{255, 255, 255, 255}));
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
        canvas->Blend(
            x0 + x / kFlagSamples, top + (y - first) / kFlagSamples,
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
    return RoundedBox(x, y, width / 2.0F, center_y, width / 2.0F,
                      height / 2.0F, height / 2.0F);
  });
}

std::string ReadingText(int value, const char* unit) {
  return (value >= 0 ? std::to_string(value) : std::string("--")) + unit;
}

std::optional<Card> DrawPopup(Fonts* fonts, float scale,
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
      title.empty() ? 0.0F
                    : static_cast<float>(TextWidth(fonts->bold, title));
  const float flag_gap =
      flag != nullptr && !title.empty() ? 7.0F * unit : 0.0F;
  const float flag_width =
      flag != nullptr ? std::ceil(static_cast<float>(flag->w) / kFlagSamples)
                      : 0.0F;
  const float width = std::ceil(pad_left + pin_width + pin_gap + title_width +
                                flag_gap + flag_width + pad_right);
  Canvas canvas(static_cast<int>(width), static_cast<int>(height));
  const float center_y = height / 2.0F;
  DrawCapsule(&canvas, width, height, kPanel);

  float cursor = pad_left;
  const float pin_x = cursor + pin_width / 2.0F;
  const float head_y = center_y - 2.5F * unit;
  const float tip[3][2] = {{pin_x - 5.0F * unit, head_y + 2.2F * unit},
                           {pin_x + 5.0F * unit, head_y + 2.2F * unit},
                           {pin_x, center_y + 8.0F * unit}};
  canvas.Fill(cursor - 1, center_y - 10.0F * unit, cursor + pin_width + 1,
              center_y + 10.0F * unit, kInk, [&](float x, float y) {
                const float pin = std::min(
                    Circle(x, y, pin_x, head_y, 5.6F * unit),
                    Triangle(x, y, tip));
                return std::max(pin,
                                -Circle(x, y, pin_x, head_y, 2.2F * unit));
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

std::optional<Card> DrawHud(Fonts* fonts, float scale, bool show_fps, int fps,
                            bool show_ping, int ping_ms) {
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
  DrawCapsule(&canvas, width, height, kPanel);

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

void Blit(const Card& card, const OverlayRect& at, const OverlayRect& bounds,
          float opacity, std::vector<std::uint8_t>* rgba) {
  const float eased = Eased(opacity);
  const int left = at.x - bounds.x;
  const int top = at.y - bounds.y;
  for (int y = 0; y < card.height; ++y) {
    const int row = top + y;
    if (row < 0 || row >= bounds.height) {
      continue;
    }
    for (int x = 0; x < card.width; ++x) {
      const int column = left + x;
      if (column < 0 || column >= bounds.width) {
        continue;
      }
      const std::uint8_t* source =
          &card.rgba[(static_cast<std::size_t>(y) * card.width + x) * 4];
      std::uint8_t* target =
          &(*rgba)[(static_cast<std::size_t>(row) * bounds.width + column) * 4];
      std::memcpy(target, source, 3);
      target[3] = static_cast<std::uint8_t>(std::lround(source[3] * eased));
    }
  }
}

}

namespace {

void LogSettings(const OverlayConfig& config) {
  std::fprintf(stderr,
               "  [server-info] location %s, flag %s, fps %s, ping %s, "
               "stats at %s\n",
               config.location ? "on" : "off",
               config.location_flag ? "on" : "off", config.fps ? "on" : "off",
               config.ping ? "on" : "off",
               std::string(OverlayPositionName(config.position)).c_str());
}

}

bool ServerInfoOverlay::Content::operator==(const Content& other) const {
  return visible == other.visible && show_popup == other.show_popup &&
         show_hud == other.show_hud && popup_alpha == other.popup_alpha &&
         hud_alpha == other.hud_alpha && place == other.place &&
         place_flag == other.place_flag &&
         ping_ms == other.ping_ms && fps == other.fps &&
         show_fps == other.show_fps && show_ping == other.show_ping &&
         position == other.position &&
         location_offset == other.location_offset &&
         pixel_width == other.pixel_width &&
         pixel_height == other.pixel_height && scale == other.scale;
}

ServerInfoOverlay::ServerInfoOverlay(
    ServerMonitor& monitor, OverlayConfig config,
    std::filesystem::path config_file,
    std::optional<OverlayConfigReloader::Baseline> baseline)
    : monitor_(monitor),
      config_(config),
      config_file_(std::move(config_file)),
      baseline_(baseline) {}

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
  worker_ = std::thread(&ServerInfoOverlay::Run, this);
  LogSettings(config_);
}

void ServerInfoOverlay::Stop() {
  if (!started_) {
    return;
  }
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
  g_may_present.store(false, std::memory_order_release);
  std::lock_guard<std::mutex> lock(g_instance_mutex);
  if (g_instance == this) {
    g_instance = nullptr;
  }
  started_ = false;
}

void ServerInfoOverlay::Run() {
  const bool ttf_ready = TTF_Init();
  Fonts fonts;
  std::uint64_t seen_join = monitor_.Snapshot().join;
  std::int64_t joined_at = 0;
  std::int64_t notice_until = 0;
  bool notice_armed = false;
  OverlayConfig config = config_;
  OverlayConfigReloader reloader =
      baseline_ ? OverlayConfigReloader(config_file_, *baseline_)
                : OverlayConfigReloader(config_file_, config);
  bool hud_fps = config.fps;
  bool hud_ping = config.ping;
  float popup_opacity = 0.0F;
  float hud_opacity = 0.0F;
  bool fading = false;
  std::int64_t faded_at = MonotonicMicros();
  Content popup_drawn;
  std::optional<Card> popup_card;
  Content hud_drawn;
  std::optional<Card> hud_card;
  for (;;) {
    bool show_again = false;
    {
      std::unique_lock<std::mutex> lock(wait_mutex_);
      wake_.wait_for(lock, fading ? kFadeTick : kTick,
                     [this] { return stopping_ || show_again_; });
      if (stopping_) {
        break;
      }
      show_again = std::exchange(show_again_, false);
    }
    std::int64_t now = MonotonicMicros();
    std::string reload_error;
    if (const std::optional<OverlayConfig> changed =
            reloader.Reload(config, &reload_error)) {
      config = *changed;
      LogSettings(config);
    } else if (!reload_error.empty()) {
      std::fprintf(stderr, "  [server-info] config not applied: %s\n",
                   reload_error.c_str());
    }
    const bool looks_up = config.location;
    const bool shows_hud = config.fps || config.ping;
    monitor_.WantLocation(ServerMonitor::Wanter::kOverlay, looks_up);
    monitor_.WantPing(ServerMonitor::Wanter::kOverlay, config.ping);
    if (shows_hud) {
      hud_fps = config.fps;
      hud_ping = config.ping;
    }
    const ServerSnapshot server = monitor_.Snapshot();
    if (server.join != seen_join) {
      seen_join = server.join;
      joined_at = now;
      notice_armed = true;
    }
    const std::string& place = server.location;
    const bool in_game = server.in_game;
    const std::optional<int> ping = server.ping_ms;
    const int fps = server.fps;
    if (notice_armed && in_game && looks_up &&
        (!place.empty() || now - joined_at >= kNoticeWaitForPlaceUs)) {
      notice_armed = false;
      if (!place.empty()) {
        notice_until = now + kNoticeUs;
      }
    }
    if (show_again) {
      if (in_game && looks_up && !place.empty()) {
        notice_until = now + kNoticeUs;
        std::fprintf(stderr, "  [server-info] showing the location again\n");
      } else {
        std::fprintf(stderr,
                     "  [server-info] no location to show (in game %s, "
                     "location %s)\n",
                     in_game ? "yes" : "no", looks_up ? "on" : "off");
      }
    }
    const window::WindowViewportSnapshot viewport =
        window::GetWindowViewportSnapshot();
    const bool can_show = ttf_ready && viewport.valid();
    const bool want_popup = can_show && looks_up && now < notice_until;
    const bool want_hud = can_show && shows_hud && in_game &&
                          StatsHaveSomethingToShow(hud_fps, hud_ping, ping);
    if (!can_show) {
      popup_opacity = 0.0F;
      hud_opacity = 0.0F;
    }
    // A fade that starts after an idle tick advances by one fade frame, not
    // by the whole idle wait.
    const std::int64_t elapsed =
        fading ? now - faded_at
               : std::chrono::duration_cast<std::chrono::microseconds>(
                     kFadeTick)
                     .count();
    popup_opacity = StepFade(popup_opacity, want_popup, elapsed, kFadeUs);
    hud_opacity = StepFade(hud_opacity, want_hud, elapsed, kFadeUs);
    faded_at = now;
    fading = popup_opacity != (want_popup ? 1.0F : 0.0F) ||
             hud_opacity != (want_hud ? 1.0F : 0.0F);

    Content content;
    content.show_popup = popup_opacity > 0.0F;
    content.show_hud = hud_opacity > 0.0F;
    content.popup_alpha =
        static_cast<int>(std::lround(popup_opacity * 255.0F));
    content.hud_alpha = static_cast<int>(std::lround(hud_opacity * 255.0F));
    content.visible = content.show_popup || content.show_hud;
    if (content.visible) {
      if (content.show_popup) {
        content.place = place;
        content.place_flag = config.location_flag;
      }
      if (content.show_hud) {
        content.show_fps = hud_fps;
        content.show_ping = hud_ping && ping.has_value();
        content.fps = hud_fps ? fps : -1;
        content.ping_ms = hud_ping ? ping.value_or(-1) : -1;
        content.position = config.position;
      }
      content.location_offset = config.location_offset;
      content.pixel_width = viewport.pixel_width;
      content.pixel_height = viewport.pixel_height;
      content.scale = static_cast<float>(viewport.pixel_width) /
                      static_cast<float>(viewport.logical_width);
    }
    {
      std::lock_guard<std::mutex> lock(frame_mutex_);
      if (content == shown_) {
        continue;
      }
    }
    if (!content.visible) {
      Hide(content);
      continue;
    }
    if (content.show_popup &&
        (!popup_card.has_value() || popup_drawn.place != content.place ||
         popup_drawn.place_flag != content.place_flag ||
         popup_drawn.scale != content.scale)) {
      popup_card = DrawPopup(&fonts, content.scale, content.place,
                             content.place_flag);
      popup_drawn = content;
    }
    if (content.show_hud &&
        (!hud_card.has_value() || hud_drawn.fps != content.fps ||
         hud_drawn.ping_ms != content.ping_ms ||
         hud_drawn.show_fps != content.show_fps ||
         hud_drawn.show_ping != content.show_ping ||
         hud_drawn.scale != content.scale)) {
      hud_card = DrawHud(&fonts, content.scale, content.show_fps, content.fps,
                         content.show_ping, content.ping_ms);
      hud_drawn = content;
    }
    if ((content.show_popup && !popup_card.has_value()) ||
        (content.show_hud && !hud_card.has_value())) {
      content.visible = false;
      popup_opacity = 0.0F;
      hud_opacity = 0.0F;
      fading = false;
      Hide(content);
      continue;
    }
    const OverlayLayout layout = LayOutOverlay(
        content.position, content.pixel_width, content.pixel_height,
        content.show_popup ? OverlaySize{popup_card->width, popup_card->height}
                           : OverlaySize{},
        content.show_hud ? OverlaySize{hud_card->width, hud_card->height}
                         : OverlaySize{},
        content.scale,
        Eased(popup_opacity), content.location_offset);
    std::vector<std::uint8_t> rgba(
        static_cast<std::size_t>(layout.bounds.width) * layout.bounds.height *
            4,
        0);
    if (content.show_popup) {
      Blit(*popup_card, layout.popup, layout.bounds, popup_opacity, &rgba);
    }
    if (content.show_hud) {
      Blit(*hud_card, layout.hud, layout.bounds, hud_opacity, &rgba);
    }
    const OverlayRect at = layout.bounds;
    std::lock_guard<std::mutex> lock(frame_mutex_);
    shown_ = content;
    rgba_ = std::move(rgba);
    ++revision_;
    frame_ = {};
    frame_.visible = 1;
    frame_.revision = kRevisionBit | revision_;
    frame_.coordinate_width = static_cast<std::uint32_t>(content.pixel_width);
    frame_.coordinate_height = static_cast<std::uint32_t>(content.pixel_height);
    frame_.x = at.x;
    frame_.y = at.y;
    frame_.width = static_cast<std::uint32_t>(at.width);
    frame_.height = static_cast<std::uint32_t>(at.height);
    frame_.row_bytes = frame_.width * 4U;
    frame_.rgba_bytes = static_cast<std::uint64_t>(frame_.row_bytes) *
                        frame_.height;
    g_may_present.store(true, std::memory_order_release);
  }
  fonts.Close();
  if (ttf_ready) {
    TTF_Quit();
  }
}

void ServerInfoOverlay::Hide(const Content& content) {
  std::lock_guard<std::mutex> lock(frame_mutex_);
  shown_ = content;
  frame_ = {};
  rgba_.clear();
  g_may_present.store(false, std::memory_order_release);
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

bool ServerInfoOverlay::MayPresent() {
  return g_may_present.load(std::memory_order_acquire);
}

bool ServerInfoOverlay::QueryFrame(MocktailTextOverlayFrameInfo* frame) {
  std::lock_guard<std::mutex> lock(g_instance_mutex);
  if (g_instance == nullptr || frame == nullptr) {
    return false;
  }
  std::lock_guard<std::mutex> frame_lock(g_instance->frame_mutex_);
  *frame = g_instance->frame_;
  return frame->visible != 0;
}

bool ServerInfoOverlay::CopyFrame(std::uint64_t revision, void* rgba,
                                  std::size_t rgba_capacity) {
  std::lock_guard<std::mutex> lock(g_instance_mutex);
  if (g_instance == nullptr || rgba == nullptr) {
    return false;
  }
  std::lock_guard<std::mutex> frame_lock(g_instance->frame_mutex_);
  const ServerInfoOverlay& self = *g_instance;
  if (self.frame_.visible == 0 || self.frame_.revision != revision ||
      rgba_capacity < self.rgba_.size()) {
    return false;
  }
  std::memcpy(rgba, self.rgba_.data(), self.rgba_.size());
  return true;
}

}
