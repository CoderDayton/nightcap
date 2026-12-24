#include "runtime/server_info.h"

#include <arpa/inet.h>
#include <sys/stat.h>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <utility>

#include <nlohmann/json.hpp>

#include "runtime/environment.h"
#include "runtime/runtime_config_file.h"

namespace mocktail::runtime {

std::optional<GameServerEndpoint> ParseGameServerLog(std::string_view message) {
  constexpr std::string_view kAddress = "UDMUX Address = ";
  constexpr std::string_view kPort = "Port = ";
  const std::size_t address_begin = message.find(kAddress);
  if (address_begin == std::string_view::npos) {
    return std::nullopt;
  }
  const std::string_view rest = message.substr(address_begin + kAddress.size());
  const std::size_t comma = rest.find(',');
  if (comma == std::string_view::npos || comma > INET_ADDRSTRLEN) {
    return std::nullopt;
  }
  GameServerEndpoint endpoint;
  endpoint.address = std::string(rest.substr(0, comma));
  in_addr parsed{};
  if (inet_pton(AF_INET, endpoint.address.c_str(), &parsed) != 1) {
    return std::nullopt;
  }
  const std::size_t port_begin = rest.find(kPort, comma);
  if (port_begin == std::string_view::npos) {
    return std::nullopt;
  }
  const std::string_view digits = rest.substr(port_begin + kPort.size());
  unsigned int port = 0;
  const auto [end, error] =
      std::from_chars(digits.data(), digits.data() + digits.size(), port);
  if (error != std::errc() || end == digits.data() || port == 0 ||
      port > 65535) {
    return std::nullopt;
  }
  endpoint.port = static_cast<std::uint16_t>(port);
  return endpoint;
}

std::optional<std::uint32_t> ParseDatacenterIdLog(std::string_view message) {
  constexpr std::string_view kKey = "DatacenterId=";
  const std::size_t begin = message.find(kKey);
  if (begin == std::string_view::npos) return std::nullopt;
  const std::string_view digits = message.substr(begin + kKey.size());
  std::uint32_t id = 0;
  const auto [end, error] = std::from_chars(digits.data(), digits.data() + digits.size(), id);
  if (error != std::errc() || end == digits.data() || id == 0) return std::nullopt;
  return id;
}

std::string ParseIpInfoPlace(const nlohmann::json& document) {
  if (!document.is_object()) {
    return {};
  }
  const auto text = [&document](const char* key) {
    const auto found = document.find(key);
    return found != document.end() && found->is_string()
               ? found->get<std::string>()
               : std::string();
  };
  const auto bogon = document.find("bogon");
  if (bogon != document.end() && bogon->is_boolean() && bogon->get<bool>()) {
    return {};
  }
  std::string place = text("city");
  // Roblox's head office, given for blocks ipinfo cannot place.
  if (place == "San Mateo" && text("org").rfind("AS22697 ", 0) == 0) {
    return {};
  }
  if (place.empty()) {
    place = text("region");
  }
  const std::string country = text("country");
  if (place.empty()) {
    return country;
  }
  return country.empty() ? place : place + ", " + country;
}

FlaggedPlace SplitCountryFlag(std::string_view place) {
  constexpr std::string_view kSeparator = ", ";
  const std::size_t separator = place.rfind(kSeparator);
  const bool named = separator != std::string_view::npos;
  const std::string_view code =
      named ? place.substr(separator + kSeparator.size()) : place;
  const auto is_letter = [](char c) { return c >= 'A' && c <= 'Z'; };
  if (code.size() != 2 || !is_letter(code[0]) || !is_letter(code[1])) {
    return {std::string(place), {}};
  }
  FlaggedPlace split{std::string(named ? place.substr(0, separator) : ""), {}};
  for (const char letter : code) {
    // U+1F1E6, the first regional indicator, is F0 9F 87 A6.
    split.flag += "\xF0\x9F\x87";
    split.flag += static_cast<char>(0xA6 + (letter - 'A'));
  }
  return split;
}

bool StatsHaveSomethingToShow(bool fps_on, bool ping_on, std::optional<int> ping_ms) {
  return fps_on || (ping_on && ping_ms.has_value());
}
PingRating RatePing(int ping_ms) {
  if (ping_ms < 80) {
    return PingRating::kGood;
  }
  return ping_ms < 160 ? PingRating::kFair : PingRating::kPoor;
}

OverlayPoint PlaceOverlay(OverlayPosition position, int view_width,
                          int view_height, int width, int height,
                          int top_margin, int margin) {
  int x = margin;
  switch (position) {
    case OverlayPosition::kTopCenter:
    case OverlayPosition::kBottomCenter:
      x = (view_width - width) / 2;
      break;
    case OverlayPosition::kTopRight:
    case OverlayPosition::kBottomRight:
      x = view_width - width - margin;
      break;
    case OverlayPosition::kBottomLeft:
      break;
  }
  const bool bottom = position == OverlayPosition::kBottomLeft ||
                      position == OverlayPosition::kBottomCenter ||
                      position == OverlayPosition::kBottomRight;
  int y = bottom ? view_height - height - margin : top_margin;
  x = std::clamp(x, 0, std::max(0, view_width - width));
  y = std::clamp(y, 0, std::max(0, view_height - height));
  return {x, y};
}

OverlayLayout LayOutOverlay(OverlayPosition hud_position, int view_width,
                            int view_height, OverlaySize popup,
                            OverlaySize hud, float scale,
                            float popup_presence, int popup_top) {
  const auto popup_margin = static_cast<float>(popup_top);
  constexpr float kBelowTopBarMargin = 64.0F;
  constexpr float kEdgeMargin = 24.0F;
  const auto scaled = [scale](float value) {
    return static_cast<int>(std::lround(value * scale));
  };
  const auto place = [&](OverlayPosition position, OverlaySize size,
                         float top_margin) {
    if (size.width <= 0 || size.height <= 0) {
      return OverlayRect{};
    }
    const OverlayPoint at =
        PlaceOverlay(position, view_width, view_height, size.width,
                     size.height, scaled(top_margin), scaled(kEdgeMargin));
    return OverlayRect{at.x, at.y, size.width, size.height};
  };
  constexpr float kBesideGap = 8.0F;
  const bool shares_row = hud_position == OverlayPosition::kTopCenter;
  OverlayLayout layout;
  layout.popup = place(OverlayPosition::kTopCenter, popup, popup_margin);
  layout.hud = place(hud_position, hud,
                     shares_row ? popup_margin : kBelowTopBarMargin);
  const OverlayRect empty{};
  if (shares_row && !(layout.popup == empty) && !(layout.hud == empty)) {
    const int gap = scaled(kBesideGap);
    const int claimed = static_cast<int>(std::lround(
        (layout.popup.width + gap) * std::clamp(popup_presence, 0.0F, 1.0F)));
    const int left = std::max(0, (view_width - claimed - hud.width) / 2);
    layout.hud.x = left + claimed;
    layout.popup.x = layout.hud.x - gap - layout.popup.width;
  }
  if (layout.popup == empty) {
    layout.bounds = layout.hud;
  } else if (layout.hud == empty) {
    layout.bounds = layout.popup;
  } else {
    const int left = std::min(layout.popup.x, layout.hud.x);
    const int top = std::min(layout.popup.y, layout.hud.y);
    const int right = std::max(layout.popup.x + layout.popup.width,
                               layout.hud.x + layout.hud.width);
    const int bottom = std::max(layout.popup.y + layout.popup.height,
                                layout.hud.y + layout.hud.height);
    layout.bounds = {left, top, right - left, bottom - top};
    constexpr std::int64_t kMaximumPixels = 16LL * 1024 * 1024;
    if (static_cast<std::int64_t>(layout.bounds.width) * layout.bounds.height >
        kMaximumPixels) {
      layout.popup = empty;
      layout.bounds = layout.hud;
    }
  }
  return layout;
}

float StepFade(float opacity, bool shown, std::int64_t elapsed_us,
               std::int64_t fade_us) {
  const float step =
      fade_us > 0 ? static_cast<float>(std::max<std::int64_t>(elapsed_us, 0)) /
                        static_cast<float>(fade_us)
                  : 1.0F;
  return std::clamp(opacity + (shown ? step : -step), 0.0F, 1.0F);
}

namespace {

class NoEnvironment final : public Environment {
 public:
  std::optional<std::string> Get(std::string_view) const override {
    return std::nullopt;
  }
};

bool SameOverlay(const OverlayConfig& a, const OverlayConfig& b) {
  return a.location == b.location && a.location_flag == b.location_flag &&
         a.location_offset == b.location_offset && a.fps == b.fps &&
         a.ping == b.ping && a.position == b.position;
}

}

OverlayConfigReloader::Stamp OverlayConfigReloader::StampOf(
    const std::filesystem::path& file) {
  struct stat status {};
  if (stat(file.c_str(), &status) != 0) {
    return {};
  }
  return {static_cast<std::int64_t>(status.st_mtim.tv_sec),
          static_cast<std::int64_t>(status.st_mtim.tv_nsec),
          static_cast<std::int64_t>(status.st_size),
          static_cast<std::uint64_t>(status.st_ino)};
}

OverlayConfigReloader::OverlayConfigReloader(std::filesystem::path file,
                                             const OverlayConfig& launched)
    : file_(std::move(file)),
      written_(StampOf(file_)),
      seen_(Read(file_, nullptr).value_or(launched)) {}

OverlayConfigReloader::OverlayConfigReloader(std::filesystem::path file,
                                             const Baseline& baseline)
    : file_(std::move(file)),
      written_(baseline.written),
      seen_(baseline.seen) {}

OverlayConfigReloader::Baseline OverlayConfigReloader::Snapshot(
    const std::filesystem::path& file) {
  // Stamp first: a save between the two reads is then seen as a change.
  const Stamp written = StampOf(file);
  return {written, Read(file, nullptr).value_or(OverlayConfig{})};
}

std::optional<OverlayConfig> OverlayConfigReloader::Read(
    const std::filesystem::path& file, std::string* error) {
  RuntimeConfigLoadResult loaded = LoadRuntimeConfig(NoEnvironment(), file);
  if (!loaded) {
    if (error != nullptr) {
      *error = std::move(loaded.error);
    }
    return std::nullopt;
  }
  // A bad overlay value, often half typed, keeps the overlay as it is rather
  // than resetting it. Keys a newer build wrote do not matter here.
  for (const IgnoredConfigKey& ignored : loaded.ignored) {
    if (!ignored.unknown_key && ignored.key.rfind("overlay.", 0) == 0) {
      if (error != nullptr) *error = ignored.reason;
      return std::nullopt;
    }
  }
  return loaded.config.overlay();
}

std::optional<OverlayConfig> OverlayConfigReloader::Reload(
    const OverlayConfig& current, std::string* error) {
  error->clear();
  const Stamp written = StampOf(file_);
  if (written == written_) {
    return std::nullopt;
  }
  written_ = written;
  const std::optional<OverlayConfig> read = Read(file_, error);
  if (!read.has_value()) {
    return std::nullopt;
  }
  OverlayConfig next = current;
  const auto take_changed = [&](auto OverlayConfig::*field) {
    if (*read.*field != seen_.*field) {
      next.*field = *read.*field;
    }
  };
  take_changed(&OverlayConfig::location);
  take_changed(&OverlayConfig::location_flag);
  take_changed(&OverlayConfig::location_offset);
  take_changed(&OverlayConfig::fps);
  take_changed(&OverlayConfig::ping);
  take_changed(&OverlayConfig::position);
  seen_ = *read;
  if (SameOverlay(next, current)) {
    return std::nullopt;
  }
  return next;
}

}
