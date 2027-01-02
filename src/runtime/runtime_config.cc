// Modified by vii from komaruworld/mocktail. See README "About this fork".
#include "runtime/runtime_config.h"

#include "runtime/bindable_keys.h"
#include "runtime/server_history.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <charconv>
#include <climits>
#include <cstdlib>
#include <optional>
#include <tuple>
#include <utility>

#ifndef MOCKTAIL_DISCORD_APPLICATION_ID
#define MOCKTAIL_DISCORD_APPLICATION_ID ""
#endif

namespace mocktail {
namespace runtime {
namespace {

std::string EncodeProxyCredential(std::string_view value) {
  constexpr char hex[] = "0123456789ABCDEF";
  std::string encoded;
  for (unsigned char byte : value) {
    if ((byte >= 'a' && byte <= 'z') || (byte >= 'A' && byte <= 'Z') ||
        (byte >= '0' && byte <= '9') || byte == '-' || byte == '.' ||
        byte == '_' || byte == '~') {
      encoded += static_cast<char>(byte);
    } else {
      encoded += '%';
      encoded += hex[byte >> 4];
      encoded += hex[byte & 15];
    }
  }
  return encoded;
}

constexpr std::array<std::string_view, 7> kUnsafeDetachedThreadOverrides = {
    "MOCKTAIL_APP_BRIDGE_APP_START_THREAD",
    "MOCKTAIL_CALL_REAL_APP_BRIDGE_INIT_THREAD",
    "MOCKTAIL_START_LUA_APP_DM_THREAD",
    "MOCKTAIL_CALL_REAL_APP_BRIDGE_UPDATE_SURFACE_THREAD",
    "MOCKTAIL_CALL_REAL_APP_BRIDGE_START_THREAD",
    "MOCKTAIL_SEND_APP_READY_THREAD",
    "MOCKTAIL_SEND_GAME_LOADED_THREAD",
};

bool LegacyEnabled(const Environment& environment, std::string_view name) {
  const std::optional<std::string> value = environment.Get(name);
  return value.has_value() && !value->empty() && *value != "0";
}

bool IsDiscordApplicationId(std::string_view value) {
  return value.empty() ||
         (value.size() >= 17 && value.size() <= 20 &&
          std::all_of(value.begin(), value.end(), [](unsigned char byte) {
            return byte >= '0' && byte <= '9';
          }));
}

bool IsDiscordOptionalText(std::string_view value, std::size_t maximum) {
  return value.size() <= maximum &&
         std::none_of(value.begin(), value.end(), [](unsigned char byte) {
           return byte < 0x20 || byte == 0x7f;
         });
}

bool IsDiscordText(std::string_view value, std::size_t maximum) {
  return !value.empty() && IsDiscordOptionalText(value, maximum);
}

bool ReadBoolean(const Environment& environment, std::string_view name,
                 bool default_value, bool* valid) {
  const std::optional<std::string> value = environment.Get(name);
  if (!value.has_value()) {
    return default_value;
  }
  if (*value == "1" || *value == "true" || *value == "on") {
    return true;
  }
  if (*value == "0" || *value == "false" || *value == "off") {
    return false;
  }
  *valid = false;
  return default_value;
}

std::optional<bool> InputEnabled(const Environment& environment,
                                 std::string_view name) {
  const std::optional<std::string> value = environment.Get(name);
  if (!value.has_value()) {
    return std::nullopt;
  }
  return *value == "on" || *value == "1" || *value == "true";
}

bool ApplyDeviceProfileOverride(const Environment& environment,
                                std::string_view variable, std::size_t maximum,
                                std::string* target, bool* customized) {
  const std::optional<std::string> value = environment.Get(variable);
  if (!value.has_value()) {
    return true;
  }
  if (!IsValidDeviceProfileValue(*value, maximum)) {
    return false;
  }
  if (*target != *value) {
    *customized = true;
    *target = *value;
  }
  return true;
}

bool DesktopPlayabilityEnabled(const Environment& environment) {
  const std::optional<std::string> value =
      environment.Get("MOCKTAIL_DESKTOP_PLAYABILITY");
  return !value.has_value() ||
         (*value != "0" && *value != "off" && *value != "false");
}

int ReadPositiveInt(const Environment& environment, std::string_view name,
                    int default_value) {
  const std::optional<std::string> value = environment.Get(name);
  if (!value.has_value() || value->empty()) {
    return default_value;
  }

  errno = 0;
  char* end = nullptr;
  const long parsed = std::strtol(value->c_str(), &end, 10);
  if (end == value->c_str() || errno == ERANGE || parsed <= 0 ||
      parsed > INT_MAX) {
    return default_value;
  }
  return static_cast<int>(parsed);
}

}  // namespace

std::optional<NetworkProxyConfig> ReadNetworkProxy(
    const Environment& environment) {
  const std::optional<std::string> host =
      environment.Get("MOCKTAIL_HTTP_PROXY_HOST");
  const std::optional<std::string> port =
      environment.Get("MOCKTAIL_HTTP_PROXY_PORT");
  const std::string scheme =
      environment.GetOr("MOCKTAIL_HTTP_PROXY_SCHEME", "http");
  if (!host.has_value() || host->empty() || !port.has_value()) {
    return std::nullopt;
  }
  return ParseNetworkProxyConfig(
      *host, *port, scheme,
      environment.GetOr("MOCKTAIL_HTTP_PROXY_USERNAME", ""),
      environment.GetOr("MOCKTAIL_HTTP_PROXY_PASSWORD", ""));
}

namespace {

constexpr std::pair<OverlayPosition, std::string_view> kOverlayPositions[] = {
    {OverlayPosition::kTopCenter, "top_center"},
    {OverlayPosition::kTopRight, "top_right"},
    {OverlayPosition::kBottomLeft, "bottom_left"},
    {OverlayPosition::kBottomCenter, "bottom_center"},
    {OverlayPosition::kBottomRight, "bottom_right"},
};

}

std::optional<OverlayPosition> ParseOverlayPosition(std::string_view name) {
  for (const auto& [position, position_name] : kOverlayPositions) {
    if (position_name == name) {
      return position;
    }
  }
  return std::nullopt;
}

std::optional<int> ParseOverlayLocationOffset(std::string_view value) {
  int parsed = 0;
  const char* end = value.data() + value.size();
  const auto result = std::from_chars(value.data(), end, parsed);
  if (result.ec != std::errc() || result.ptr != end || parsed < 0 ||
      parsed > kMaximumOverlayLocationOffset) {
    return std::nullopt;
  }
  return parsed;
}

std::optional<int> ParseOverlayEditKey(std::string_view name) {
  if (name == "off") return 0;
  const auto* key = nightcap::runtime::FindKeyByName(name);
  return key != nullptr ? std::optional<int>(key->code) : std::nullopt;
}

std::string_view OverlayEditKeyName(int key) {
  const auto* found = nightcap::runtime::FindKeyByCode(key);
  return found != nullptr ? found->name : "off";
}

std::optional<int> ParseControllerDeadzone(std::string_view value) {
  int parsed = 0;
  const char* end = value.data() + value.size();
  const auto result = std::from_chars(value.data(), end, parsed);
  if (result.ec != std::errc() || result.ptr != end || parsed < 0 ||
      parsed > kMaximumControllerDeadzone) {
    return std::nullopt;
  }
  return parsed;
}

std::string_view OverlayPositionName(OverlayPosition position) {
  for (const auto& [candidate, name] : kOverlayPositions) {
    if (candidate == position) {
      return name;
    }
  }
  return "bottom_left";
}

std::optional<NetworkProxyConfig> ParseNetworkProxyConfig(
    std::string_view host, std::string_view port, std::string_view scheme,
    std::string_view username, std::string_view password) {
  std::string normalized_scheme;
  if (scheme == "http" || scheme == "https") {
    // Desktop resolvers commonly label the proxy selected for an HTTPS URL as
    // `https://` even when the local endpoint speaks plain HTTP CONNECT.
    normalized_scheme = "http";
  } else if (scheme == "socks" || scheme == "socks5" ||
             scheme == "socks5h") {
    normalized_scheme = "socks5h";
  } else {
    return std::nullopt;
  }
  if ((username.empty() && !password.empty()) ||
      username.find('\0') != std::string_view::npos ||
      password.find('\0') != std::string_view::npos ||
      (normalized_scheme == "socks5h" &&
       (username.size() > 255 || password.size() > 255))) {
    return std::nullopt;
  }
  if (host.empty() || port.empty() || host.find("://") != std::string::npos ||
      std::any_of(host.begin(), host.end(), [](unsigned char character) {
        return character <= 0x20 || character == 0x7f || character == '/' ||
               character == '\\' || character == '@' || character == '[' ||
               character == ']' || character == '?' || character == '#';
      })) {
    return std::nullopt;
  }
  int parsed_port = 0;
  const auto conversion =
      std::from_chars(port.data(), port.data() + port.size(), parsed_port);
  if (conversion.ec != std::errc() ||
      conversion.ptr != port.data() + port.size() || parsed_port <= 0 ||
      parsed_port > 65535) {
    return std::nullopt;
  }
  return NetworkProxyConfig{std::move(normalized_scheme), std::string(host),
                            parsed_port, std::string(username),
                            std::string(password)};
}

std::string BuildNetworkProxyUrl(const NetworkProxyConfig& proxy,
                                 bool include_credentials) {
  const bool ipv6 = proxy.host.find(':') != std::string::npos;
  const std::string credentials =
      include_credentials && !proxy.username.empty()
          ? EncodeProxyCredential(proxy.username) + ":" +
                EncodeProxyCredential(proxy.password) + "@"
          : std::string();
  return proxy.scheme + "://" + credentials + (ipv6 ? "[" : "") +
         proxy.host + (ipv6 ? "]" : "") + ":" + std::to_string(proxy.port);
}

RuntimeConfig RuntimeConfig::FromEnvironment(const Environment& environment) {
  RuntimeConfig config;
  config.headless_ = LegacyEnabled(environment, "MOCKTAIL_HEADLESS");
  if (environment.Get("MOCKTAIL_VR_ENABLED").has_value()) {
    config.vr_enabled_ = ReadBoolean(environment, "MOCKTAIL_VR_ENABLED",
                                     kDefaultVrEnabled, &config.vr_valid_);
    config.vr_mode_ = config.vr_enabled_ ? VrMode::kOn : VrMode::kOff;
  } else if (const auto mode = environment.Get("MOCKTAIL_VR_MODE");
             mode.has_value()) {
    if (*mode == "auto") {
      config.vr_mode_ = VrMode::kAuto;
    } else {
      config.vr_enabled_ = ReadBoolean(environment, "MOCKTAIL_VR_MODE",
                                       kDefaultVrEnabled, &config.vr_valid_);
      config.vr_mode_ = config.vr_enabled_ ? VrMode::kOn : VrMode::kOff;
    }
  }
  config.use_libsecret_ = environment.GetOr("MOCKTAIL_USE_LIBSECRET", "0") == "1";
  config.open_game_directly_ =
      environment.GetOr("NIGHTCAP_OPEN_GAME_DIRECTLY", "0") == "1";
  config.minimizes_after_play_ =
      environment.GetOr("NIGHTCAP_AFTER_PLAY", "") == "minimize";
  config.close_on_leave_ =
      environment.GetOr("NIGHTCAP_CLOSE_ON_LEAVE", "0") == "1";
  config.launch_wrapper_ = environment.GetOr("NIGHTCAP_LAUNCH_WRAPPER", "");
  config.launch_environment_ =
      environment.GetOr("NIGHTCAP_LAUNCH_ENVIRONMENT", "");
  config.roblox_library_path_ = environment.GetOr(
      "ROBLOX_LIB_PATH", config.roblox_library_path_.string());
  config.graphics_backend_name_ = environment.GetOr(
      "MOCKTAIL_GRAPHICS_BACKEND", config.graphics_backend_name_);
  config.graphics_backend_ =
      ParseGraphicsBackend(config.graphics_backend_name_);
  config.window_.width =
      ReadPositiveInt(environment, "MOCKTAIL_WIN_WIDTH", config.window_.width);
  config.window_.height = ReadPositiveInt(environment, "MOCKTAIL_WIN_HEIGHT",
                                          config.window_.height);
  config.window_.title =
      environment.GetOr("MOCKTAIL_WIN_TITLE", config.window_.title);
  config.window_.high_dpi = ReadBoolean(environment, "MOCKTAIL_WIN_HIGH_DPI",
                                        config.window_.high_dpi,
                                        &config.window_.high_dpi_valid);
  config.theme_mode_ =
      environment.GetOr("MOCKTAIL_THEME", config.theme_mode_);
  for (const auto& [name, field] :
       {std::pair{"MOCKTAIL_OVERLAY_LOCATION", &config.overlay_.location},
        std::pair{"NIGHTCAP_OVERLAY_LOCATION_FLAG",
                  &config.overlay_.location_flag},
        std::pair{"MOCKTAIL_OVERLAY_FPS", &config.overlay_.fps},
        std::pair{"MOCKTAIL_OVERLAY_PING", &config.overlay_.ping},
        std::pair{"NIGHTCAP_OVERLAY_KEYS", &config.overlay_.keys}}) {
    if (const std::optional<bool> shown = InputEnabled(environment, name)) {
      *field = *shown;
    }
  }
  if (const auto position = environment.Get("MOCKTAIL_OVERLAY_POSITION");
      position.has_value()) {
    const auto parsed = ParseOverlayPosition(*position);
    config.overlay_.valid = config.overlay_.valid && parsed.has_value();
    config.overlay_.position = parsed.value_or(OverlayPosition::kBottomLeft);
  }
  if (const auto offset = environment.Get("MOCKTAIL_OVERLAY_LOCATION_OFFSET");
      offset.has_value()) {
    const std::optional<int> parsed = ParseOverlayLocationOffset(*offset);
    config.overlay_.valid = config.overlay_.valid && parsed.has_value();
    config.overlay_.location_offset =
        parsed.value_or(config.overlay_.location_offset);
  }
  const auto read_overlay = [&](std::string_view variable, auto parse,
                                auto* field) {
    const auto text = environment.Get(variable);
    if (!text.has_value()) return;
    const auto parsed = parse(*text);
    config.overlay_.valid = config.overlay_.valid && parsed.has_value();
    *field = parsed.value_or(*field);
  };
  const auto named = [](const auto& names) {
    return [&names](std::string_view name) { return ValueNamed(names, name); };
  };
  read_overlay("NIGHTCAP_OVERLAY_UPDATE_INTERVAL_MS",
               named(kOverlayUpdateIntervals),
               &config.overlay_.update_interval_ms);
  read_overlay("NIGHTCAP_OVERLAY_KEYS_STYLE", named(kOverlayKeyStyles),
               &config.overlay_.keys_style);
  read_overlay("NIGHTCAP_OVERLAY_KEYS_PRESET", named(kOverlayKeyPresets),
               &config.overlay_.keys_preset);
  read_overlay("NIGHTCAP_OVERLAY_KEYS_MOUSE", named(kOverlayKeyMouse),
               &config.overlay_.keys_mouse);
  read_overlay("NIGHTCAP_OVERLAY_KEYS_DEVICE", named(kOverlayKeyDevices),
               &config.overlay_.keys_device);
  read_overlay("NIGHTCAP_OVERLAY_KEYS_CONTROLLER",
               named(kOverlayKeyControllers), &config.overlay_.keys_controller);
  read_overlay("NIGHTCAP_OVERLAY_EDIT_KEY", &ParseOverlayEditKey,
               &config.overlay_.edit_key);
  if (const auto servers = environment.Get("NIGHTCAP_SERVER_HISTORY");
      servers.has_value()) {
    config.server_history_ =
        nightcap::session::ParseServerHistoryLimit(*servers).value_or(
            config.server_history_);
  }
  const std::optional<std::string> configured_device =
      environment.Get("MOCKTAIL_DEVICE_PROFILE");
  const bool has_explicit_device =
      configured_device.has_value() && !configured_device->empty();
  const bool has_legacy_playability =
      environment.Get("MOCKTAIL_DESKTOP_PLAYABILITY").has_value();
  std::string_view selected_device = kDefaultDeviceProfileName;
  if (has_explicit_device) {
    selected_device = *configured_device;
  } else if (has_legacy_playability) {
    selected_device = DesktopPlayabilityEnabled(environment)
                          ? std::string_view("pc-windows-11")
                          : std::string_view("mobile-pixel-7");
  }
  const DeviceProfile* profile = FindDeviceProfile(selected_device);
  config.device_profile_valid_ = profile != nullptr;
  if (profile != nullptr) {
    config.device_profile_ = *profile;
  }
  if (!has_legacy_playability || has_explicit_device) {
    config.input_capabilities_.touch_enabled =
        config.device_profile_.touch_enabled;
    config.input_capabilities_.mouse_enabled =
        config.device_profile_.mouse_enabled;
    config.input_capabilities_.keyboard_enabled =
        config.device_profile_.keyboard_enabled;
  }
  if (const std::optional<bool> touch =
          InputEnabled(environment, "MOCKTAIL_TOUCH_MODE");
      touch.has_value()) {
    config.input_capabilities_.touch_enabled = *touch;
  }
  if (const std::optional<bool> mouse =
          InputEnabled(environment, "MOCKTAIL_MOUSE_MODE");
      mouse.has_value()) {
    config.input_capabilities_.mouse_enabled = *mouse;
  }
  if (const std::optional<bool> keyboard =
          InputEnabled(environment, "MOCKTAIL_KEYBOARD_MODE");
      keyboard.has_value()) {
    config.input_capabilities_.keyboard_enabled = *keyboard;
  }
  if (const std::optional<bool> raw_mouse =
          InputEnabled(environment, "MOCKTAIL_RAW_MOUSE");
      raw_mouse.has_value()) {
    config.input_capabilities_.raw_mouse = *raw_mouse;
  }
  if (const std::optional<bool> anti_afk =
          InputEnabled(environment, "NIGHTCAP_ANTI_AFK");
      anti_afk.has_value()) {
    config.input_capabilities_.anti_afk = *anti_afk;
  }
  if (const std::optional<bool> system_cursor =
          InputEnabled(environment, "MOCKTAIL_SYSTEM_CURSOR");
      system_cursor.has_value()) {
    config.input_capabilities_.system_cursor = *system_cursor;
  }
  if (const std::optional<bool> hardware_cursor =
          InputEnabled(environment, "MOCKTAIL_HARDWARE_CURSOR");
      hardware_cursor.has_value()) {
    config.input_capabilities_.hardware_cursor = *hardware_cursor;
  }
  if (const auto deadzone = environment.Get("MOCKTAIL_CONTROLLER_DEADZONE");
      deadzone.has_value()) {
    config.input_capabilities_.controller_deadzone =
        ParseControllerDeadzone(*deadzone).value_or(
            config.input_capabilities_.controller_deadzone);
  }
  bool customized_device = false;
  config.device_profile_valid_ =
      config.device_profile_valid_ &&
      ApplyDeviceProfileOverride(environment, "MOCKTAIL_DEVICE_PLATFORM_NAME",
                                 128, &config.device_profile_.platform_name,
                                 &customized_device) &&
      ApplyDeviceProfileOverride(environment, "MOCKTAIL_DEVICE_NAME", 128,
                                 &config.device_profile_.display_name,
                                 &customized_device) &&
      ApplyDeviceProfileOverride(environment, "MOCKTAIL_DEVICE_MANUFACTURER",
                                 128, &config.device_profile_.manufacturer,
                                 &customized_device) &&
      ApplyDeviceProfileOverride(environment, "MOCKTAIL_DEVICE_MODEL", 128,
                                 &config.device_profile_.model,
                                 &customized_device) &&
      ApplyDeviceProfileOverride(environment, "MOCKTAIL_DEVICE_BRAND", 64,
                                 &config.device_profile_.brand,
                                 &customized_device) &&
      ApplyDeviceProfileOverride(environment, "MOCKTAIL_DEVICE_CODE", 64,
                                 &config.device_profile_.device_code,
                                 &customized_device) &&
      ApplyDeviceProfileOverride(environment, "MOCKTAIL_DEVICE_SKU", 64,
                                 &config.device_profile_.device_sku,
                                 &customized_device) &&
      ApplyDeviceProfileOverride(environment, "MOCKTAIL_DEVICE_SOC_MODEL", 128,
                                 &config.device_profile_.soc_model,
                                 &customized_device);
  if (customized_device && config.device_profile_valid_) {
    config.device_profile_.cache_key =
        BuildCustomDeviceProfileCacheKey(config.device_profile_);
  }
  const std::optional<std::string> configured_user_agent =
      environment.Get("MOCKTAIL_USER_AGENT");
  if (configured_user_agent.has_value() && !configured_user_agent->empty()) {
    config.roblox_http_user_agent_ = *configured_user_agent;
  } else if (!config.device_profile_.roblox_http_user_agent.empty()) {
    config.roblox_http_user_agent_ =
        config.device_profile_.roblox_http_user_agent;
  }
  config.frame_rate_ = ParseFrameRatePolicy(
      environment.GetOr("MOCKTAIL_FRAME_RATE_LIMIT", "-1"));
  config.vr_frame_rate_ = ParseFrameRatePolicy(
      environment.GetOr("MOCKTAIL_VR_FRAME_RATE_LIMIT", "unlimited"));
  config.vr_anti_aliasing_ =
      environment.GetOr("MOCKTAIL_VR_ANTI_ALIASING", config.vr_anti_aliasing_);
  if (const std::optional<bool> spatial_toolbar =
          InputEnabled(environment, "MOCKTAIL_VR_SPATIAL_TOOLBAR");
      spatial_toolbar.has_value()) {
    config.vr_spatial_toolbar_ = *spatial_toolbar;
  }
  for (const std::string_view name : kVrOptionVariables) {
    if (std::optional<std::string> value = environment.Get(name)) {
      config.vr_options_.emplace_back(name, std::move(*value));
    }
  }
  config.vsync_mode_ = environment.GetOr("MOCKTAIL_VSYNC", "auto");
  config.texture_compression_ =
      environment.GetOr("MOCKTAIL_ETC2_BC_TRANSCODE", "1") != "0";
  config.smooth_texture_loading_ =
      environment.GetOr("MOCKTAIL_ETC2_ENCODE_BUDGET", "1") != "0";
  config.asset_overlay_ =
      environment.GetOr("MOCKTAIL_ASSET_OVERLAY", "1") != "0";
  config.texture_overrides_ =
      environment.GetOr("MOCKTAIL_TEXTURE_OVERRIDES", "1") != "0";
  config.mangohud_ = environment.GetOr("MANGOHUD", "0") == "1";
  config.present_mode_ = environment.GetOr("MOCKTAIL_PRESENT_MODE", "auto");
  config.performance_ = ParsePerformancePolicy(
      environment.GetOr("MOCKTAIL_MULTITHREADED_RENDERING", "0"),
      environment.GetOr("MOCKTAIL_MEMORY_LIMIT_MB", "0"),
      environment.GetOr("MOCKTAIL_GAMEMODE", "auto"),
      environment.GetOr("MOCKTAIL_PHYSICS_WORKER_MODE", "throughput"));
  config.audio_output_device_ = environment.GetOr(
      "MOCKTAIL_AUDIO_OUTPUT_DEVICE", config.audio_output_device_);
  config.audio_output_device_valid_ =
      IsValidDeviceProfileValue(config.audio_output_device_, 512);
  config.audio_input_device_ = environment.GetOr(
      "MOCKTAIL_AUDIO_INPUT_DEVICE", config.audio_input_device_);
  config.audio_input_device_valid_ =
      IsValidDeviceProfileValue(config.audio_input_device_, 512);
  config.use_system_proxy_ =
      LegacyEnabled(environment, "MOCKTAIL_USE_SYSTEM_PROXY");
  config.network_proxy_ = ReadNetworkProxy(environment);
  if (const std::optional<std::string> ca_bundle =
          environment.Get("MOCKTAIL_CA_BUNDLE");
      ca_bundle.has_value()) {
    config.ca_bundle_ = *ca_bundle;
    config.ca_bundle_valid_ = !ca_bundle->empty() &&
                              config.ca_bundle_->is_absolute();
  }
  bool discord_booleans_valid = true;
  config.discord_rpc_.enabled = ReadBoolean(
      environment, "MOCKTAIL_DISCORD_RPC_ENABLED", true,
      &discord_booleans_valid);
  config.discord_rpc_.show_place_name = ReadBoolean(
      environment, "MOCKTAIL_DISCORD_RPC_SHOW_PLACE_NAME", true,
      &discord_booleans_valid);
  config.discord_rpc_.show_elapsed_time = ReadBoolean(
      environment, "MOCKTAIL_DISCORD_RPC_SHOW_ELAPSED_TIME", true,
      &discord_booleans_valid);
  config.discord_rpc_.join_enabled = ReadBoolean(
      environment, "MOCKTAIL_DISCORD_RPC_JOIN_ENABLED", true,
      &discord_booleans_valid);
  config.discord_rpc_.public_servers_only = ReadBoolean(
      environment, "MOCKTAIL_DISCORD_RPC_PUBLIC_SERVERS_ONLY", true,
      &discord_booleans_valid);
  config.discord_rpc_.join_button_label = environment.GetOr(
      "MOCKTAIL_DISCORD_RPC_JOIN_BUTTON_LABEL",
      config.discord_rpc_.join_button_label);
  // An ID of your own wins over the app picked; the bundled one saved by hand
  // does not count as your own.
  const std::string app = environment.GetOr("MOCKTAIL_DISCORD_APP", "nightcap");
  std::string application_id = environment.GetOr(
      "MOCKTAIL_DISCORD_APPLICATION_ID", MOCKTAIL_DISCORD_APPLICATION_ID);
  if (app == "roblox" && (application_id.empty() ||
                          application_id == MOCKTAIL_DISCORD_APPLICATION_ID)) {
    application_id = kRobloxDiscordApplicationId;
  }
  config.discord_rpc_.application_id = std::move(application_id);
  config.discord_rpc_.text.browsing = environment.GetOr(
      "MOCKTAIL_DISCORD_RPC_TEXT_BROWSING",
      config.discord_rpc_.text.browsing);
  config.discord_rpc_.text.joining = environment.GetOr(
      "MOCKTAIL_DISCORD_RPC_TEXT_JOINING", config.discord_rpc_.text.joining);
  config.discord_rpc_.text.playing = environment.GetOr(
      "MOCKTAIL_DISCORD_RPC_TEXT_PLAYING", config.discord_rpc_.text.playing);
  config.discord_rpc_.text.unknown_place = environment.GetOr(
      "MOCKTAIL_DISCORD_RPC_TEXT_UNKNOWN_PLACE",
      config.discord_rpc_.text.unknown_place);
  // An empty presence field hides it, so only an unset variable keeps the
  // default.
  bool discord_presence_valid = true;
  for (const auto& [variable, field, maximum] : {
           std::tuple<std::string_view, std::string*, std::size_t>(
               "MOCKTAIL_DISCORD_RPC_TEXT_TITLE",
               &config.discord_rpc_.text.title, 128),
           {"MOCKTAIL_DISCORD_RPC_TEXT_STATE",
            &config.discord_rpc_.text.state, 128},
           {"MOCKTAIL_DISCORD_RPC_IMAGE_LARGE",
            &config.discord_rpc_.images.large, 512},
           {"MOCKTAIL_DISCORD_RPC_IMAGE_LARGE_TEXT",
            &config.discord_rpc_.images.large_text, 128},
           {"MOCKTAIL_DISCORD_RPC_IMAGE_SMALL",
            &config.discord_rpc_.images.small, 512},
           {"MOCKTAIL_DISCORD_RPC_IMAGE_SMALL_TEXT",
            &config.discord_rpc_.images.small_text, 128},
       }) {
    if (std::optional<std::string> value = environment.Get(variable)) {
      *field = std::move(*value);
    }
    discord_presence_valid =
        discord_presence_valid && IsDiscordOptionalText(*field, maximum);
  }
  config.discord_rpc_valid_ =
      discord_booleans_valid && discord_presence_valid &&
      (app == "nightcap" || app == "roblox") &&
      IsDiscordApplicationId(config.discord_rpc_.application_id) &&
      IsDiscordText(config.discord_rpc_.join_button_label, 32) &&
      IsDiscordText(config.discord_rpc_.text.browsing, 128) &&
      IsDiscordText(config.discord_rpc_.text.joining, 128) &&
      IsDiscordText(config.discord_rpc_.text.playing, 128) &&
      IsDiscordText(config.discord_rpc_.text.unknown_place, 128);
  for (const std::string_view name : kUnsafeDetachedThreadOverrides) {
    if (LegacyEnabled(environment, name)) {
      config.unsafe_detached_thread_overrides_.emplace_back(name);
    }
  }
  return config;
}

GraphicsBackend RuntimeConfig::ParseGraphicsBackend(std::string_view name) {
  if (name.empty() || name == "auto") {
    return GraphicsBackend::kAuto;
  }
  if (name == "system" || name == "gles" || name == "opengl") {
    return GraphicsBackend::kSystem;
  }
  if (name == "vulkan" || name == "native-vulkan" || name == "direct-vulkan") {
    return GraphicsBackend::kVulkan;
  }
  if (name == "angle-vulkan") {
    return GraphicsBackend::kAngleVulkan;
  }
  if (name == "angle-swiftshader") {
    return GraphicsBackend::kAngleSwiftShader;
  }
  return GraphicsBackend::kUnknown;
}

}  // namespace runtime
}  // namespace mocktail
