// Modified by vii from komaruworld/mocktail. See README "About this fork".
#ifndef MOCKTAIL_RUNTIME_RUNTIME_CONFIG_H_
#define MOCKTAIL_RUNTIME_RUNTIME_CONFIG_H_

#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "overlay/input/feed.h"
#include "overlay/input/style.h"
#include "runtime/device_profile.h"
#include "runtime/environment.h"
#include "runtime/frame_rate_policy.h"
#include "runtime/performance_policy.h"
#include "runtime/server_history.h"

namespace mocktail {
namespace runtime {

// VR is opt-in in every build (--vr or vr.enabled: true). A VR-capable build
// must not try to reach an OpenXR runtime on a normal desktop launch.
inline constexpr bool kDefaultVrEnabled = false;

// vr.mode: on and off force VR or the desktop. auto starts in VR only when
// SteamVR is running with a headset, which main() checks before launch.
enum class VrMode { kOff, kOn, kAuto };

enum class GraphicsBackend {
  kAuto,
  kSystem,
  kVulkan,
  kAngleVulkan,
  kAngleSwiftShader,
  kUnknown,
};

struct WindowConfig {
  int width = 1280;
  int height = 720;
  std::string title = "Roblox";
  // GNOME desktop dimensions are logical units; keep the render surface at
  // that size unless the user explicitly requests high-density rendering.
  bool high_dpi = false;
  bool high_dpi_valid = true;
};

struct InputCapabilityConfig {
  bool touch_enabled = false;
  bool mouse_enabled = true;
  bool keyboard_enabled = true;
  // Mouse look deltas keep their host units instead of being scaled into guest
  // surface units. The two differ only when the desktop display scale and the
  // window's pixel density disagree, as under fractional scaling.
  bool raw_mouse = false;
  bool anti_afk = false;
  // Show the desktop theme's arrow, hand and text cursors in place of the
  // stock ones Roblox draws.
  bool system_cursor = false;
  // Have the desktop draw the cursor pictures Roblox would draw into the
  // game, a game's own included. The mouse-lock cursor stays Roblox's.
  bool hardware_cursor = false;
  int controller_deadzone = 5;
};

inline constexpr int kMaximumControllerDeadzone = 50;
std::optional<int> ParseControllerDeadzone(std::string_view value);

enum class OverlayPosition {
  kTopCenter,
  kTopRight,
  kBottomLeft,
  kBottomCenter,
  kBottomRight,
};

inline constexpr int kMaximumOverlayLocationOffset = 200;

// Ranges config.yaml accepts for the numeric vr.* keys.
inline constexpr double kMinimumVrRenderScale = 0.25;
inline constexpr double kMaximumVrRenderScale = 2.0;
inline constexpr double kMinimumVrWorldScale = 0.1;
inline constexpr double kMaximumVrWorldScale = 10.0;
inline constexpr double kMaximumVrHandPitchOffset = 90.0;

// Variables the VR code reads itself. vr.* keys in config.yaml set them.
inline constexpr std::string_view kVrOptionVariables[] = {
    "MOCKTAIL_VR_RUNTIME",          "MOCKTAIL_VR_SRGB",
    "MOCKTAIL_VR_RENDER_SCALE",     "MOCKTAIL_VR_DESKTOP_MIRROR",
    "MOCKTAIL_VR_KEYBOARD",         "MOCKTAIL_VR_WORLD_SCALE",
    "MOCKTAIL_VR_HAND_POSE_SOURCE", "MOCKTAIL_VR_HAND_PITCH_OFFSET",
    "XR_RUNTIME_JSON",
};

struct OverlayConfig {
  bool location = false;
  bool location_flag = false;
  int location_offset = 12;
  bool fps = false;
  bool ping = false;
  OverlayPosition position = OverlayPosition::kBottomLeft;
  int update_interval_ms = 500;
  bool keys = false;
  nightcap::overlay::KeyStyle keys_style =
      nightcap::overlay::KeyStyle::kKeycaps;
  nightcap::overlay::KeyPreset keys_preset =
      nightcap::overlay::KeyPreset::kAction;
  nightcap::overlay::MouseParts keys_mouse =
      nightcap::overlay::MouseParts::kMovement;
  nightcap::overlay::Device keys_device = nightcap::overlay::Device::kAuto;
  nightcap::overlay::Controller keys_controller =
      nightcap::overlay::Controller::kAuto;
  int edit_key = 65;  // F8, as runtime/bindable_keys.h numbers it; 0 is none
  bool valid = true;
};

// The value a choice in config.yaml stands for.
template <typename Value>
struct ConfigName {
  Value value;
  std::string_view name;
};

inline constexpr ConfigName<int> kOverlayUpdateIntervals[] = {
    {250, "250"}, {500, "500"}, {1000, "1000"}, {2000, "2000"}, {4000, "4000"}};
inline constexpr ConfigName<nightcap::overlay::KeyStyle> kOverlayKeyStyles[] = {
    {nightcap::overlay::KeyStyle::kKeycaps, "keycaps"},
    {nightcap::overlay::KeyStyle::kOutline, "outline"},
    {nightcap::overlay::KeyStyle::kPill, "pill"}};
inline constexpr ConfigName<nightcap::overlay::KeyPreset> kOverlayKeyPresets[] =
    {{nightcap::overlay::KeyPreset::kMovement, "movement"},
     {nightcap::overlay::KeyPreset::kAction, "action"},
     {nightcap::overlay::KeyPreset::kFull, "full"}};
inline constexpr ConfigName<nightcap::overlay::MouseParts> kOverlayKeyMouse[] =
    {{nightcap::overlay::MouseParts::kOff, "off"},
     {nightcap::overlay::MouseParts::kClicks, "clicks"},
     {nightcap::overlay::MouseParts::kMovement, "movement"}};

inline constexpr ConfigName<nightcap::overlay::Device> kOverlayKeyDevices[] = {
    {nightcap::overlay::Device::kAuto, "auto"},
    {nightcap::overlay::Device::kKeys, "keys"},
    {nightcap::overlay::Device::kController, "controller"}};
inline constexpr ConfigName<nightcap::overlay::Controller>
    kOverlayKeyControllers[] = {
        {nightcap::overlay::Controller::kAuto, "auto"},
        {nightcap::overlay::Controller::kXbox, "xbox"},
        {nightcap::overlay::Controller::kPlayStation, "playstation"}};

template <typename Value, std::size_t kCount>
std::optional<Value> ValueNamed(const ConfigName<Value> (&names)[kCount],
                                std::string_view name) {
  for (const ConfigName<Value>& candidate : names) {
    if (candidate.name == name) return candidate.value;
  }
  return std::nullopt;
}

template <typename Value, std::size_t kCount>
std::string_view NameFor(const ConfigName<Value> (&names)[kCount],
                         Value value) {
  for (const ConfigName<Value>& candidate : names) {
    if (candidate.value == value) return candidate.name;
  }
  return {};
}

// "off" is 0.
std::optional<int> ParseOverlayEditKey(std::string_view name);
std::string_view OverlayEditKeyName(int key);

std::optional<int> ParseOverlayLocationOffset(std::string_view value);

std::optional<OverlayPosition> ParseOverlayPosition(std::string_view name);
std::string_view OverlayPositionName(OverlayPosition position);

struct NetworkProxyConfig {
  std::string scheme = "http";
  std::string host;
  int port = 0;
  std::string username;
  std::string password;
};

// Text and image fields expand {place_name}, {place_icon}, and
// {creator_name}. A field that expands an empty placeholder, or renders
// empty, is left out of the activity.
struct DiscordRpcTextConfig {
  std::string title = "Roblox";
  std::string browsing = "Browsing experiences";
  std::string joining = "Joining an experience";
  std::string playing = "Playing {place_name}";
  std::string state = "by {creator_name}";
  std::string unknown_place = "Unknown experience";
};

// Images are an https URL or a Discord application asset key. Discord shows
// the small image only next to a large one.
struct DiscordRpcImagesConfig {
  std::string large = "{place_icon}";
  std::string large_text = "{place_name}";
  std::string small = "roblox_small";
  std::string small_text = "Roblox";
};

// Roblox's own Discord application. It has none of Nightcap's asset keys.
inline constexpr std::string_view kRobloxDiscordApplicationId =
    "363445589247131668";

struct DiscordRpcConfig {
  bool enabled = true;
  bool show_place_name = true;
  bool show_elapsed_time = true;
  bool join_enabled = true;
  bool public_servers_only = true;
  std::string join_button_label = "Join Server";
  std::string application_id;
  DiscordRpcTextConfig text;
  DiscordRpcImagesConfig images;
};

std::optional<NetworkProxyConfig> ParseNetworkProxyConfig(
    std::string_view host, std::string_view port,
    std::string_view scheme = "http", std::string_view username = {},
    std::string_view password = {});
std::optional<NetworkProxyConfig> ReadNetworkProxy(const Environment& environment);
std::string BuildNetworkProxyUrl(const NetworkProxyConfig& proxy,
                                 bool include_credentials = false);

// Immutable, supported runtime options. Advanced MOCKTAIL_PATCH_* controls
// intentionally do not belong here; they remain isolated in the legacy path.
class RuntimeConfig {
 public:
  static RuntimeConfig FromEnvironment(const Environment& environment);

