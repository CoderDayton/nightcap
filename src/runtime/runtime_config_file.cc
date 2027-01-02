#include "runtime/runtime_config_file.h"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <yaml.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <charconv>
#include <cstdio>
#include <cstdlib>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace mocktail {
namespace runtime {
namespace {

constexpr std::size_t kMaximumRuntimeConfigBytes = 1024U * 1024U;

using ValueMap = std::unordered_map<std::string, std::string>;

class LayeredEnvironment final : public Environment {
 public:
  LayeredEnvironment(const Environment& primary, ValueMap fallback)
      : primary_(primary), fallback_(std::move(fallback)) {}

  std::optional<std::string> Get(std::string_view name) const override {
    const std::optional<std::string> primary = primary_.Get(name);
    if (primary.has_value()) {
      return primary;
    }
    const auto found = fallback_.find(std::string(name));
    return found == fallback_.end() ? std::nullopt
                                    : std::optional<std::string>(found->second);
  }

 private:
  const Environment& primary_;
  ValueMap fallback_;
};

std::string Scalar(const yaml_node_t* node) {
  if (node == nullptr || node->type != YAML_SCALAR_NODE) {
    return {};
  }
  return std::string(reinterpret_cast<const char*>(node->data.scalar.value),
                     node->data.scalar.length);
}

bool ReadMapping(yaml_document_t* document, const yaml_node_t* mapping,
                 const std::string& section, ValueMap* values,
                 std::string* error) {
  if (mapping == nullptr || mapping->type != YAML_MAPPING_NODE) {
    *error = section + " must be a mapping";
    return false;
  }
  std::unordered_set<std::string> keys;
  for (yaml_node_pair_t* pair = mapping->data.mapping.pairs.start;
       pair != mapping->data.mapping.pairs.top; ++pair) {
    const yaml_node_t* key_node = yaml_document_get_node(document, pair->key);
    const yaml_node_t* value_node =
        yaml_document_get_node(document, pair->value);
    const std::string key = Scalar(key_node);
    if (key.empty() || value_node == nullptr) {
      *error = section + " contains a non-scalar or empty key";
      return false;
    }
    if (!keys.insert(key).second) {
      *error = section + " contains duplicate key: " + key;
      return false;
    }
    const std::string value = Scalar(value_node);
    if (value_node->type != YAML_SCALAR_NODE) {
      *error = section + "." + key + " must be a scalar";
      return false;
    }
    (*values)[section + "." + key] = value;
  }
  return true;
}

bool ReadNestedMapping(yaml_document_t* document, const yaml_node_t* mapping,
                       const std::string& section, int remaining_depth,
                       ValueMap* values, std::string* error) {
  if (mapping == nullptr || mapping->type != YAML_MAPPING_NODE) {
    *error = section + " must be a mapping";
    return false;
  }
  std::unordered_set<std::string> keys;
  for (yaml_node_pair_t* pair = mapping->data.mapping.pairs.start;
       pair != mapping->data.mapping.pairs.top; ++pair) {
    const yaml_node_t* key_node = yaml_document_get_node(document, pair->key);
    const yaml_node_t* value_node =
        yaml_document_get_node(document, pair->value);
    const std::string key = Scalar(key_node);
    if (key.empty() || value_node == nullptr) {
      *error = section + " contains a non-scalar or empty key";
      return false;
    }
    if (!keys.insert(key).second) {
      *error = section + " contains duplicate key: " + key;
      return false;
    }
    const std::string path = section + "." + key;
    if (value_node->type == YAML_SCALAR_NODE) {
      (*values)[path] = Scalar(value_node);
      continue;
    }
    if (value_node->type != YAML_MAPPING_NODE || remaining_depth <= 0) {
      *error = path + " must be a scalar";
      return false;
    }
    if (!ReadNestedMapping(document, value_node, path, remaining_depth - 1,
                           values, error)) {
      return false;
    }
  }
  return true;
}

bool ParseBoolean(std::string_view value, bool* parsed) {
  if (value == "true") {
    *parsed = true;
    return true;
  }
  if (value == "false") {
    *parsed = false;
    return true;
  }
  return false;
}

bool ParsePositiveInt(std::string_view value, int* parsed) {
  const char* begin = value.data();
  const char* end = begin + value.size();
  const auto result = std::from_chars(begin, end, *parsed);
  return result.ec == std::errc() && result.ptr == end && *parsed > 0;
}

bool IsNumberInRange(std::string_view value, double minimum, double maximum) {
  double parsed = 0;
  const char* end = value.data() + value.size();
  const auto result = std::from_chars(value.data(), end, parsed);
  return result.ec == std::errc() && result.ptr == end && parsed >= minimum &&
         parsed <= maximum;
}

// "a or b", or "a, b, or c".
std::string ListOfChoices(
    const std::vector<std::pair<std::string_view, std::string_view>>& values) {
  std::string text;
  for (std::size_t index = 0; index < values.size(); ++index) {
    if (index > 0) {
      text += index + 1 < values.size() ? ", "
              : values.size() > 2       ? ", or "
                                        : " or ";
    }
    text += values[index].first;
  }
  return text;
}

bool ValidateAndMap(const ValueMap& yaml, ValueMap* environment,
                    std::string* error) {
  const auto value =
      [&yaml](std::string_view key) -> std::optional<std::string> {
    const auto found = yaml.find(std::string(key));
    return found == yaml.end() ? std::nullopt
                               : std::optional<std::string>(found->second);
  };
  const std::unordered_set<std::string> supported = {
      "version",
      "device",
      "device.__mapping",
      "device.type",
      "device.platform",
      "device.name",
      "device.manufacturer",
      "device.model",
      "device.brand",
      "device.code",
      "device.sku",
      "device.soc_model",
      "device.touch",
      "device.mouse",
      "device.keyboard",
      "runtime.headless",
      "auth.use_libsecret",
      "runtime.roblox_library",
      "vr.enabled",
      "vr.mode",
      "vr.play_button",
      "vr.anti_aliasing",
      "vr.spatial_toolbar",
      "vr.frame_rate_limit",
      "vr.runtime",
      "vr.runtime_manifest",
      "vr.srgb",
      "vr.render_scale",
      "vr.desktop_mirror",
      "vr.keyboard",
      "vr.world_scale",
      "vr.hand_pose_source",
      "vr.hand_pitch_offset",
      "launcher.server_history",
      "launcher.after_play",
      "launcher.check_servers",
      "launcher.reopen_after_game",
      "launcher.open_game_directly",
      "launcher.quick_settings",
      "launcher.home_background",
      "launcher.home_background_image",
      "launcher.window_opacity",
      "launch.wrapper",
      "launch.environment",
      "appearance.theme",
      "graphics.backend",
      "graphics.frame_rate_limit",
      "graphics.vsync",
      "graphics.texture_compression",
      "graphics.smooth_texture_loading",
      "assets.overlay",
      "assets.texture_overrides",
      "graphics.present_mode",
      "performance.multithreaded_rendering",
      "performance.physics_worker_mode",
      "performance.memory_limit_mb",
      "performance.gamemode",
      "performance.mangohud",
      "audio.output_device",
      "audio.input_device",
       "window.width",
       "window.height",
       "window.title",
       "window.high_dpi",
       "window.close_on_leave",
       "input.touch_enabled",
       "input.raw_mouse",
       "input.anti_afk",
       "input.system_cursor",
       "input.hardware_cursor",
       "input.controller_deadzone",
      "overlay.server_info",
      "overlay.location",
      "overlay.location_flag",
      "overlay.location_offset",
      "overlay.fps",
      "overlay.ping",
      "overlay.position",
      "overlay.update_interval_ms",
      "overlay.edit_key",
      "overlay.keys",
      "overlay.keys_style",
      "overlay.keys_preset",
      "overlay.keys_mouse",
      "overlay.keys_device",
      "overlay.keys_controller",
      "compatibility.desktop_playability",
      "network.use_system_proxy",
      "network.proxy_host",
      "network.proxy_port",
      "network.proxy_scheme",
      "network.proxy_username",
      "network.proxy_password",
      "network.ca_bundle",
      // Retired: still accepted so old configs load, and ignored.
      "graphics.small_texture_upscale",
      "integrations.fleasion.enabled",
      "integrations.fleasion.proxy_mode",
      "integrations.fleasion.proxy_port",
      "integrations.fleasion.ca_certificate",
      "integrations.fleasion.clear_cache_on_launch",
      "integrations.discord_rpc.enabled",
      "integrations.discord_rpc.show_place_name",
      "integrations.discord_rpc.show_elapsed_time",
      "integrations.discord_rpc.app",
      "integrations.discord_rpc.application_id",
      "integrations.discord_rpc.join.enabled",
      "integrations.discord_rpc.join.public_servers_only",
      "integrations.discord_rpc.join.button_label",
      "integrations.discord_rpc.text.browsing",
      "integrations.discord_rpc.text.joining",
      "integrations.discord_rpc.text.playing",
      "integrations.discord_rpc.text.state",
      "integrations.discord_rpc.text.unknown_place",
      "integrations.discord_rpc.text.title",
      "integrations.discord_rpc.images.large",
      "integrations.discord_rpc.images.large_text",
      "integrations.discord_rpc.images.small",
      "integrations.discord_rpc.images.small_text",
  };
  for (const auto& [key, ignored] : yaml) {
    if (supported.find(key) == supported.end()) {
      *error = "unknown runtime configuration key: " + key;
      return false;
    }
  }

  if (const auto version = value("version");
      version.has_value() && *version != "1") {
    *error = "unsupported runtime configuration version: " + *version;
    return false;
  }
  const auto scalar_device = value("device");
  const bool detailed_device = value("device.__mapping").has_value();
  const auto detailed_type = value("device.type");
  if (detailed_device && !detailed_type.has_value()) {
    *error = "device.type is required for detailed device configuration";
    return false;
  }
  const std::optional<std::string> selected_device =
      scalar_device.has_value() ? scalar_device : detailed_type;
  if (selected_device.has_value()) {
    if (FindDeviceProfile(*selected_device) == nullptr) {
      *error =
          "device must be pc, mobile, console, pc-windows-11, "
          "mobile-pixel-7, or console-ps5";
      return false;
    }
    if (value("input.touch_enabled").has_value() ||
        value("compatibility.desktop_playability").has_value()) {
      *error =
          "device cannot be combined with input.touch_enabled or "
          "compatibility.desktop_playability";
      return false;
    }
    (*environment)["MOCKTAIL_DEVICE_PROFILE"] = *selected_device;
  }
  if (detailed_device) {
    struct StringField {
      std::string_view yaml;
      std::string_view variable;
      std::size_t maximum;
    };
    for (const StringField& field : {
             StringField{"device.platform", "MOCKTAIL_DEVICE_PLATFORM_NAME",
                         128},
             {"device.name", "MOCKTAIL_DEVICE_NAME", 128},
             {"device.manufacturer", "MOCKTAIL_DEVICE_MANUFACTURER", 128},
             {"device.model", "MOCKTAIL_DEVICE_MODEL", 128},
             {"device.brand", "MOCKTAIL_DEVICE_BRAND", 64},
             {"device.code", "MOCKTAIL_DEVICE_CODE", 64},
             {"device.sku", "MOCKTAIL_DEVICE_SKU", 64},
             {"device.soc_model", "MOCKTAIL_DEVICE_SOC_MODEL", 128},
         }) {
      const std::optional<std::string> configured = value(field.yaml);
      if (!configured.has_value()) {
        continue;
      }
      if (!IsValidDeviceProfileValue(*configured, field.maximum)) {
        *error = std::string(field.yaml) +
                 " must be non-empty, bounded, and contain no control bytes";
        return false;
      }
      (*environment)[std::string(field.variable)] = *configured;
    }
    for (const auto& [key, variable] : {
             std::pair<std::string_view, std::string_view>(
                 "device.touch", "MOCKTAIL_TOUCH_MODE"),
             {"device.mouse", "MOCKTAIL_MOUSE_MODE"},
             {"device.keyboard", "MOCKTAIL_KEYBOARD_MODE"},
         }) {
      const std::optional<std::string> configured = value(key);
      if (!configured.has_value()) {
        continue;
      }
      bool parsed = false;
      if (!ParseBoolean(*configured, &parsed)) {
        *error = std::string(key) + " must be true or false";
        return false;
      }
      (*environment)[std::string(variable)] = parsed ? "on" : "off";
    }
  }
  if (const auto headless = value("runtime.headless"); headless.has_value()) {
    bool parsed = false;
    if (!ParseBoolean(*headless, &parsed)) {
      *error = "runtime.headless must be true or false";
      return false;
    }
    (*environment)["MOCKTAIL_HEADLESS"] = parsed ? "1" : "0";
  }
  if (const auto library = value("runtime.roblox_library");
      library.has_value()) {
    if (library->empty()) {
      *error = "runtime.roblox_library must not be empty";
      return false;
    }
    (*environment)["ROBLOX_LIB_PATH"] = *library;
  }
  if (const auto theme = value("appearance.theme"); theme.has_value()) {
    if (*theme != "roblox" && *theme != "system" && *theme != "light" &&
        *theme != "dark") {
      *error = "appearance.theme must be roblox, system, light, or dark";
      return false;
    }
    (*environment)["MOCKTAIL_THEME"] = *theme;
  }
  // The file only sets MOCKTAIL_VR_MODE, so --vr and --no-vr
  // (MOCKTAIL_VR_ENABLED) always win over it.
  const auto enabled = value("vr.enabled");
  const auto mode = value("vr.mode");
  if (enabled.has_value() && mode.has_value()) {
    *error = "set either vr.mode or vr.enabled, not both";
    return false;
  }
  if (enabled.has_value()) {
    bool parsed = false;
    if (!ParseBoolean(*enabled, &parsed)) {
      *error = "vr.enabled must be true or false";
      return false;
    }
    (*environment)["MOCKTAIL_VR_MODE"] = parsed ? "on" : "off";
  }
  if (mode.has_value()) {
    if (*mode != "on" && *mode != "off" && *mode != "auto") {
      *error = "vr.mode must be on, off, or auto";
      return false;
    }
    (*environment)["MOCKTAIL_VR_MODE"] = *mode;
  }
  if (const auto anti_aliasing = value("vr.anti_aliasing");
      anti_aliasing.has_value()) {
    if (*anti_aliasing != "fxaa" && *anti_aliasing != "smaa" &&
        *anti_aliasing != "off") {
      *error = "vr.anti_aliasing must be fxaa, smaa, or off";
      return false;
    }
    (*environment)["MOCKTAIL_VR_ANTI_ALIASING"] = *anti_aliasing;
  }
  if (const auto spatial_toolbar = value("vr.spatial_toolbar");
      spatial_toolbar.has_value()) {
    bool parsed = false;
    if (!ParseBoolean(*spatial_toolbar, &parsed)) {
      *error = "vr.spatial_toolbar must be true or false";
      return false;
    }
    (*environment)["MOCKTAIL_VR_SPATIAL_TOOLBAR"] = parsed ? "on" : "off";
  }
  if (const auto frame_rate = value("vr.frame_rate_limit");
      frame_rate.has_value()) {
    if (!ParseFrameRatePolicy(*frame_rate).valid()) {
      *error = "vr.frame_rate_limit is not supported: " + *frame_rate;
      return false;
    }
    (*environment)["MOCKTAIL_VR_FRAME_RATE_LIMIT"] = *frame_rate;
  }
  if (const auto manifest = value("vr.runtime_manifest");
      manifest.has_value()) {
    if (manifest->empty() || !std::filesystem::path(*manifest).is_absolute()) {
      *error = "vr.runtime_manifest must be an absolute file path";
      return false;
    }
    (*environment)["XR_RUNTIME_JSON"] = *manifest;
  }
  // Each value in the file, and what its variable gets.
  struct VrChoice {
    std::string_view key;
    std::string_view variable;
    std::vector<std::pair<std::string_view, std::string_view>> values;
  };
  for (const VrChoice& option : {
           VrChoice{"vr.runtime",
                    "MOCKTAIL_VR_RUNTIME",
                    {{"auto", "auto"},
                     {"system", "system"},
                     {"wivrn", "wivrn"},
                     {"monado", "monado"},
                     {"steamvr", "steamvr"},
                     {"alvr", "alvr"}}},
           {"vr.srgb",
            "MOCKTAIL_VR_SRGB",
            {{"auto", "auto"}, {"true", "1"}, {"false", "0"}}},
           {"vr.desktop_mirror",
            "MOCKTAIL_VR_DESKTOP_MIRROR",
            {{"true", "1"}, {"false", "0"}}},
           {"vr.keyboard",
            "MOCKTAIL_VR_KEYBOARD",
            {{"true", "1"}, {"false", "0"}}},
           {"vr.hand_pose_source",
            "MOCKTAIL_VR_HAND_POSE_SOURCE",
            {{"aim", "aim"}, {"grip", "grip"}}},
       }) {
    const std::optional<std::string> configured = value(option.key);
    if (!configured.has_value()) {
      continue;
    }
    const auto match =
        std::find_if(option.values.begin(), option.values.end(),
                     [&](const auto& pair) { return pair.first == *configured; });
    if (match == option.values.end()) {
      *error = std::string(option.key) + " must be " +
               ListOfChoices(option.values);
      return false;
    }
    (*environment)[std::string(option.variable)] = std::string(match->second);
  }
  struct VrNumber {
    std::string_view key;
    std::string_view variable;
    double minimum;
    double maximum;
  };
  for (const VrNumber& option : {
           VrNumber{"vr.render_scale", "MOCKTAIL_VR_RENDER_SCALE",
                    kMinimumVrRenderScale, kMaximumVrRenderScale},
           {"vr.world_scale", "MOCKTAIL_VR_WORLD_SCALE", kMinimumVrWorldScale,
            kMaximumVrWorldScale},
           {"vr.hand_pitch_offset", "MOCKTAIL_VR_HAND_PITCH_OFFSET",
            -kMaximumVrHandPitchOffset, kMaximumVrHandPitchOffset},
       }) {
    const std::optional<std::string> configured = value(option.key);
    if (!configured.has_value()) {
      continue;
    }
    if (!IsNumberInRange(*configured, option.minimum, option.maximum)) {
      char range[64];
      std::snprintf(range, sizeof(range), " must be a number from %g to %g",
                    option.minimum, option.maximum);
      *error = std::string(option.key) + range;
      return false;
    }
    (*environment)[std::string(option.variable)] = *configured;
  }
  if (const auto legacy = value("overlay.server_info"); legacy.has_value()) {
    if (*legacy != "off" && *legacy != "notice" && *legacy != "always") {
      *error = "overlay.server_info must be off, notice, or always";
      return false;
    }
    if (*legacy != "off" && !value("overlay.location").has_value()) {
      (*environment)["MOCKTAIL_OVERLAY_LOCATION"] = "on";
    }
  }
  for (const auto& [key, variable] :
       {std::pair{"overlay.location", "MOCKTAIL_OVERLAY_LOCATION"},
        std::pair{"overlay.location_flag", "NIGHTCAP_OVERLAY_LOCATION_FLAG"},
        std::pair{"overlay.fps", "MOCKTAIL_OVERLAY_FPS"},
        std::pair{"overlay.ping", "MOCKTAIL_OVERLAY_PING"},
        std::pair{"overlay.keys", "NIGHTCAP_OVERLAY_KEYS"}}) {
    if (const auto shown = value(key); shown.has_value()) {
      bool parsed = false;
      if (!ParseBoolean(*shown, &parsed)) {
        *error = std::string(key) + " must be true or false";
        return false;
      }
      (*environment)[variable] = parsed ? "on" : "off";
    }
  }
  if (const auto position = value("overlay.position"); position.has_value()) {
    if (!ParseOverlayPosition(*position).has_value()) {
      *error =
          "overlay.position must be top_center, top_right, bottom_left, "
          "bottom_center, or bottom_right";
      return false;
    }
    (*environment)["MOCKTAIL_OVERLAY_POSITION"] = *position;
  }
  if (const auto offset = value("overlay.location_offset"); offset.has_value()) {
    if (!ParseOverlayLocationOffset(*offset).has_value()) {
      *error = "overlay.location_offset must be a whole number from 0 to " +
               std::to_string(kMaximumOverlayLocationOffset);
      return false;
    }
    (*environment)["MOCKTAIL_OVERLAY_LOCATION_OFFSET"] = *offset;
  }
  const auto overlay_choice = [&](const char* key, const char* variable,
                                  auto parse, const char* accepted) {
    const auto chosen = value(key);
    if (!chosen.has_value()) return true;
    if (!parse(*chosen).has_value()) {
      *error = std::string(key) + " must be " + accepted;
      return false;
    }
    (*environment)[variable] = *chosen;
    return true;
  };
  const auto named = [](const auto& names) {
    return [&names](std::string_view name) { return ValueNamed(names, name); };
  };
  if (!overlay_choice("overlay.update_interval_ms",
                      "NIGHTCAP_OVERLAY_UPDATE_INTERVAL_MS",
                      named(kOverlayUpdateIntervals),
                      "250, 500, 1000, 2000, or 4000") ||
      !overlay_choice("overlay.keys_style", "NIGHTCAP_OVERLAY_KEYS_STYLE",
                      named(kOverlayKeyStyles), "keycaps, outline, or pill") ||
      !overlay_choice("overlay.keys_preset", "NIGHTCAP_OVERLAY_KEYS_PRESET",
                      named(kOverlayKeyPresets),
                      "movement, action, or full") ||
      !overlay_choice("overlay.keys_mouse", "NIGHTCAP_OVERLAY_KEYS_MOUSE",
                      named(kOverlayKeyMouse),
                      "off, clicks, or movement") ||
      !overlay_choice("overlay.keys_device", "NIGHTCAP_OVERLAY_KEYS_DEVICE",
                      named(kOverlayKeyDevices),
                      "auto, keys, or controller") ||
      !overlay_choice("overlay.keys_controller",
                      "NIGHTCAP_OVERLAY_KEYS_CONTROLLER",
                      named(kOverlayKeyControllers),
                      "auto, xbox, or playstation") ||
      !overlay_choice("overlay.edit_key", "NIGHTCAP_OVERLAY_EDIT_KEY",
                      &ParseOverlayEditKey,
                      "off, or a key or mouse button such as f8, left_alt, or "
                      "mouse_4")) {
    return false;
  }
  if (const auto backend = value("graphics.backend"); backend.has_value()) {
    if (RuntimeConfig::ParseGraphicsBackend(*backend) ==
        GraphicsBackend::kUnknown) {
      *error = "graphics.backend is not supported: " + *backend;
      return false;
    }
    (*environment)["MOCKTAIL_GRAPHICS_BACKEND"] = *backend;
  }
  if (const auto frame_rate = value("graphics.frame_rate_limit");
      frame_rate.has_value()) {
    if (!ParseFrameRatePolicy(*frame_rate).valid()) {
      *error = "graphics.frame_rate_limit is not supported: " + *frame_rate;
      return false;
    }
    (*environment)["MOCKTAIL_FRAME_RATE_LIMIT"] = *frame_rate;
  }
  if (const auto vsync = value("graphics.vsync"); vsync.has_value()) {
    if (*vsync != "auto" && *vsync != "on" && *vsync != "off") {
      *error = "graphics.vsync must be auto, on, or off";
      return false;
    }
    (*environment)["MOCKTAIL_VSYNC"] = *vsync;
  }
  if (const auto compression = value("graphics.texture_compression");
      compression.has_value()) {
    bool parsed = false;
    if (!ParseBoolean(*compression, &parsed)) {
      *error = "graphics.texture_compression must be true or false";
      return false;
    }
    (*environment)["MOCKTAIL_ETC2_BC_TRANSCODE"] = parsed ? "1" : "0";
  }
  for (const auto& [key, variable] :
       {std::pair{"graphics.smooth_texture_loading",
                  "MOCKTAIL_ETC2_ENCODE_BUDGET"},
        std::pair{"assets.overlay", "MOCKTAIL_ASSET_OVERLAY"},
        std::pair{"assets.texture_overrides", "MOCKTAIL_TEXTURE_OVERRIDES"}}) {
    if (const auto setting = value(key); setting.has_value()) {
      bool parsed = false;
      if (!ParseBoolean(*setting, &parsed)) {
        *error = std::string(key) + " must be true or false";
        return false;
      }
      (*environment)[variable] = parsed ? "1" : "0";
    }
  }
  if (const auto mode = value("graphics.present_mode"); mode.has_value()) {
    if (!RuntimeConfig::IsValidPresentMode(*mode)) {
      *error = "graphics.present_mode must be auto, fifo, mailbox, or immediate";
      return false;
    }
    (*environment)["MOCKTAIL_PRESENT_MODE"] = *mode;
  }
  if (const auto multithreaded_rendering =
          value("performance.multithreaded_rendering");
      multithreaded_rendering.has_value()) {
    bool parsed = false;
    if (!ParseBoolean(*multithreaded_rendering, &parsed)) {
      *error = "performance.multithreaded_rendering must be true or false";
      return false;
    }
    (*environment)["MOCKTAIL_MULTITHREADED_RENDERING"] = parsed ? "1" : "0";
  }
  if (const auto physics_worker_mode = value("performance.physics_worker_mode");
      physics_worker_mode.has_value()) {
    PhysicsWorkerMode parsed = PhysicsWorkerMode::kAuto;
    if (!ParsePhysicsWorkerMode(*physics_worker_mode, &parsed)) {
      *error =
          "performance.physics_worker_mode must be auto, latency, or "
          "throughput";
      return false;
    }
    (*environment)["MOCKTAIL_PHYSICS_WORKER_MODE"] =
        std::string(PhysicsWorkerModeName(parsed));
  }
  if (const auto memory_limit = value("performance.memory_limit_mb");
      memory_limit.has_value()) {
    const PerformancePolicy parsed = ParsePerformancePolicy("0", *memory_limit);
    if (!parsed.memory_limit_valid) {
      *error = "performance.memory_limit_mb must be a non-negative integer";
      return false;
    }
    (*environment)["MOCKTAIL_MEMORY_LIMIT_MB"] =
        std::to_string(parsed.memory_limit_mb);
  }
  if (const auto game_mode = value("performance.gamemode");
      game_mode.has_value()) {
    GameModePolicy parsed = GameModePolicy::kAuto;
    if (!ParseGameModePolicy(*game_mode, &parsed)) {
      *error = "performance.gamemode must be auto, on, or off";
      return false;
    }
    (*environment)["MOCKTAIL_GAMEMODE"] = GameModePolicyName(parsed);
  }
  if (const auto mangohud = value("performance.mangohud");
      mangohud.has_value()) {
    bool parsed = false;
    if (!ParseBoolean(*mangohud, &parsed)) {
      *error = "performance.mangohud must be true or false";
      return false;
    }
    (*environment)["MANGOHUD"] = parsed ? "1" : "0";
  }
  if (const auto output_device = value("audio.output_device");
      output_device.has_value()) {
    if (!IsValidDeviceProfileValue(*output_device, 512)) {
      *error =
          "audio.output_device must be non-empty, bounded, and contain no "
          "control bytes";
      return false;
    }
    (*environment)["MOCKTAIL_AUDIO_OUTPUT_DEVICE"] = *output_device;
  }
  if (const auto input_device = value("audio.input_device");
      input_device.has_value()) {
    if (!IsValidDeviceProfileValue(*input_device, 512)) {
      *error =
          "audio.input_device must be non-empty, bounded, and contain no "
          "control bytes";
      return false;
    }
    (*environment)["MOCKTAIL_AUDIO_INPUT_DEVICE"] = *input_device;
  }
  for (const auto& [key, variable] : {
           std::pair<std::string_view, std::string_view>("window.width",
                                                         "MOCKTAIL_WIN_WIDTH"),
           {"window.height", "MOCKTAIL_WIN_HEIGHT"},
       }) {
    if (const auto configured = value(key); configured.has_value()) {
      int parsed = 0;
      if (!ParsePositiveInt(*configured, &parsed)) {
        *error = std::string(key) + " must be a positive integer";
        return false;
      }
      (*environment)[std::string(variable)] = std::to_string(parsed);
    }
  }
  if (const auto title = value("window.title"); title.has_value()) {
    if (title->empty()) {
      *error = "window.title must not be empty";
      return false;
    }
    (*environment)["MOCKTAIL_WIN_TITLE"] = *title;
  }
  if (const auto high_dpi = value("window.high_dpi"); high_dpi.has_value()) {
    bool parsed = false;
    if (!ParseBoolean(*high_dpi, &parsed)) {
      *error = "window.high_dpi must be true or false";
      return false;
    }
    (*environment)["MOCKTAIL_WIN_HIGH_DPI"] = parsed ? "1" : "0";
  }
  if (const auto touch = value("input.touch_enabled"); touch.has_value()) {
    bool parsed = false;
    if (!ParseBoolean(*touch, &parsed)) {
      *error = "input.touch_enabled must be true or false";
      return false;
    }
    (*environment)["MOCKTAIL_TOUCH_MODE"] = parsed ? "on" : "off";
  }
  if (const auto raw_mouse = value("input.raw_mouse"); raw_mouse.has_value()) {
    bool parsed = false;
    if (!ParseBoolean(*raw_mouse, &parsed)) {
      *error = "input.raw_mouse must be true or false";
      return false;
    }
    (*environment)["MOCKTAIL_RAW_MOUSE"] = parsed ? "on" : "off";
  }
  if (const auto anti_afk = value("input.anti_afk"); anti_afk.has_value()) {
    bool parsed = false;
    if (!ParseBoolean(*anti_afk, &parsed)) {
      *error = "input.anti_afk must be true or false";
      return false;
    }
    (*environment)["NIGHTCAP_ANTI_AFK"] = parsed ? "on" : "off";
  }
  if (const auto system_cursor = value("input.system_cursor");
      system_cursor.has_value()) {
    bool parsed = false;
    if (!ParseBoolean(*system_cursor, &parsed)) {
      *error = "input.system_cursor must be true or false";
      return false;
    }
    (*environment)["MOCKTAIL_SYSTEM_CURSOR"] = parsed ? "on" : "off";
  }
  if (const auto hardware_cursor = value("input.hardware_cursor");
      hardware_cursor.has_value()) {
    bool parsed = false;
    if (!ParseBoolean(*hardware_cursor, &parsed)) {
      *error = "input.hardware_cursor must be true or false";
      return false;
    }
    (*environment)["MOCKTAIL_HARDWARE_CURSOR"] = parsed ? "on" : "off";
  }
  if (const auto deadzone = value("input.controller_deadzone");
      deadzone.has_value()) {
    if (!ParseControllerDeadzone(*deadzone).has_value()) {
      *error = "input.controller_deadzone must be a whole number from 0 to " +
               std::to_string(kMaximumControllerDeadzone);
      return false;
    }
    (*environment)["MOCKTAIL_CONTROLLER_DEADZONE"] = *deadzone;
  }
  if (const auto servers = value("launcher.server_history");
      servers.has_value()) {
    if (!nightcap::session::ParseServerHistoryLimit(*servers).has_value()) {
      *error = "launcher.server_history must be a whole number from 0 to " +
               std::to_string(nightcap::session::kServerHistoryMax);
      return false;
    }
    (*environment)["NIGHTCAP_SERVER_HISTORY"] = *servers;
  }
  if (const auto quick = value("launcher.quick_settings");
      quick.has_value()) {
    // Setting keys, comma-separated; only the settings window reads them.
    if (quick->size() > 512 ||
        quick->find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_.,") !=
            std::string::npos) {
      *error = "launcher.quick_settings must be setting keys separated by "
               "commas";
      return false;
    }
    (*environment)["NIGHTCAP_QUICK_SETTINGS"] = *quick;
  }
  if (const auto wrapper = value("launch.wrapper"); wrapper.has_value()) {
    (*environment)["NIGHTCAP_LAUNCH_WRAPPER"] = *wrapper;
  }
  if (const auto variables = value("launch.environment");
      variables.has_value()) {
    (*environment)["NIGHTCAP_LAUNCH_ENVIRONMENT"] = *variables;
  }
  // Only the settings window reads these.
  if (const auto after_play = value("launcher.after_play");
      after_play.has_value()) {
    if (*after_play != "keep" && *after_play != "minimize" &&
        *after_play != "close") {
      *error = "launcher.after_play must be keep, minimize, or close";
      return false;
    }
    (*environment)["NIGHTCAP_AFTER_PLAY"] = *after_play;
  }
  if (const auto background = value("launcher.home_background");
      background.has_value()) {
    if (*background != "nightcap" && *background != "off" &&
        *background != "custom") {
      *error = "launcher.home_background must be nightcap, off, or custom";
      return false;
    }
    (*environment)["NIGHTCAP_HOME_BACKGROUND"] = *background;
  }
  if (const auto image = value("launcher.home_background_image");
      image.has_value()) {
    if (image->empty() || !std::filesystem::path(*image).is_absolute()) {
      *error = "launcher.home_background_image must be an absolute file path";
      return false;
    }
    (*environment)["NIGHTCAP_HOME_BACKGROUND_IMAGE"] = *image;
  }
  if (const auto opacity = value("launcher.window_opacity"); opacity.has_value()) {
    int percent = 0;
    const char* end = opacity->data() + opacity->size();
    const auto parsed = std::from_chars(opacity->data(), end, percent);
    if (opacity->empty() || parsed.ec != std::errc() || parsed.ptr != end ||
        percent < 50 || percent > 100) {
      *error = "launcher.window_opacity must be a whole number from 50 to 100";
      return false;
    }
    (*environment)["NIGHTCAP_WINDOW_OPACITY"] = *opacity;
  }
  if (const auto desktop_playability =
          value("compatibility.desktop_playability");
      desktop_playability.has_value()) {
    bool parsed = false;
    if (!ParseBoolean(*desktop_playability, &parsed)) {
      *error = "compatibility.desktop_playability must be true or false";
      return false;
    }
    (*environment)["MOCKTAIL_DESKTOP_PLAYABILITY"] = parsed ? "1" : "0";
  }
  const auto proxy_host = value("network.proxy_host");
  const auto proxy_port = value("network.proxy_port");
  const auto proxy_scheme = value("network.proxy_scheme");
  const auto proxy_username = value("network.proxy_username");
  const auto proxy_password = value("network.proxy_password");
  bool use_system_proxy = false;
  if (const auto system_proxy = value("network.use_system_proxy");
      system_proxy.has_value()) {
    if (!ParseBoolean(*system_proxy, &use_system_proxy)) {
      *error = "network.use_system_proxy must be true or false";
      return false;
    }
    (*environment)["MOCKTAIL_USE_SYSTEM_PROXY"] =
        use_system_proxy ? "1" : "0";
  }
  if (proxy_host.has_value() != proxy_port.has_value() ||
      (proxy_scheme.has_value() && !proxy_host.has_value())) {
    *error =
        "network.proxy_host and network.proxy_port must be configured together";
    return false;
  }
  if (use_system_proxy && proxy_host.has_value()) {
    *error = "network.use_system_proxy cannot be combined with a fixed proxy";
    return false;
  }
  if (proxy_username.has_value() != proxy_password.has_value() ||
      (proxy_username.has_value() &&
       (!proxy_host.has_value() || proxy_username->empty()))) {
    *error = "proxy_username and proxy_password require a fixed proxy "
             "and must be configured together with a nonempty username";
    return false;
  }
  if (proxy_host.has_value()) {
    const auto proxy = ParseNetworkProxyConfig(
        *proxy_host, *proxy_port, proxy_scheme.value_or("http"),
        proxy_username.value_or(""), proxy_password.value_or(""));
    if (!proxy.has_value()) {
      *error =
          "network proxy must use a valid host without a scheme, a port "
          "from 1 to 65535, an HTTP or SOCKS5 scheme, and valid credentials";
      return false;
    }
    (*environment)["MOCKTAIL_HTTP_PROXY_HOST"] = *proxy_host;
    (*environment)["MOCKTAIL_HTTP_PROXY_PORT"] = *proxy_port;
    (*environment)["MOCKTAIL_HTTP_PROXY_SCHEME"] = proxy->scheme;
    (*environment)["MOCKTAIL_HTTP_PROXY_USERNAME"] = proxy->username;
    (*environment)["MOCKTAIL_HTTP_PROXY_PASSWORD"] = proxy->password;
  }
  if (const auto ca_bundle = value("network.ca_bundle");
      ca_bundle.has_value()) {
    const std::filesystem::path path(*ca_bundle);
    if (ca_bundle->empty() || !path.is_absolute()) {
      *error = "network.ca_bundle must be an absolute file path";
      return false;
    }
    (*environment)["MOCKTAIL_CA_BUNDLE"] = *ca_bundle;
  }
  for (const auto& [key, variable] : {
           std::pair<std::string_view, std::string_view>(
               "integrations.discord_rpc.enabled",
               "MOCKTAIL_DISCORD_RPC_ENABLED"),
           {"auth.use_libsecret", "MOCKTAIL_USE_LIBSECRET"},
           {"launcher.open_game_directly", "NIGHTCAP_OPEN_GAME_DIRECTLY"},
           // Only the settings window reads it.
           {"launcher.check_servers", "NIGHTCAP_CHECK_SERVERS"},
           {"launcher.reopen_after_game", "NIGHTCAP_REOPEN_AFTER_GAME"},
           {"window.close_on_leave", "NIGHTCAP_CLOSE_ON_LEAVE"},
           // Only the settings window reads it.
           {"vr.play_button", "NIGHTCAP_VR_PLAY_BUTTON"},
           {"integrations.discord_rpc.show_place_name",
            "MOCKTAIL_DISCORD_RPC_SHOW_PLACE_NAME"},
           {"integrations.discord_rpc.show_elapsed_time",
            "MOCKTAIL_DISCORD_RPC_SHOW_ELAPSED_TIME"},
           {"integrations.discord_rpc.join.enabled",
            "MOCKTAIL_DISCORD_RPC_JOIN_ENABLED"},
           {"integrations.discord_rpc.join.public_servers_only",
            "MOCKTAIL_DISCORD_RPC_PUBLIC_SERVERS_ONLY"},
       }) {
    const std::optional<std::string> configured = value(key);
    if (!configured.has_value()) {
      continue;
    }
    bool parsed = false;
    if (!ParseBoolean(*configured, &parsed)) {
      *error = std::string(key) + " must be true or false";
      return false;
    }
    (*environment)[std::string(variable)] = parsed ? "1" : "0";
  }
  if (const auto app = value("integrations.discord_rpc.app")) {
    if (*app != "nightcap" && *app != "roblox") {
      *error = "integrations.discord_rpc.app must be nightcap or roblox";
      return false;
    }
    (*environment)["MOCKTAIL_DISCORD_APP"] = *app;
  }
  if (const auto application_id =
          value("integrations.discord_rpc.application_id");
      application_id.has_value()) {
    if (application_id->size() < 17 || application_id->size() > 20 ||
        !std::all_of(application_id->begin(), application_id->end(),
                     [](unsigned char byte) {
                       return byte >= '0' && byte <= '9';
                     })) {
      *error = "integrations.discord_rpc.application_id must be a Discord "
               "snowflake";
      return false;
    }
    (*environment)["MOCKTAIL_DISCORD_APPLICATION_ID"] = *application_id;
  }
  struct DiscordStringField {
    std::string_view yaml;
    std::string_view variable;
    std::size_t maximum;
  };
  for (const DiscordStringField& field : {
           DiscordStringField{"integrations.discord_rpc.join.button_label",
                              "MOCKTAIL_DISCORD_RPC_JOIN_BUTTON_LABEL", 32},
           {"integrations.discord_rpc.text.browsing",
            "MOCKTAIL_DISCORD_RPC_TEXT_BROWSING", 128},
           {"integrations.discord_rpc.text.joining",
            "MOCKTAIL_DISCORD_RPC_TEXT_JOINING", 128},
           {"integrations.discord_rpc.text.playing",
            "MOCKTAIL_DISCORD_RPC_TEXT_PLAYING", 128},
           {"integrations.discord_rpc.text.unknown_place",
            "MOCKTAIL_DISCORD_RPC_TEXT_UNKNOWN_PLACE", 128},
       }) {
    const std::optional<std::string> configured = value(field.yaml);
    if (!configured.has_value()) {
      continue;
    }
    if (configured->empty() || configured->size() > field.maximum ||
        std::any_of(configured->begin(), configured->end(),
                    [](unsigned char byte) {
                      return byte < 0x20 || byte == 0x7f;
                    })) {
      *error = std::string(field.yaml) +
               " must be non-empty, bounded, and contain no control bytes";
      return false;
    }
    (*environment)[std::string(field.variable)] = *configured;
  }
  // Presence fields may be empty: an empty value hides that field.
  for (const DiscordStringField& field : {
           DiscordStringField{"integrations.discord_rpc.text.title",
                              "MOCKTAIL_DISCORD_RPC_TEXT_TITLE", 128},
           {"integrations.discord_rpc.text.state",
            "MOCKTAIL_DISCORD_RPC_TEXT_STATE", 128},
           {"integrations.discord_rpc.images.large",
            "MOCKTAIL_DISCORD_RPC_IMAGE_LARGE", 512},
           {"integrations.discord_rpc.images.large_text",
            "MOCKTAIL_DISCORD_RPC_IMAGE_LARGE_TEXT", 128},
           {"integrations.discord_rpc.images.small",
            "MOCKTAIL_DISCORD_RPC_IMAGE_SMALL", 512},
           {"integrations.discord_rpc.images.small_text",
            "MOCKTAIL_DISCORD_RPC_IMAGE_SMALL_TEXT", 128},
       }) {
    const std::optional<std::string> configured = value(field.yaml);
    if (!configured.has_value()) {
      continue;
    }
    if (configured->size() > field.maximum ||
        std::any_of(configured->begin(), configured->end(),
                    [](unsigned char byte) {
                      return byte < 0x20 || byte == 0x7f;
                    })) {
      *error = std::string(field.yaml) +
               " must be bounded and contain no control bytes";
      return false;
    }
    (*environment)[std::string(field.variable)] = *configured;
  }
  return true;
}

bool ParseYaml(std::string_view contents, const std::string& source,
               ValueMap* values, bool* loaded, std::string* error);

bool LoadYaml(const std::filesystem::path& path, ValueMap* values, bool* loaded,
              std::string* error) {
  const int descriptor = open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
  if (descriptor < 0) {
    if (errno == ENOENT) {
      *loaded = false;
      return true;
    }
    *error = "cannot open runtime configuration: " + path.string();
    return false;
  }

  struct stat metadata = {};
  if (fstat(descriptor, &metadata) != 0 || !S_ISREG(metadata.st_mode) ||
      metadata.st_size < 0 ||
      static_cast<std::uintmax_t>(metadata.st_size) >
          kMaximumRuntimeConfigBytes) {
    (void)close(descriptor);
    *error =
        "runtime configuration must be a regular file no larger than 1 MiB";
    return false;
  }

  std::string contents;
  contents.reserve(static_cast<std::size_t>(metadata.st_size));
  std::array<char, 16U * 1024U> buffer = {};
  while (true) {
    const ssize_t bytes = read(descriptor, buffer.data(), buffer.size());
    if (bytes == 0) {
      break;
    }
    if (bytes < 0) {
      if (errno == EINTR) {
        continue;
      }
      (void)close(descriptor);
      *error = "cannot read runtime configuration: " + path.string();
      return false;
    }
    if (contents.size() + static_cast<std::size_t>(bytes) >
        kMaximumRuntimeConfigBytes) {
      (void)close(descriptor);
      *error = "runtime configuration exceeds 1 MiB";
      return false;
    }
    contents.append(buffer.data(), static_cast<std::size_t>(bytes));
  }
  if (close(descriptor) != 0) {
    *error = "cannot close runtime configuration: " + path.string();
    return false;
  }
  return ParseYaml(contents, path.string(), values, loaded, error);
}

bool ParseYaml(std::string_view contents, const std::string& source,
               ValueMap* values, bool* loaded, std::string* error) {
  yaml_parser_t parser;
  if (!yaml_parser_initialize(&parser)) {
    *error = "cannot initialize YAML parser";
    return false;
  }
  yaml_document_t document;
  yaml_parser_set_input_string(
      &parser, reinterpret_cast<const unsigned char*>(contents.data()),
      contents.size());
  const bool parsed = yaml_parser_load(&parser, &document) != 0;
  if (!parsed) {
    *error = "invalid YAML in " + source;
    yaml_parser_delete(&parser);
    return false;
  }
  yaml_node_t* root = yaml_document_get_root_node(&document);
  bool valid = true;
  if (root == nullptr || root->type != YAML_MAPPING_NODE) {
    *error = "runtime configuration root must be a mapping";
    valid = false;
  } else {
    std::unordered_set<std::string> top_level_keys;
    for (yaml_node_pair_t* pair = root->data.mapping.pairs.start;
         valid && pair != root->data.mapping.pairs.top; ++pair) {
      const yaml_node_t* key_node =
          yaml_document_get_node(&document, pair->key);
      const yaml_node_t* value_node =
          yaml_document_get_node(&document, pair->value);
      const std::string key = Scalar(key_node);
      if (key.empty() || !top_level_keys.insert(key).second) {
        *error = "runtime configuration has an empty or duplicate key";
        valid = false;
      } else if (key == "version") {
        if (value_node == nullptr || value_node->type != YAML_SCALAR_NODE) {
          *error = "version must be a scalar";
          valid = false;
        } else {
          (*values)["version"] = Scalar(value_node);
        }
      } else if (key == "device") {
        if (value_node != nullptr && value_node->type == YAML_SCALAR_NODE) {
          (*values)["device"] = Scalar(value_node);
        } else if (value_node != nullptr &&
                   value_node->type == YAML_MAPPING_NODE) {
          (*values)["device.__mapping"] = "true";
          valid = ReadMapping(&document, value_node, key, values, error);
        } else {
          *error = "device must be a preset scalar or detailed mapping";
          valid = false;
        }
      } else if (key == "launch" && value_node != nullptr &&
                 value_node->type == YAML_SCALAR_NODE &&
                 (Scalar(value_node).empty() || Scalar(value_node) == "~" ||
                  Scalar(value_node) == "null")) {
        // Both its keys are optional, so removing the last one leaves it empty.
      } else if (key == "runtime" || key == "appearance" || key == "auth" ||
                 key == "vr" || key == "graphics" || key == "performance" ||
                 key == "audio" || key == "window" || key == "input" ||
                 key == "compatibility" || key == "network" ||
                 key == "overlay" || key == "assets" || key == "launcher" ||
                 key == "launch") {
        valid = ReadMapping(&document, value_node, key, values, error);
      } else if (key == "integrations") {
        valid = ReadNestedMapping(&document, value_node, key, 2, values, error);
      }
      // Other top-level sections are owned by subsystems such as the
      // updater. This loader ignores rather than misparses them.
    }
  }
  yaml_document_delete(&document);
  yaml_parser_delete(&parser);
  *loaded = valid;
  return valid;
}

std::string FrameRateValue(const FrameRatePolicy& policy) {
  if (policy.mode == FrameRateLimitMode::kUnmanaged) {
    return "-1";
  }
  if (policy.mode == FrameRateLimitMode::kUnlimited) {
    return "unlimited";
  }
  if (policy.mode == FrameRateLimitMode::kFixed) {
    return std::to_string(policy.fixed_fps);
  }
  return "display";
}

bool SetEnvironmentValue(const char* name, const std::string& value,
                         std::string* error) {
  if (setenv(name, value.c_str(), 1) == 0) {
    return true;
  }
  if (error != nullptr) {
    *error = std::string("cannot export resolved runtime setting: ") + name;
  }
  return false;
}

bool UnsetEnvironmentValue(const char* name, std::string* error) {
  if (unsetenv(name) == 0) {
    return true;
  }
  if (error != nullptr) {
    *error = std::string("cannot clear resolved runtime setting: ") + name;
  }
  return false;
}

RuntimeConfigLoadResult Resolve(const Environment& environment, ValueMap yaml,
                                RuntimeConfigLoadResult result) {
  ValueMap fallback;
  std::string error;
  while (result.file_loaded && !ValidateAndMap(yaml, &fallback, &error)) {
    // Leave out only the key the error names: an unknown key, or a value this
    // build rejects. An error naming no single key, such as a bad proxy, still
    // fails, so a setting is never dropped to satisfy a rule between keys.
    // The version is never left out: a newer file format must not half-load.
    // device.__mapping is the loader's own marker, not a key in the file.
    std::optional<std::string> culprit;
    for (const auto& [key, ignored] : yaml) {
      if (key == "version" || key == "device.__mapping") continue;
      const std::string unknown = ": " + key;
      if (error.rfind(key + " ", 0) == 0 ||
          (error.size() > unknown.size() &&
           error.compare(error.size() - unknown.size(), unknown.size(),
                         unknown) == 0)) {
        culprit = key;
        break;
      }
    }
    if (!culprit.has_value()) {
      result.error = error;
      return result;
    }
    result.ignored.push_back(
        {*culprit, error,
         error.rfind("unknown runtime configuration key: ", 0) == 0,
         yaml.at(*culprit)});
    yaml.erase(*culprit);
    fallback.clear();
    error.clear();
  }
  // The older name for MOCKTAIL_VR_WORLD_SCALE overrides vr.world_scale too.
  if (environment.Get("MOCKTAIL_VR_EYE_OFFSET_SCALE").has_value() &&
      !environment.Get("MOCKTAIL_VR_WORLD_SCALE").has_value()) {
    fallback.erase("MOCKTAIL_VR_WORLD_SCALE");
  }
  const LayeredEnvironment layered(environment, std::move(fallback));
  result.config = RuntimeConfig::FromEnvironment(layered);
  if (!result.config.frame_rate().valid()) {
    result.error = "frame-rate policy is invalid";
  } else if (!result.config.vr_frame_rate().valid()) {
    result.error = "VR frame-rate policy is invalid";
  } else if (!result.config.vr_valid()) {
    result.error = "VR configuration is invalid: MOCKTAIL_VR_ENABLED must be "
                   "1/0, true/false, or on/off, and MOCKTAIL_VR_MODE on, off, "
                   "or auto";
  } else if (!result.config.device_profile_valid()) {
    result.error = "device profile is invalid";
  } else if (!result.config.input_capabilities().touch_enabled &&
             !result.config.input_capabilities().mouse_enabled &&
             !result.config.input_capabilities().keyboard_enabled) {
    result.error = "device must expose at least one usable input capability";
  } else if (result.config.graphics_backend() == GraphicsBackend::kUnknown) {
    result.error = "graphics backend is invalid";
  } else if (!result.config.theme_mode_valid()) {
    result.error = "theme mode is invalid";
  } else if (!result.config.overlay().valid) {
    result.error = "overlay settings are invalid";
  } else if (!result.config.window().high_dpi_valid) {
    result.error = "window high-DPI policy is invalid";
  } else if (result.config.vsync_mode() != "auto" &&
             result.config.vsync_mode() != "on" &&
             result.config.vsync_mode() != "off") {
    result.error = "VSync policy is invalid";
  } else if (!RuntimeConfig::IsValidPresentMode(result.config.present_mode())) {
    result.error = "graphics.present_mode must be auto, fifo, mailbox, or immediate";
  } else if (!result.config.audio_output_device_valid()) {
    result.error = "audio output device is invalid";
  } else if (!result.config.audio_input_device_valid()) {
    result.error = "audio input device is invalid";
  } else if (!result.config.performance().memory_limit_valid) {
    result.error = "memory-limit policy is invalid";
  } else if (!result.config.performance().game_mode_valid) {
    result.error = "GameMode policy is invalid";
  } else if (!result.config.performance().physics_worker_mode_valid) {
    result.error = "physics worker policy is invalid";
  } else if (!result.config.ca_bundle_valid()) {
    result.error = "CA bundle path is invalid";
  } else if (!result.config.discord_rpc_valid()) {
    result.error = "Discord Rich Presence configuration is invalid";
  }
  return result;
}

}  // namespace

RuntimeConfigLoadResult LoadRuntimeConfig(
    const Environment& environment, const std::filesystem::path& config_file) {
  RuntimeConfigLoadResult result;
  ValueMap yaml;
  if (!LoadYaml(config_file, &yaml, &result.file_loaded, &result.error)) {
    return result;
  }
  return Resolve(environment, std::move(yaml), std::move(result));
}

RuntimeConfigLoadResult LoadRuntimeConfigText(const Environment& environment,
                                              std::string_view text) {
  RuntimeConfigLoadResult result;
  ValueMap yaml;
  if (!ParseYaml(text, "runtime configuration text", &yaml,
                 &result.file_loaded, &result.error)) {
    return result;
  }
  return Resolve(environment, std::move(yaml), std::move(result));
}

bool ExportRuntimeConfigEnvironment(const RuntimeConfig& config,
                                    std::string* error) {
  if (!config.vr_valid()) {
    if (error != nullptr) *error = "cannot export an invalid VR configuration";
    return false;
  }
  if (!RuntimeConfig::IsValidPresentMode(config.present_mode())) {
    if (error != nullptr) *error = "cannot export an invalid present mode";
    return false;
  }
  if (!config.device_profile_valid()) {
    if (error != nullptr) {
      *error = "cannot export an invalid device profile";
    }
    return false;
  }
  if (!config.audio_output_device_valid()) {
    if (error != nullptr) {
      *error = "cannot export an invalid audio output device";
    }
    return false;
  }
  if (!config.audio_input_device_valid()) {
    if (error != nullptr) {
      *error = "cannot export an invalid audio input device";
    }
    return false;
  }
  if (!config.performance().memory_limit_valid) {
    if (error != nullptr) {
      *error = "cannot export an invalid memory-limit policy";
    }
    return false;
  }
  if (!config.performance().game_mode_valid) {
    if (error != nullptr) {
      *error = "cannot export an invalid GameMode policy";
    }
    return false;
  }
  if (!config.performance().physics_worker_mode_valid) {
    if (error != nullptr) {
      *error = "cannot export an invalid physics worker policy";
    }
    return false;
  }
  if (!config.ca_bundle_valid()) {
    if (error != nullptr) {
      *error = "cannot export an invalid CA bundle path";
    }
    return false;
  }
  if (!config.discord_rpc_valid()) {
    if (error != nullptr) {
      *error = "cannot export an invalid Discord Rich Presence policy";
    }
    return false;
  }
  const DeviceProfile& device = config.device_profile();
  const bool base_exported =
      SetEnvironmentValue("MOCKTAIL_HEADLESS", config.headless() ? "1" : "0",
                          error) &&
      SetEnvironmentValue("MOCKTAIL_VR_ENABLED", config.vr_enabled() ? "1" : "0",
                          error) &&
      SetEnvironmentValue("MOCKTAIL_DEVICE_PROFILE", std::string(device.name),
                          error) &&
      SetEnvironmentValue("MOCKTAIL_DEVICE_CLASS",
                          std::string(DeviceClassName(device.device_class)),
                          error) &&
      SetEnvironmentValue("MOCKTAIL_DEVICE_PLATFORM_NAME",
                          std::string(device.platform_name), error) &&
      SetEnvironmentValue("MOCKTAIL_DEVICE_NAME",
                          std::string(device.display_name), error) &&
      SetEnvironmentValue("MOCKTAIL_DEVICE_MANUFACTURER",
                          std::string(device.manufacturer), error) &&
      SetEnvironmentValue("MOCKTAIL_DEVICE_MODEL", std::string(device.model),
                          error) &&
      SetEnvironmentValue("MOCKTAIL_DEVICE_BRAND", std::string(device.brand),
                          error) &&
      SetEnvironmentValue("MOCKTAIL_DEVICE_CODE",
                          std::string(device.device_code), error) &&
      SetEnvironmentValue("MOCKTAIL_DEVICE_SKU", std::string(device.device_sku),
                          error) &&
      SetEnvironmentValue("MOCKTAIL_DEVICE_SOC_MODEL",
                          std::string(device.soc_model), error) &&
      SetEnvironmentValue("ROBLOX_LIB_PATH",
                          config.roblox_library_path().string(), error) &&
      SetEnvironmentValue("MOCKTAIL_GRAPHICS_BACKEND",
                          config.graphics_backend_name(), error) &&
      SetEnvironmentValue("MOCKTAIL_THEME", config.theme_mode(), error) &&
      SetEnvironmentValue("MOCKTAIL_OVERLAY_LOCATION",
                          config.overlay().location ? "on" : "off", error) &&
      SetEnvironmentValue("NIGHTCAP_OVERLAY_LOCATION_FLAG",
                          config.overlay().location_flag ? "on" : "off",
                          error) &&
      SetEnvironmentValue(
          "MOCKTAIL_OVERLAY_LOCATION_OFFSET",
          std::to_string(config.overlay().location_offset), error) &&
      SetEnvironmentValue("MOCKTAIL_OVERLAY_FPS",
                          config.overlay().fps ? "on" : "off", error) &&
      SetEnvironmentValue("MOCKTAIL_OVERLAY_PING",
                          config.overlay().ping ? "on" : "off", error) &&
      SetEnvironmentValue("MOCKTAIL_OVERLAY_POSITION",
                          std::string(OverlayPositionName(
                              config.overlay().position)),
                          error) &&
      SetEnvironmentValue(
          "NIGHTCAP_OVERLAY_UPDATE_INTERVAL_MS",
          std::to_string(config.overlay().update_interval_ms), error) &&
      SetEnvironmentValue(
          "NIGHTCAP_OVERLAY_EDIT_KEY",
          std::string(OverlayEditKeyName(config.overlay().edit_key)), error) &&
      SetEnvironmentValue("NIGHTCAP_OVERLAY_KEYS",
                          config.overlay().keys ? "on" : "off", error) &&
      SetEnvironmentValue(
          "NIGHTCAP_OVERLAY_KEYS_STYLE",
          std::string(NameFor(kOverlayKeyStyles, config.overlay().keys_style)),
          error) &&
      SetEnvironmentValue("NIGHTCAP_OVERLAY_KEYS_PRESET",
                          std::string(NameFor(kOverlayKeyPresets,
                                              config.overlay().keys_preset)),
                          error) &&
      SetEnvironmentValue(
          "NIGHTCAP_OVERLAY_KEYS_MOUSE",
          std::string(NameFor(kOverlayKeyMouse, config.overlay().keys_mouse)),
          error) &&
      SetEnvironmentValue("NIGHTCAP_OVERLAY_KEYS_DEVICE",
                          std::string(NameFor(kOverlayKeyDevices,
                                              config.overlay().keys_device)),
                          error) &&
      SetEnvironmentValue("NIGHTCAP_OVERLAY_KEYS_CONTROLLER",
                          std::string(NameFor(kOverlayKeyControllers,
                                              config.overlay().keys_controller)),
                          error) &&
      SetEnvironmentValue("MOCKTAIL_WIN_WIDTH",
                          std::to_string(config.window().width), error) &&
      SetEnvironmentValue("MOCKTAIL_WIN_HEIGHT",
                          std::to_string(config.window().height), error) &&
      SetEnvironmentValue("MOCKTAIL_WIN_TITLE", config.window().title, error) &&
      SetEnvironmentValue("MOCKTAIL_WIN_HIGH_DPI",
                          config.window().high_dpi ? "1" : "0", error) &&
      SetEnvironmentValue("NIGHTCAP_CLOSE_ON_LEAVE",
                          config.close_on_leave() ? "1" : "0", error) &&
      SetEnvironmentValue(
          "MOCKTAIL_TOUCH_MODE",
          config.input_capabilities().touch_enabled ? "on" : "off", error) &&
      SetEnvironmentValue(
          "MOCKTAIL_MOUSE_MODE",
          config.input_capabilities().mouse_enabled ? "on" : "off", error) &&
      SetEnvironmentValue(
          "MOCKTAIL_KEYBOARD_MODE",
          config.input_capabilities().keyboard_enabled ? "on" : "off", error) &&
      SetEnvironmentValue("MOCKTAIL_RAW_MOUSE",
                          config.input_capabilities().raw_mouse ? "on" : "off",
                          error) &&
      SetEnvironmentValue(
          "NIGHTCAP_ANTI_AFK",
          config.input_capabilities().anti_afk ? "on" : "off", error) &&
      SetEnvironmentValue(
          "MOCKTAIL_SYSTEM_CURSOR",
          config.input_capabilities().system_cursor ? "on" : "off", error) &&
      SetEnvironmentValue(
          "MOCKTAIL_HARDWARE_CURSOR",
          config.input_capabilities().hardware_cursor ? "on" : "off", error) &&
      SetEnvironmentValue(
          "MOCKTAIL_CONTROLLER_DEADZONE",
          std::to_string(config.input_capabilities().controller_deadzone),
          error) &&
      SetEnvironmentValue("NIGHTCAP_SERVER_HISTORY",
                          std::to_string(config.server_history()), error) &&
      SetEnvironmentValue("NIGHTCAP_OPEN_GAME_DIRECTLY",
                          config.open_game_directly() ? "1" : "0", error) &&
      SetEnvironmentValue("MOCKTAIL_DESKTOP_PLAYABILITY",
                          config.desktop_playability() ? "1" : "0", error) &&
      SetEnvironmentValue("MOCKTAIL_FRAME_RATE_LIMIT",
                          FrameRateValue(config.frame_rate()), error) &&
      SetEnvironmentValue("MOCKTAIL_VR_FRAME_RATE_LIMIT",
                          FrameRateValue(config.vr_frame_rate()), error) &&
      SetEnvironmentValue("MOCKTAIL_VR_ANTI_ALIASING",
                          config.vr_anti_aliasing(), error) &&
      SetEnvironmentValue("MOCKTAIL_VR_SPATIAL_TOOLBAR",
                          config.vr_spatial_toolbar() ? "on" : "off", error) &&
      SetEnvironmentValue("MOCKTAIL_VSYNC", config.vsync_mode(), error) &&
      SetEnvironmentValue("MOCKTAIL_ETC2_BC_TRANSCODE",
                          config.texture_compression() ? "1" : "0", error) &&
      SetEnvironmentValue("MOCKTAIL_ETC2_ENCODE_BUDGET",
                          config.smooth_texture_loading() ? "1" : "0",
                          error) &&
      SetEnvironmentValue("MOCKTAIL_ASSET_OVERLAY",
                          config.asset_overlay() ? "1" : "0", error) &&
      SetEnvironmentValue("MOCKTAIL_TEXTURE_OVERRIDES",
                          config.texture_overrides() ? "1" : "0", error) &&
      SetEnvironmentValue("MOCKTAIL_PRESENT_MODE", config.present_mode(), error) &&
      SetEnvironmentValue(
          "MOCKTAIL_MULTITHREADED_RENDERING",
          config.performance().multithreaded_rendering ? "1" : "0", error) &&
      SetEnvironmentValue("MOCKTAIL_PHYSICS_WORKER_MODE",
                          std::string(PhysicsWorkerModeName(
                              config.performance().physics_worker_mode)),
                          error) &&
      SetEnvironmentValue("MOCKTAIL_MEMORY_LIMIT_MB",
                          std::to_string(config.performance().memory_limit_mb),
                          error) &&
      SetEnvironmentValue("MOCKTAIL_GAMEMODE",
                          GameModePolicyName(config.performance().game_mode),
                          error) &&
      SetEnvironmentValue("MOCKTAIL_AUDIO_OUTPUT_DEVICE",
                          config.audio_output_device(), error) &&
      SetEnvironmentValue("MOCKTAIL_AUDIO_INPUT_DEVICE",
                          config.audio_input_device(), error) &&
      SetEnvironmentValue("MOCKTAIL_USE_SYSTEM_PROXY",
                          config.use_system_proxy() ? "1" : "0", error) &&
      SetEnvironmentValue("MOCKTAIL_DISCORD_RPC_ENABLED",
                          config.discord_rpc().enabled ? "1" : "0", error) &&
      SetEnvironmentValue(
          "MOCKTAIL_DISCORD_RPC_SHOW_PLACE_NAME",
          config.discord_rpc().show_place_name ? "1" : "0", error) &&
      SetEnvironmentValue(
          "MOCKTAIL_DISCORD_RPC_SHOW_ELAPSED_TIME",
          config.discord_rpc().show_elapsed_time ? "1" : "0", error) &&
      SetEnvironmentValue("MOCKTAIL_DISCORD_RPC_JOIN_ENABLED",
                          config.discord_rpc().join_enabled ? "1" : "0",
                          error) &&
      SetEnvironmentValue(
          "MOCKTAIL_DISCORD_RPC_PUBLIC_SERVERS_ONLY",
          config.discord_rpc().public_servers_only ? "1" : "0", error) &&
      SetEnvironmentValue("MOCKTAIL_DISCORD_RPC_JOIN_BUTTON_LABEL",
                          config.discord_rpc().join_button_label, error) &&
      SetEnvironmentValue("MOCKTAIL_DISCORD_APPLICATION_ID",
                          config.discord_rpc().application_id, error) &&
      SetEnvironmentValue("MOCKTAIL_DISCORD_RPC_TEXT_BROWSING",
                          config.discord_rpc().text.browsing, error) &&
      SetEnvironmentValue("MOCKTAIL_DISCORD_RPC_TEXT_JOINING",
                          config.discord_rpc().text.joining, error) &&
      SetEnvironmentValue("MOCKTAIL_DISCORD_RPC_TEXT_PLAYING",
                          config.discord_rpc().text.playing, error) &&
      SetEnvironmentValue("MOCKTAIL_DISCORD_RPC_TEXT_STATE",
                          config.discord_rpc().text.state, error) &&
      SetEnvironmentValue("MOCKTAIL_DISCORD_RPC_TEXT_UNKNOWN_PLACE",
                          config.discord_rpc().text.unknown_place, error) &&
      SetEnvironmentValue("MOCKTAIL_DISCORD_RPC_TEXT_TITLE",
                          config.discord_rpc().text.title, error) &&
      SetEnvironmentValue("MOCKTAIL_DISCORD_RPC_IMAGE_LARGE",
                          config.discord_rpc().images.large, error) &&
      SetEnvironmentValue("MOCKTAIL_DISCORD_RPC_IMAGE_LARGE_TEXT",
                          config.discord_rpc().images.large_text, error) &&
      SetEnvironmentValue("MOCKTAIL_DISCORD_RPC_IMAGE_SMALL",
                          config.discord_rpc().images.small, error) &&
      SetEnvironmentValue("MOCKTAIL_DISCORD_RPC_IMAGE_SMALL_TEXT",
                          config.discord_rpc().images.small_text, error);
  if (!base_exported) {
    return false;
  }
  for (const auto& [name, value] : config.vr_options()) {
    if (!SetEnvironmentValue(name.c_str(), value, error)) {
      return false;
    }
  }
  if (config.mangohud() && !SetEnvironmentValue("MANGOHUD", "1", error)) {
    return false;
  }
  if (config.ca_bundle().has_value()) {
    if (!SetEnvironmentValue("MOCKTAIL_CA_BUNDLE",
                             config.ca_bundle()->string(), error)) {
      return false;
    }
  } else if (!UnsetEnvironmentValue("MOCKTAIL_CA_BUNDLE", error)) {
    return false;
  }
  if (config.roblox_http_user_agent().has_value() &&
      !SetEnvironmentValue("MOCKTAIL_USER_AGENT",
                           *config.roblox_http_user_agent(), error)) {
    return false;
  }
  if (!config.roblox_http_user_agent().has_value() &&
      !UnsetEnvironmentValue("MOCKTAIL_USER_AGENT", error)) {
    return false;
  }
  return base_exported && ExportNetworkProxyEnvironment(config, error);
}

bool ExportNetworkProxyEnvironment(const RuntimeConfig& config,
                                   std::string* error) {
  if (!config.network_proxy().has_value()) return true;
  const std::string proxy_url =
      BuildNetworkProxyUrl(*config.network_proxy(), true);
  const bool native_proxy = config.network_proxy()->scheme == "http" &&
                            config.network_proxy()->username.empty();
  return SetEnvironmentValue("MOCKTAIL_HTTP_PROXY_HOST",
                             config.network_proxy()->host, error) &&
         SetEnvironmentValue("MOCKTAIL_HTTP_PROXY_PORT",
                             std::to_string(config.network_proxy()->port),
                             error) &&
         SetEnvironmentValue("MOCKTAIL_HTTP_PROXY_SCHEME",
                             config.network_proxy()->scheme, error) &&
         SetEnvironmentValue("MOCKTAIL_HTTP_PROXY_USERNAME",
                             config.network_proxy()->username, error) &&
         SetEnvironmentValue("MOCKTAIL_HTTP_PROXY_PASSWORD",
                             config.network_proxy()->password, error) &&
         SetEnvironmentValue("http_proxy", proxy_url, error) &&
         SetEnvironmentValue("https_proxy", proxy_url, error) &&
         SetEnvironmentValue("all_proxy", proxy_url, error) &&
         SetEnvironmentValue("no_proxy", "", error) &&
         SetEnvironmentValue("NO_PROXY", "", error) &&
         SetEnvironmentValue("MOCKTAIL_NATIVE_SET_HTTP_CLIENT_PROXY",
                             native_proxy ? "1" : "0", error);
}

}  // namespace runtime
}  // namespace mocktail