  bool headless() const { return headless_; }
  bool vr_enabled() const { return vr_enabled_; }
  // MOCKTAIL_VR_ENABLED (--vr, --no-vr) wins over MOCKTAIL_VR_MODE.
  VrMode vr_mode() const { return vr_mode_; }
  bool vr_valid() const { return vr_valid_; }
  // Servers kept in servers.json; 0 keeps none.
  int server_history() const { return server_history_; }
  // Skips the launcher and starts the game.
  bool open_game_directly() const { return open_game_directly_; }
  bool close_on_leave() const { return close_on_leave_; }
  // The launcher's "After pressing Play" is "Minimize to tray".
  bool minimizes_after_play() const { return minimizes_after_play_; }
  bool use_libsecret() const { return use_libsecret_; }
  const std::filesystem::path& roblox_library_path() const {
    return roblox_library_path_;
  }
  GraphicsBackend graphics_backend() const { return graphics_backend_; }
  const std::string& graphics_backend_name() const {
    return graphics_backend_name_;
  }
  void UseGraphicsBackend(std::string name) {
    graphics_backend_ = ParseGraphicsBackend(name);
    graphics_backend_name_ = std::move(name);
  }
  const WindowConfig& window() const { return window_; }
  const std::string& theme_mode() const { return theme_mode_; }
  bool theme_mode_valid() const {
    return theme_mode_ == "roblox" || theme_mode_ == "system" ||
           theme_mode_ == "light" || theme_mode_ == "dark";
  }
  const InputCapabilityConfig& input_capabilities() const {
    return input_capabilities_;
  }
  const DeviceProfile& device_profile() const { return device_profile_; }
  bool device_profile_valid() const { return device_profile_valid_; }
  bool desktop_playability() const {
    return device_profile_.device_class == DeviceClass::kPc;
  }
  const std::optional<std::string>& roblox_http_user_agent() const {
    return roblox_http_user_agent_;
  }
  const FrameRatePolicy& frame_rate() const { return frame_rate_; }
  // Replaces frame_rate() while VR is enabled. Defaults to unlimited so the
  // OpenXR runtime's xrWaitFrame paces Roblox at the headset refresh rate.
  const FrameRatePolicy& vr_frame_rate() const { return vr_frame_rate_; }
  // vr.anti_aliasing: fxaa, smaa or off. The VR backend reads it from the
  // exported MOCKTAIL_VR_ANTI_ALIASING.
  const std::string& vr_anti_aliasing() const { return vr_anti_aliasing_; }
  // vr.spatial_toolbar: use Quest's floating in-game toolbar in VR.
  bool vr_spatial_toolbar() const { return vr_spatial_toolbar_; }
  const std::vector<std::pair<std::string, std::string>>& vr_options() const {
    return vr_options_;
  }
  const FrameRatePolicy& active_frame_rate() const {
    return vr_enabled_ ? vr_frame_rate_ : frame_rate_;
  }
  const std::string& vsync_mode() const { return vsync_mode_; }
  // Keep ETC2/EAC textures compressed as BC7/BC4/BC5 on the GPU.
  bool texture_compression() const { return texture_compression_; }
  // Budget BC encodes, switching to the fast encoder when it runs dry.
  bool smooth_texture_loading() const { return smooth_texture_loading_; }
  // Off, the asset_overlay folder is ignored.
  bool asset_overlay() const { return asset_overlay_; }
  bool texture_overrides() const { return texture_overrides_; }
  const std::string& present_mode() const { return present_mode_; }
  static bool IsValidPresentMode(std::string_view mode) {
    return mode == "auto" || mode == "fifo" || mode == "mailbox" ||
           mode == "immediate";
  }
  const PerformancePolicy& performance() const { return performance_; }
  bool mangohud() const { return mangohud_; }
  const std::string& launch_wrapper() const { return launch_wrapper_; }
  const std::string& launch_environment() const { return launch_environment_; }
  const std::string& audio_output_device() const {
    return audio_output_device_;
  }
  bool audio_output_device_valid() const { return audio_output_device_valid_; }
  const std::string& audio_input_device() const { return audio_input_device_; }
  bool audio_input_device_valid() const { return audio_input_device_valid_; }
  bool microphone_enabled() const { return audio_input_device_ != "disabled"; }
  const std::optional<NetworkProxyConfig>& network_proxy() const {
    return network_proxy_;
  }
  const std::optional<std::filesystem::path>& ca_bundle() const {
    return ca_bundle_;
  }
  bool ca_bundle_valid() const { return ca_bundle_valid_; }
  bool use_system_proxy() const { return use_system_proxy_; }
  const DiscordRpcConfig& discord_rpc() const { return discord_rpc_; }
  bool discord_rpc_valid() const { return discord_rpc_valid_; }
  const OverlayConfig& overlay() const { return overlay_; }

  // These legacy opt-ins create workers that do not own their VM/JNI state.
  // Empty and "0" values are disabled; every other non-empty value is unsafe.
  bool has_unsafe_detached_thread_overrides() const {
    return !unsafe_detached_thread_overrides_.empty();
  }
  const std::vector<std::string>& unsafe_detached_thread_overrides() const {
    return unsafe_detached_thread_overrides_;
  }

  static GraphicsBackend ParseGraphicsBackend(std::string_view name);

 private:
  bool headless_ = false;
  bool vr_enabled_ = kDefaultVrEnabled;
  VrMode vr_mode_ = kDefaultVrEnabled ? VrMode::kOn : VrMode::kOff;
  bool vr_valid_ = true;
  int server_history_ = nightcap::session::kServerHistoryDefault;
  bool open_game_directly_ = false;
  bool close_on_leave_ = false;
  bool minimizes_after_play_ = false;
  bool use_libsecret_ = false;
  std::filesystem::path roblox_library_path_ = "rbx_bin/libroblox.so";
  GraphicsBackend graphics_backend_ = GraphicsBackend::kVulkan;
  std::string graphics_backend_name_ = "direct-vulkan";
  WindowConfig window_;
  std::string theme_mode_ = "roblox";
  InputCapabilityConfig input_capabilities_;
  DeviceProfile device_profile_ = *FindDeviceProfile(kDefaultDeviceProfileName);
  bool device_profile_valid_ = true;
  std::optional<std::string> roblox_http_user_agent_;
  FrameRatePolicy frame_rate_;
  FrameRatePolicy vr_frame_rate_{FrameRateLimitMode::kUnlimited, 0};
  std::string vr_anti_aliasing_ = "fxaa";
  bool vr_spatial_toolbar_ = true;
  std::vector<std::pair<std::string, std::string>> vr_options_;
  std::string vsync_mode_ = "auto";
  bool texture_compression_ = true;
  bool smooth_texture_loading_ = true;
  bool asset_overlay_ = true;
  bool texture_overrides_ = true;
  std::string present_mode_ = "auto";
  PerformancePolicy performance_;
  bool mangohud_ = false;
  std::string launch_wrapper_;
  std::string launch_environment_;
  std::string audio_output_device_ = "default";
  bool audio_output_device_valid_ = true;
  std::string audio_input_device_ = "default";
  bool audio_input_device_valid_ = true;
  bool use_system_proxy_ = false;
  std::optional<NetworkProxyConfig> network_proxy_;
  std::optional<std::filesystem::path> ca_bundle_;
  bool ca_bundle_valid_ = true;
  OverlayConfig overlay_;
  DiscordRpcConfig discord_rpc_;
  bool discord_rpc_valid_ = true;
  std::vector<std::string> unsafe_detached_thread_overrides_;
};

}  // namespace runtime
}  // namespace mocktail

#endif  // MOCKTAIL_RUNTIME_RUNTIME_CONFIG_H_
