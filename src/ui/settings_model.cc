#include "ui/settings_model.h"

#define JSON_NOEXCEPTION 1
#include <algorithm>
#include <charconv>
#include <cmath>
#include <nlohmann/json.hpp>
#include <optional>
#include <set>
#include <system_error>

#include "mocktail/graphics/present_mode_resolve.h"
#include "runtime/device_profile.h"
#include "runtime/frame_rate_policy.h"
#include "runtime/runtime_config.h"
#include "runtime/runtime_config_bootstrap.h"
#include "runtime/runtime_config_editor.h"
#include "runtime/runtime_config_store.h"
#include "services/client_settings_service.h"

namespace mocktail {
namespace ui {
namespace {

Setting Live(Setting setting) {
  setting.live = true;
  return setting;
}

// Followed by LiveConfigReloader. The mic row is not: turning it on or off
// still takes a restart.
std::vector<SettingsPage> MarkLive(std::vector<SettingsPage> pages) {
  constexpr std::string_view kDiscord = "integrations.discord_rpc.";
  for (SettingsPage& page : pages) {
    for (SettingsGroup& group : page.groups) {
      for (Setting& setting : group.settings) {
        const std::string_view key = setting.key;
        const bool presence = key.substr(0, kDiscord.size()) == kDiscord &&
                              key != "integrations.discord_rpc.enabled";
        if (presence || key == "window.title" || key == "input.raw_mouse" ||
            key == "input.anti_afk" || key == "input.controller_deadzone" ||
            key == "performance.memory_limit_mb" ||
            key == "audio.output_device") {
          setting.live = true;
        }
        setting.applies_here = key == "launcher.home_background" ||
                               key == "launcher.home_background_image" ||
                               key == "launcher.window_opacity" ||
                               key == "launcher.after_play" ||
                               key == "launcher.reopen_after_game" ||
                               key == "vr.play_button";
      }
    }
  }
  return pages;
}

Setting ConfirmOff(Setting setting, std::string_view title,
                   std::string_view body) {
  setting.confirm_off_title = title;
  setting.confirm_off_body = body;
  return setting;
}

// The touch switch. The file holds it inside the device block, which the
// loader does not let input.touch_enabled be combined with.
constexpr std::string_view kTouchKey = "device.touch";
// Where a file with no device key holds it.
constexpr std::string_view kTouchKeyWithoutDevice = "input.touch_enabled";
constexpr std::string_view kMouseKey = "device.mouse";
constexpr std::string_view kKeyboardKey = "device.keyboard";
constexpr std::string_view kDeviceKey = "device";
constexpr std::string_view kDeviceTypeKey = "device.type";
// The older way to pick a PC or a phone. The loader refuses it beside a
// device.
constexpr std::string_view kPlayabilityKey =
    "compatibility.desktop_playability";
constexpr std::string_view kVrModeKey = "vr.mode";
constexpr std::string_view kVrEnabledKey = "vr.enabled";
constexpr std::string_view kProxyKey = "network.proxy";
constexpr std::string_view kProxyHostKey = "network.proxy_host";
constexpr std::string_view kProxyPortKey = "network.proxy_port";
constexpr std::string_view kProxySchemeKey = "network.proxy_scheme";
constexpr std::string_view kProxyUsernameKey = "network.proxy_username";
constexpr std::string_view kProxyPasswordKey = "network.proxy_password";

runtime::RuntimeConfigValue Get(std::string_view text, std::string_view key) {
  return runtime::GetRuntimeConfigValue(text, key);
}

using ValueCache =
    std::map<std::string, runtime::RuntimeConfigValue, std::less<>>;

class Reader {
 public:
  explicit Reader(std::string_view text, ValueCache* cache = nullptr)
      : text_(text), cache_(cache != nullptr ? cache : &own_) {}
  Reader(const Reader&) = delete;
  Reader& operator=(const Reader&) = delete;

  const runtime::RuntimeConfigValue& Get(std::string_view key) const {
    auto found = cache_->find(key);
    if (found == cache_->end()) {
      found = cache_
                  ->emplace(std::string(key),
                            runtime::GetRuntimeConfigValue(text_, key))
                  .first;
    }
    return found->second;
  }

 private:
  std::string_view text_;
  mutable ValueCache own_;
  ValueCache* cache_;
};

// The preset the file picks, as the file spells it. Empty when it picks none.
std::string DevicePreset(const Reader& file) {
  for (const std::string_view key : {kDeviceKey, kDeviceTypeKey}) {
    if (const runtime::RuntimeConfigValue& device = file.Get(key);
        device.found) {
      return device.value;
    }
  }
  if (const runtime::RuntimeConfigValue& playability =
          file.Get(kPlayabilityKey);
      playability.found) {
    const bool desktop = playability.value != "0" &&
                         playability.value != "off" &&
                         playability.value != "false";
    return desktop ? "pc-windows-11" : "mobile-pixel-7";
  }
  return {};
}

bool HasYamlContent(std::string_view text) {
  std::size_t start = 0;
  while (start < text.size()) {
    const std::size_t end = std::min(text.find('\n', start), text.size());
    const std::size_t first = text.find_first_not_of(" \t\r", start);
    if (first < end && text[first] != '#') {
      return true;
    }
    start = end + 1;
  }
  return false;
}

// Keys cannot be added next to the `{}` that Save writes into an empty file.
std::string WithoutEmptyMapping(std::string_view text) {
  std::string kept;
  bool dropped = false;
  std::size_t start = 0;
  while (start < text.size()) {
    const std::size_t end = std::min(text.find('\n', start), text.size());
    std::string_view line = text.substr(start, end - start);
    const std::size_t first = line.find_first_not_of(" \t\r");
    const std::size_t last = line.find_last_not_of(" \t\r");
    if (first == std::string_view::npos || line[first] == '#') {
      kept.append(text.substr(start, std::min(end + 1, text.size()) - start));
    } else if (!dropped && line.substr(first, last - first + 1) == "{}") {
      dropped = true;
    } else {
      return std::string(text);
    }
    start = end + 1;
  }
  return kept;
}

// What the file's device turns on for the input `key`.
bool PresetInput(const Reader& file, std::string_view key) {
  const std::string preset = DevicePreset(file);
  const runtime::DeviceProfile* profile = runtime::FindDeviceProfile(
      preset.empty() ? runtime::kDefaultDeviceProfileName
                     : std::string_view(preset));
  if (profile == nullptr) {
    return false;
  }
  return key == kTouchKey   ? profile->touch_enabled
         : key == kMouseKey ? profile->mouse_enabled
                            : profile->keyboard_enabled;
}

bool DeviceInput(const Reader& file, std::string_view key) {
  if (const runtime::RuntimeConfigValue& value = file.Get(key); value.found) {
    return value.value == "true";
  }
  if (key == kTouchKey) {
    if (const runtime::RuntimeConfigValue& value =
            file.Get(kTouchKeyWithoutDevice);
        value.found) {
      return value.value == "true";
    }
  }
  return PresetInput(file, key);
}

// Runs `step` on the text of `edit`, unless `edit` already failed.
template <typename Step>
runtime::RuntimeConfigEdit Then(runtime::RuntimeConfigEdit edit, Step step) {
  return edit ? step(edit.text) : edit;
}

runtime::RuntimeConfigEdit Unchanged(std::string_view text) {
  return {std::string(text), {}};
}

runtime::RuntimeConfigEdit UnsetIfSet(std::string_view text,
                                      std::string_view key) {
  return Get(text, key).found ? runtime::UnsetRuntimeConfigValue(text, key)
                              : Unchanged(text);
}

// `text` with the device in block form: a type, the touch switch moved in
// from input.touch_enabled, and no desktop_playability.
runtime::RuntimeConfigEdit ToDeviceBlock(std::string_view text) {
  if (Get(text, kDeviceTypeKey).found) {
    return Unchanged(text);
  }
  const std::string preset = DevicePreset(Reader(text));
  const runtime::RuntimeConfigValue touch = Get(text, kTouchKeyWithoutDevice);
  runtime::RuntimeConfigEdit edit = runtime::SetRuntimeConfigString(
      text, kDeviceTypeKey,
      preset.empty() ? runtime::kDefaultDeviceProfileName
                     : std::string_view(preset));
  if (touch.found) {
    edit = Then(std::move(edit), [&touch](std::string_view moved) {
      return Then(runtime::SetRuntimeConfigString(moved, kTouchKey, touch.value),
                  [](std::string_view current) {
                    return runtime::UnsetRuntimeConfigValue(
                        current, kTouchKeyWithoutDevice);
                  });
    });
  }
  return Then(std::move(edit), [](std::string_view current) {
    return UnsetIfSet(current, kPlayabilityKey);
  });
}

// A new preset brings its own touch, mouse and keyboard, so the switches set
// for the old one are dropped.
runtime::RuntimeConfigEdit SetDevicePreset(std::string_view text,
                                           std::string_view value) {
  const std::string_view key =
      Get(text, kDeviceTypeKey).found ? kDeviceTypeKey : kDeviceKey;
  runtime::RuntimeConfigEdit edit = Unchanged(text);
  for (const std::string_view dropped :
       {kPlayabilityKey, kTouchKeyWithoutDevice, kTouchKey, kMouseKey,
        kKeyboardKey}) {
    edit = Then(std::move(edit), [dropped](std::string_view current) {
      return UnsetIfSet(current, dropped);
    });
  }
  return Then(std::move(edit), [key, value](std::string_view current) {
    return runtime::SetRuntimeConfigString(current, key, value);
  });
}

std::string VrMode(const Reader& file) {
  if (const runtime::RuntimeConfigValue& mode = file.Get(kVrModeKey);
      mode.found) {
    return mode.value;
  }
  if (const runtime::RuntimeConfigValue& enabled = file.Get(kVrEnabledKey);
      enabled.found) {
    return enabled.value == "true" ? "on" : "off";
  }
  return {};
}

runtime::RuntimeConfigEdit SetVrMode(std::string_view text,
                                     std::string_view value) {
  return Then(UnsetIfSet(text, kVrEnabledKey),
              [value](std::string_view current) {
                return value.empty()
                           ? UnsetIfSet(current, kVrModeKey)
                           : runtime::SetRuntimeConfigString(
                                 current, kVrModeKey, value);
              });
}

std::string ProxyValue(const Reader& file) {
  const runtime::RuntimeConfigValue& host = file.Get(kProxyHostKey);
  const runtime::RuntimeConfigValue& port = file.Get(kProxyPortKey);
  return host.found && port.found ? host.value + ":" + port.value
                                  : std::string();
}

// `text` with the fixed proxy set from "host:port", or unset when empty.
runtime::RuntimeConfigEdit SetProxy(std::string_view text,
                                    std::string_view value) {
  if (value.empty()) {
    runtime::RuntimeConfigEdit edit = Unchanged(text);
    for (const std::string_view dropped :
         {kProxyHostKey, kProxyPortKey, kProxySchemeKey, kProxyUsernameKey,
          kProxyPasswordKey}) {
      edit = Then(std::move(edit), [dropped](std::string_view current) {
        return UnsetIfSet(current, dropped);
      });
    }
    return edit;
  }
  const std::size_t colon = value.rfind(':');
  if (colon == std::string_view::npos || colon == 0 ||
      colon + 1 == value.size()) {
    return {{}, "Write the proxy as host:port, like 127.0.0.1:8080"};
  }
  return Then(runtime::SetRuntimeConfigString(text, kProxyHostKey,
                                              value.substr(0, colon)),
              [value, colon](std::string_view current) {
                return runtime::SetRuntimeConfigString(
                    current, kProxyPortKey, value.substr(colon + 1));
              });
}

runtime::RuntimeConfigEdit SetProxyLogin(std::string_view text,
                                         std::string_view username) {
  if (username.empty()) {
    return Then(UnsetIfSet(text, kProxyUsernameKey),
                [](std::string_view current) {
                  return UnsetIfSet(current, kProxyPasswordKey);
                });
  }
  return Then(runtime::SetRuntimeConfigString(text, kProxyUsernameKey,
                                              username),
              [](std::string_view current) {
                return Get(current, kProxyPasswordKey).found
                           ? Unchanged(current)
                           : runtime::SetRuntimeConfigString(
                                 current, kProxyPasswordKey, "");
              });
}

bool IsDeviceDetail(std::string_view key) {
  return key.substr(0, 7) == "device." && key != kDeviceTypeKey &&
         key != kTouchKey;
}

// `text` with touch input set to `value`, which is "true" or "false".
runtime::RuntimeConfigEdit SetTouchInput(std::string_view text,
                                         std::string_view value) {
  // A device given as one name has no place for the switch. It becomes the
  // block form of the same device.
  if (Get(text, kDeviceKey).found || Get(text, kDeviceTypeKey).found) {
    return Then(ToDeviceBlock(text), [value](std::string_view block) {
      return runtime::SetRuntimeConfigString(block, kTouchKey, value);
    });
  }
  return runtime::SetRuntimeConfigString(text, kTouchKeyWithoutDevice, value);
}

// Accepts every value, and records where the parser gave up and the first
// name the outermost object lists twice.
class JsonSyntaxProbe final : public nlohmann::json_sax<nlohmann::json> {
 public:
  bool null() override { return true; }
  bool boolean(bool) override { return true; }
  bool number_integer(number_integer_t) override { return true; }
  bool number_unsigned(number_unsigned_t) override { return true; }
  bool number_float(number_float_t, const string_t&) override { return true; }
  bool string(string_t&) override { return true; }
  bool binary(binary_t&) override { return true; }
  bool start_object(std::size_t) override { return Enter(); }
  bool key(string_t& name) override {
    if (depth_ == 1 && !names_.insert(name).second && !repeated.has_value()) {
      repeated = name;
    }
    return true;
  }
  bool end_object() override { return Leave(); }
  bool start_array(std::size_t) override { return Enter(); }
  bool end_array() override { return Leave(); }
  bool parse_error(std::size_t position, const std::string&,
                   const nlohmann::detail::exception&) override {
    failed = true;
    fault = position;
    return false;
  }

  bool failed = false;
  // How many bytes the parser had read when it gave up.
  std::size_t fault = 0;
  std::optional<std::string> repeated;

 private:
  bool Enter() {
    ++depth_;
    return true;
  }
  bool Leave() {
    --depth_;
    return true;
  }

  // How many objects and arrays the parser is inside.
  std::size_t depth_ = 0;
  std::set<std::string> names_;
};

JsonSyntaxProbe ProbeJson(std::string_view text) {
  JsonSyntaxProbe probe;
  nlohmann::json::sax_parse(text, &probe, nlohmann::json::input_format_t::json,
                            true, true);
  return probe;
}

TextPosition FaultPosition(const JsonSyntaxProbe& probe,
                           std::string_view text) {
  // The fault is the last byte read.
  const std::size_t end =
      probe.fault == 0 ? 0 : std::min(probe.fault - 1, text.size());
  TextPosition position;
  for (std::size_t index = 0; index < end; ++index) {
    const char character = text[index];
    // A carriage return ends a line by itself, as it does in the editor,
    // unless a line feed follows and ends it.
    const bool lone_return =
        character == '\r' &&
        (index + 1 == text.size() || text[index + 1] != '\n');
    if (character == '\n' || lone_return) {
      ++position.line;
      position.column = 1;
    } else if ((static_cast<unsigned char>(character) & 0xC0) != 0x80) {
      // Only the first byte of a character counts.
      ++position.column;
    }
  }
  return position;
}

std::string FaultMessage(const TextPosition& position) {
  return "Not valid JSON at line " + std::to_string(position.line) +
         ", column " + std::to_string(position.column);
}

std::string Quoted(std::string_view name) {
  return "\"" + std::string(name) + "\"";
}

}  // namespace

std::string FFlagsContentError(std::string_view text) {
  const JsonSyntaxProbe probe = ProbeJson(text);
  if (probe.failed) {
    return FaultMessage(FaultPosition(probe, text));
  }
  const nlohmann::json values =
      nlohmann::json::parse(text, nullptr, false, true);
  if (!values.is_object()) {
    return "fflags.json must be one JSON object, like "
           "{ \"FFlagName\": \"True\" }";
  }
  if (probe.repeated.has_value()) {
    return Quoted(*probe.repeated) + " is listed twice";
  }
  for (const auto& [name, value] : values.items()) {
    if (name.empty()) {
      return "A flag has an empty name";
    }
    if (!value.is_string() && !value.is_boolean() &&
        !value.is_number_integer()) {
      return Quoted(name) +
             ": the value must be text, true or false, or a whole number";
    }
  }
  return {};
}

namespace {

// Whether `text` is UTF-8 with no NUL byte, which a text view needs.
bool IsUtf8Text(std::string_view text) {
  std::size_t index = 0;
  while (index < text.size()) {
    const unsigned char lead = static_cast<unsigned char>(text[index]);
    if (lead == 0) {
      return false;
    }
    if (lead < 0x80) {
      ++index;
      continue;
    }
    std::size_t length = 0;
    char32_t point = 0;
    // The smallest value this length may encode.
    char32_t least = 0;
    if ((lead & 0xE0) == 0xC0) {
      length = 2;
      point = lead & 0x1F;
      least = 0x80;
    } else if ((lead & 0xF0) == 0xE0) {
      length = 3;
      point = lead & 0x0F;
      least = 0x800;
    } else if ((lead & 0xF8) == 0xF0) {
      length = 4;
      point = lead & 0x07;
      least = 0x10000;
    } else {
      return false;
    }
    if (text.size() - index < length) {
      return false;
    }
    for (std::size_t offset = 1; offset < length; ++offset) {
      const unsigned char next =
          static_cast<unsigned char>(text[index + offset]);
      if ((next & 0xC0) != 0x80) {
        return false;
      }
      point = (point << 6) | (next & 0x3F);
    }
    if (point < least || point > 0x10FFFF ||
        (point >= 0xD800 && point <= 0xDFFF)) {
      return false;
    }
    index += length;
  }
  return true;
}

}  // namespace

const std::vector<SettingsPage>& SettingsPages() {
  static std::vector<SettingsPage> built = {
      {"game",
       "Game",
       "nightcap-game-symbolic",
       "Display & input",
       {
           {"Window",
            {
                {"window.width",
                 "Width",
                 "Starting width, in desktop units.",
                 SettingKind::kNumber,
                 {},
                 "1280",
                 {},
                 1,
                 16384,
                 1},
                {"window.height",
                 "Height",
                 "Starting height, in desktop units.",
                 SettingKind::kNumber,
                 {},
                 "720",
                 {},
                 1,
                 16384,
                 1},
                {"window.title",
                 "Title",
                 "",
                 SettingKind::kText,
                 {},
                 "Roblox",
                 {}},
                {"window.high_dpi",
                 "High-DPI rendering",
                 "Render at the display's full pixel density. Sharper, but "
                 "slower.",
                 SettingKind::kToggle,
                 {},
                 "false",
                 {}},
            }},
           {"Roblox menus",
            {
                {"appearance.theme",
                 "Theme",
                 "Roblox account uses the theme saved on your account.",
                 SettingKind::kChoice,
                 {
                     {"roblox", "Roblox account"},
                     {"system", "Follow system"},
                     {"light", "Light"},
                     {"dark", "Dark"},
                 },
                 "roblox",
                 {}},
            }},
           {"Leaving a game",
            {
                {"window.close_on_leave",
                 "Close Nightcap",
                 "Instead of going back to the Roblox home screen. Switching "
                 "games does not count.",
                 SettingKind::kToggle,
                 {},
                 "false",
                 {}},
            }},
       }},
      {"overlays",
       "Overlays",
       "nightcap-layers-symbolic",
       "Display & input",
       {
           {"Edit in game",
            {
                Live({"overlay.edit_key",
                      "Edit key",
                      "Press it in game to move, resize and switch the "
                      "overlays. They stay where you put them.",
                      SettingKind::kKey,
                      {},
                      "f8",
                      {}}),
            }},
           {"Ping and FPS",
            {
                Live({"overlay.fps",
                      "Frame rate",
                      "",
                      SettingKind::kToggle,
                      {},
                      "false",
                      {}}),
                Live({"overlay.ping",
                      "Ping",
                      "",
                      SettingKind::kToggle,
                      {},
                      "false",
                      {}}),
                Live({"overlay.position",
                      "Position",
                      "Choosing another one puts it back if you dragged it.",
                      SettingKind::kChoice,
                      {
                          {"top_center", "Top center"},
                          {"top_right", "Top right"},
                          {"bottom_left", "Bottom left"},
                          {"bottom_center", "Bottom center"},
                          {"bottom_right", "Bottom right"},
                      },
                      "bottom_left",
                      {}}),
                Live({"overlay.update_interval_ms",
                      "Update every",
                      "How often the frame rate and ping change.",
                      SettingKind::kChoice,
                      {
                          {"250", "0.25 s"},
                          {"500", "0.5 s"},
                          {"1000", "1 s"},
                          {"2000", "2 s"},
                          {"4000", "4 s"},
                      },
                      "500",
                      {}}),
            }},
           {"Server location",
            {
                Live({"overlay.location",
                      "Show after joining",
                      "A popup with the server's city and country.",
                      SettingKind::kToggle,
                      {},
                      "false",
                      {}}),
                Live({"overlay.location_flag",
                      "Country flag",
                      "Instead of the country code.",
                      SettingKind::kToggle,
                      {},
                      "false",
                      {}}),
                Live({"overlay.location_offset",
                      "Distance from top",
                      "In pixels. 12 lines it up with the top bar.",
                      SettingKind::kNumber,
                      {},
                      "12",
                      {},
                      0,
                      runtime::kMaximumOverlayLocationOffset,
                      1}),
            }},
           {"Keys and mouse",
            {
                Live({"overlay.keys",
                      "Show keys and mouse",
                      "Nothing lights up while you type in the chat.",
                      SettingKind::kToggle,
                      {},
                      "false",
                      {}}),
                Live({"overlay.keys_style",
                      "Style",
                      "",
                      SettingKind::kChoice,
                      {
                          {"keycaps", "Keycaps"},
                          {"outline", "Outline"},
                          {"pill", "Pill"},
                      },
                      "keycaps",
                      {}}),
                Live({"overlay.keys_preset",
                      "Keys",
                      "Movement is WASD and Space. Action adds Q, E, Shift and "
                      "Ctrl. Full adds 1 to 4, Tab, R and F.",
                      SettingKind::kChoice,
                      {
                          {"movement", "Movement"},
                          {"action", "Action"},
                          {"full", "Full"},
                      },
                      "action",
                      {}}),
                Live({"overlay.keys_mouse",
                      "Mouse",
                      "Movement is a dot that goes the way you move the mouse.",
                      SettingKind::kChoice,
                      {
                          {"off", "Off"},
                          {"clicks", "Clicks"},
                          {"movement", "Clicks and movement"},
                      },
                      "movement",
                      {}}),
            }},
       }},
      {"graphics",
       "Graphics",
       "nightcap-display-symbolic",
       "Display & input",
       {
           {"Rendering",
            {
                {"graphics.backend",
                 "Graphics backend",
                 "Use OpenGL if your GPU has no working Vulkan driver.",
                 SettingKind::kChoice,
                 {
                     {"direct-vulkan", "Vulkan"},
                     {"opengl", "OpenGL"},
                     {"angle-vulkan", "ANGLE on Vulkan"},
                 },
                 "direct-vulkan",
                 {
                     {"vulkan", "direct-vulkan"},
                     {"native-vulkan", "direct-vulkan"},
                     {"system", "opengl"},
                     {"gles", "opengl"},
                 }},
                {"graphics.frame_rate_limit",
                 "Frame rate limit",
                 "Roblox setting leaves the cap to the in-game menu.",
                 SettingKind::kFrameRate,
                 {
                     {"", "Roblox setting"},
                     {"display", "Match display"},
                     {"unlimited", "Unlimited"},
                     {"custom", "Custom"},
                 },
                 "",
                 {}},
                {"graphics.vsync",
                 "VSync",
                 "Lines frames up with the display to stop tearing.",
                 SettingKind::kChoice,
                 {
                     {"", "Default"},
                     {"auto", "Automatic"},
                     {"on", "On"},
                     {"off", "Off"},
                 },
                 "",
                 {}},
                {"graphics.present_mode",
                 "Present mode",
                 "Overrides VSync when set. Mailbox stops tearing and, where "
                 "the driver allows it, does not cap the frame rate. Requires "
                 "a restart.",
                 SettingKind::kChoice,
                 {
                     {"", "Default"},
                     {"fifo", "FIFO"},
                     {"mailbox", "Mailbox"},
                     {"immediate", "Immediate"},
                 },
                 "",
                 {
                     {"auto", ""},
                 }},
                ConfirmOff(
                    {"graphics.texture_compression",
                     "Compress Textures",
                     "Keeps textures compressed on the GPU to conserve video "
                     "memory. "
                     "Disable if you experience texture glitches. When off, "
                     "new textures are still compressed while video memory is "
                     "low. Requires a restart.",
                     SettingKind::kToggle,
                     {},
                     "true",
                     {}},
                    "Turn Off Texture Compression?",
                    "You lose:\n"
                    "• Up to 50% VRAM savings\n\n"
                    "You gain:\n"
                    "• May fix broken or black textures\n\n"
                    "New textures are still compressed while video memory is "
                    "low.\n\n"
                    "Requires a restart to take effect."),
                {"graphics.smooth_texture_loading",
                 "Smooth Texture Loading",
                 "If textures turn black on a low-memory GPU, turn this off. "
                 "Uses a faster encoder while many textures load, to avoid "
                 "stutter. Only applies with Compress Textures on. "
                 "Requires a restart.",
                 SettingKind::kToggle,
                 {},
                 "true",
                 {}},
            }},
       }},
      {"input",
       "Input",
       "nightcap-mouse-symbolic",
       "Display & input",
       {
           {"Mouse and touch",
            {
                {"input.raw_mouse",
                 "Raw mouse input",
                 "Turn on if first-person aiming feels too slow or too fast "
                 "with fractional display scaling.",
                 SettingKind::kToggle,
                 {},
                 "false",
                 {}},
                {"input.system_cursor",
                 "System cursor",
                 "Use your desktop's arrow, hand and text cursors instead of "
                 "Roblox's.",
                 SettingKind::kToggle,
                 {},
                 "false",
                 {}},
                {kTouchKey,
                 "Touch input",
                 "Turn on for a touch screen or tablet.",
                 SettingKind::kToggle,
                 {},
                 "false",
                 {}},
                {"input.hardware_cursor",
                 "Desktop-drawn game cursor",
                 "For desktop cursor effects, like Hyprland cursor plugins. "
                 "Your desktop draws a game's own mouse cursor instead of "
                 "Roblox. Most people should leave this off.",
                 SettingKind::kToggle,
                 {},
                 "false",
                 {}},
            },
            {},
            {},
            false,
            {},
            3},
           {"Controller",
            {
                {"input.controller_deadzone",
                 "Stick deadzone",
                 "How far a stick moves before it counts, in percent. Raise "
                 "it if the camera or character drifts on its own.",
                 SettingKind::kNumber,
                 {},
                 "5",
                 {},
                 0,
                 runtime::kMaximumControllerDeadzone,
                 1,
                 "Off"},
            }},
           {"Staying connected",
            {
                {"input.anti_afk",
                 "Anti-AFK",
                 "Taps Scroll Lock after 10 minutes without input, so Roblox "
                 "doesn't kick you for being idle.",
                 SettingKind::kToggle,
                 {},
                 "false",
                 {}},
            }},
           {"Device",
            {
                {kDeviceKey,
                 "Device",
                 "What Roblox is told it runs on. Phone and console get "
                 "their own menus and controls.",
                 SettingKind::kChoice,
                 {
                     {"pc-windows-11", "PC"},
                     {"mobile-pixel-7", "Phone"},
                     {"console-ps5", "Console"},
                 },
                 "pc-windows-11",
                 {
                     {"pc", "pc-windows-11"},
                     {"mobile", "mobile-pixel-7"},
                     {"console", "console-ps5"},
                 }},
                {kMouseKey,
                 "Mouse",
                 "Off hides the mouse from Roblox.",
                 SettingKind::kToggle,
                 {},
                 "true",
                 {}},
                {kKeyboardKey,
                 "Keyboard",
                 "Off hides the keyboard from Roblox.",
                 SettingKind::kToggle,
                 {},
                 "true",
                 {}},
            }},
       }},
      {"vr",
       "VR",
       "nightcap-vr-symbolic",
       "Display & input",
       {
           {"Headset",
            {
                {"vr.play_button",
                 "Play VR button",
                 "Adds Play VR next to Play, which starts the game in VR.",
                 SettingKind::kToggle,
                 {},
                 "false",
                 {}},
                {kVrModeKey,
                 "Start in VR",
                 "Automatic starts in VR when SteamVR is running with a "
                 "headset. --vr and --no-vr override this.",
                 SettingKind::kChoice,
                 {
                     {"off", "Off"},
                     {"auto", "Automatic"},
                     {"on", "Always"},
                 },
                 "off",
                 {}},
                {"vr.runtime",
                 "OpenXR runtime",
                 "Automatic uses the running or registered runtime. A "
                 "custom manifest overrides this.",
                 SettingKind::kChoice,
                 {
                     {"auto", "Automatic"},
                     {"system", "System default"},
                     {"wivrn", "WiVRn"},
                     {"monado", "Monado"},
                     {"steamvr", "SteamVR"},
                     {"alvr", "ALVR"},
                 },
                 "auto",
                 {}},
                {"vr.runtime_manifest",
                 "Custom runtime manifest",
                 "An OpenXR runtime's JSON file, used instead of the runtime "
                 "above.",
                 SettingKind::kFile,
                 {},
                 "",
                 {}},
                {"vr.anti_aliasing",
                 "Anti-aliasing",
                 "SMAA keeps text sharper than FXAA, for a little more GPU "
                 "time.",
                 SettingKind::kChoice,
                 {
                     {"fxaa", "FXAA"},
                     {"smaa", "SMAA"},
                     {"off", "Off"},
                 },
                 "fxaa",
                 {}},
                {"vr.frame_rate_limit",
                 "Frame rate limit",
                 "Unlimited lets the headset set the pace.",
                 SettingKind::kFrameRate,
                 {
                     {"-1", "Roblox setting"},
                     {"display", "Match display"},
                     {"unlimited", "Unlimited"},
                     {"custom", "Custom"},
                 },
                 "unlimited",
                 {}},
            }},
           {"Picture",
            {
                {"vr.render_scale",
                 "Render scale",
                 "Size of each eye, against what the headset asks for. "
                 "Lower is faster and blurrier.",
                 SettingKind::kNumber,
                 {},
                 "1",
                 {},
                 runtime::kMinimumVrRenderScale,
                 runtime::kMaximumVrRenderScale,
                 0.05},
                {"vr.srgb",
                 "Colour format",
                 "Change it if the headset looks too dark or washed out. "
                 "Automatic uses sRGB, except on SteamVR.",
                 SettingKind::kChoice,
                 {
                     {"auto", "Automatic"},
                     {"true", "sRGB"},
                     {"false", "Linear"},
                 },
                 "auto",
                 {}},
                {"vr.desktop_mirror",
                 "Show on desktop",
                 "Copy the left eye to the Nightcap window. Off saves a "
                 "little GPU time.",
                 SettingKind::kToggle,
                 {},
                 "true",
                 {}},
            }},
           {"Hands",
            {
                {"vr.hand_pose_source",
                 "Hand direction",
                 "Pointer follows where the controller points. Grip follows "
                 "how you hold it.",
                 SettingKind::kChoice,
                 {
                     {"aim", "Pointer"},
                     {"grip", "Grip"},
                 },
                 "aim",
                 {}},
                {"vr.hand_pitch_offset",
                 "Hand tilt",
                 "Degrees added to Roblox's own hand tilt. Negative tilts "
                 "the hands down.",
                 SettingKind::kNumber,
                 {},
                 "-20",
                 {},
                 -runtime::kMaximumVrHandPitchOffset,
                 runtime::kMaximumVrHandPitchOffset,
                 1},
                {"vr.world_scale",
                 "World scale",
                 "Scales how far your head and hands move. Above 1 makes the "
                 "world feel smaller.",
                 SettingKind::kNumber,
                 {},
                 "1",
                 {},
                 runtime::kMinimumVrWorldScale,
                 runtime::kMaximumVrWorldScale,
                 0.05},
            }},
           {"In game",
            {
                {"vr.spatial_toolbar",
                 "Floating toolbar",
                 "Use the Quest app's toolbar, which you can drag. Off keeps "
                 "the older bottom bar.",
                 SettingKind::kToggle,
                 {},
                 "true",
                 {}},
                {"vr.keyboard",
                 "Keyboard",
                 "Show a keyboard in the headset when a text box is "
                 "selected.",
                 SettingKind::kToggle,
                 {},
                 "true",
                 {}},
            }},
       }},
      {"appearance",
       "Appearance",
       "nightcap-look-symbolic",
       "Customize",
       {
           {"Font",
            {
                {"font", "Font", "", SettingKind::kFont, {}, "", {}},
            },
            {},
            {},
            false,
            "One font for Roblox's menus and games. Emoji and other scripts "
            "keep Roblox's fonts. A new pick shows the next time Nightcap "
            "starts."},
           {"Cursors",
            {
                {"cursor", "Cursors", "", SettingKind::kCursor, {}, "", {}},
            },
            {},
            {},
            false,
            "Click one to pick a PNG, right-click it for Roblox's. A new pick "
            "shows the next time Nightcap starts."},
           {"Launcher",
            {
                {"launcher.home_background",
                 "Home background",
                 "The banner at the top of Home.",
                 SettingKind::kChoice,
                 {
                     {"nightcap", "Nightcap"},
                     {"off", "Off"},
                     {"custom", "Custom"},
                 },
                 "nightcap",
                 {}},
                {"launcher.home_background_image",
                 "Custom picture",
                 "",
                 SettingKind::kFile,
                 {},
                 "",
                 {}},
                {"launcher.window_opacity",
                 "Window opacity",
                 "Below 100 your desktop shows through this window.",
                 SettingKind::kNumber,
                 {},
                 "100",
                 {},
                 50,
                 100,
                 5},
            },
            {},
            {},
            false,
            "Custom shows your picture, darkened on the left so the text "
            "stays readable. Without a picture it is Off."},
       }},
      {"sounds",
       "Sounds",
       "nightcap-music-symbolic",
       "Customize",
       {
           {"Character sounds",
            {
                {"sound_death", "Death", "", SettingKind::kSound, {}, "", {}},
                {"sound_jump", "Jump", "", SettingKind::kSound, {}, "", {}},
                {"sound_landing",
                 "Landing",
                 "",
                 SettingKind::kSound,
                 {},
                 "",
                 {}},
                {"sound_footsteps",
                 "Footsteps",
                 "",
                 SettingKind::kSound,
                 {},
                 "",
                 {}},
                {"sound_falling",
                 "Falling",
                 "",
                 SettingKind::kSound,
                 {},
                 "",
                 {}},
                {"sound_swimming",
                 "Swimming",
                 "",
                 SettingKind::kSound,
                 {},
                 "",
                 {}},
                {"sound_getting_up",
                 "Getting up",
                 "",
                 SettingKind::kSound,
                 {},
                 "",
                 {}},
                {"sound_splash", "Splash", "", SettingKind::kSound, {}, "", {}},
            },
            {},
            {},
            false,
            "Pick an OGG, MP3 or WAV for any of these. A new pick plays the "
            "next time Nightcap starts. Games that bring their own sounds "
            "keep them."},
       }},
      {"files",
       "Files",
       "nightcap-folder-symbolic",
       "Customize",
       {
           {"Custom files",
            {
                {"assets.overlay",
                 "Custom assets",
                 "Use the cursors, fonts and sounds in the asset folder.",
                 SettingKind::kToggle,
                 {},
                 "true",
                 {}},
                {"assets.texture_overrides",
                 "Texture overrides",
                 "Use the replacement PNGs in the textures folder.",
                 SettingKind::kToggle,
                 {},
                 "true",
                 {}},
                {"asset_folder",
                 "Open asset folder",
                 "Cursors, fonts and sounds, laid out like Roblox's "
                 "content folder.",
                 SettingKind::kFolder,
                 {},
                 "",
                 {}},
                {"textures_folder",
                 "Open textures folder",
                 "Replacement textures, named by the texture they replace.",
                 SettingKind::kFolder,
                 {},
                 "",
                 {}},
            }},
       }},
      {"performance",
       "Performance",
       "nightcap-gauge-symbolic",
       "System",
       {
           {"Processor",
            {
                {"performance.multithreaded_rendering",
                 "Multithreaded rendering",
                 "Size Roblox's render queues from every CPU core.",
                 SettingKind::kToggle,
                 {},
                 "false",
                 {}},
                {"performance.physics_worker_mode",
                 "Physics workers",
                 "Throughput gives Roblox every core. Latency keeps Roblox's "
                 "own pool sizes.",
                 SettingKind::kChoice,
                 {
                     {"throughput", "Throughput"},
                     {"latency", "Latency"},
                     {"auto", "Automatic"},
                 },
                 "throughput",
                 {}},
                {"performance.gamemode",
                 "GameMode",
                 "Ask Feral GameMode to tune the system while you play.",
                 SettingKind::kChoice,
                 {
                     {"auto", "Automatic"},
                     {"on", "On"},
                     {"off", "Off"},
                 },
                 "auto",
                 {}},
                {"performance.mangohud",
                 "MangoHud",
                 "Show the MangoHud overlay on Vulkan backends. MangoHud "
                 "must be installed.",
                 SettingKind::kToggle,
                 {},
                 "false",
                 {}},
            }},
           {"Memory",
            {
                {"performance.memory_limit_mb",
                 "Memory limit",
                 "Hard cap in MiB for Nightcap and Roblox.",
                 SettingKind::kNumber,
                 {},
                 "0",
                 {},
                 0,
                 1048576,
                 256,
                 "Off"},
            }},
       }},
      {"audio",
       "Audio",
       "nightcap-sound-symbolic",
       "System",
       {
           {"Devices",
            {
                {"audio.output_device",
                 "Output device",
                 "",
                 SettingKind::kDevice,
                 {{"default", "System default"}},
                 "default",
                 {}},
                {"audio.input_device",
                 "Input device",
                 "Off keeps the microphone closed.",
                 SettingKind::kDevice,
                 {{"default", "System default"}, {"disabled", "Off"}},
                 "default",
                 {}},
            }},
       }},
      {"network",
       "Network",
       "nightcap-network-symbolic",
       "System",
       {
           {"Proxy",
            {
                {"network.use_system_proxy",
                 "Use the system proxy",
                 "Follow the desktop's HTTP or SOCKS5 proxy in place of a "
                 "fixed one.",
                 SettingKind::kToggle,
                 {},
                 "false",
                 {}},
                {kProxyKey,
                 "Fixed proxy (host:port)",
                 "",
                 SettingKind::kText,
                 {},
                 "",
                 {}},
                {kProxySchemeKey,
                 "Proxy type",
                 "",
                 SettingKind::kChoice,
                 {{"http", "HTTP"}, {"socks5", "SOCKS5"}},
                 "http",
                 {{"https", "http"},
                  {"socks", "socks5"},
                  {"socks5h", "socks5"}}},
                {kProxyUsernameKey,
                 "Proxy username",
                 "Leave empty if the proxy has no login.",
                 SettingKind::kText,
                 {},
                 "",
                 {}},
                {kProxyPasswordKey,
                 "Proxy password",
                 "Saved as plain text in config.yaml.",
                 SettingKind::kPassword,
                 {},
                 "",
                 {}},
            }},
           {"Certificates",
            {
                {"network.ca_bundle",
                 "CA bundle (PEM)",
                 "",
                 SettingKind::kFile,
                 {},
                 "",
                 {}},
            },
            {},
            {},
            false,
            "The CA certificates Roblox trusts, as one PEM file. Empty "
            "uses the system's certificates."},
       }},
      {"discord",
       "Discord",
       "nightcap-discord-symbolic",
       "Integrations",
       {
           {"Rich Presence",
            {
                {"integrations.discord_rpc.enabled",
                 "Show activity in Discord",
                 "Never signs in to Discord or reads an account token.",
                 SettingKind::kToggle,
                 {},
                 "true",
                 {}},
                {"integrations.discord_rpc.show_place_name",
                 "Show the experience name",
                 "",
                 SettingKind::kToggle,
                 {},
                 "true",
                 {}},
                {"integrations.discord_rpc.show_elapsed_time",
                 "Show elapsed time",
                 "",
                 SettingKind::kToggle,
                 {},
                 "true",
                 {}},
                {"integrations.discord_rpc.app",
                 "Discord app",
                 "Roblox shows your activity as Roblox itself.",
                 SettingKind::kChoice,
                 {{"nightcap", "Nightcap"}, {"roblox", "Roblox"}},
                 "nightcap",
                 {}},
                {"integrations.discord_rpc.application_id",
                 "Application ID",
                 "",
                 SettingKind::kText,
                 {},
                 "",
                 {}},
            },
            {},
            {},
            false,
            "Empty Application ID uses the Discord app picked above."},
           {"Join button",
            {
                {"integrations.discord_rpc.join.enabled",
                 "Let friends join",
                 "Adds a button that opens the experience you are in.",
                 SettingKind::kToggle,
                 {},
                 "true",
                 {}},
                {"integrations.discord_rpc.join.public_servers_only",
                 "Public servers only",
                 "Never share a private or reserved server.",
                 SettingKind::kToggle,
                 {},
                 "true",
                 {}},
                {"integrations.discord_rpc.join.button_label",
                 "Button label",
                 "",
                 SettingKind::kText,
                 {},
                 "Join Server",
                 {}},
            }},
           {"Text",
            {
                {"integrations.discord_rpc.text.title",
                 "Title",
                 "",
                 SettingKind::kText,
                 {},
                 "Roblox",
                 {}},
                {"integrations.discord_rpc.text.playing",
                 "Playing",
                 "",
                 SettingKind::kText,
                 {},
                 "Playing {place_name}",
                 {}},
                {"integrations.discord_rpc.text.state",
                 "Second line",
                 "",
                 SettingKind::kText,
                 {},
                 "by {creator_name}",
                 {}},
                {"integrations.discord_rpc.text.browsing",
                 "Browsing",
                 "",
                 SettingKind::kText,
                 {},
                 "Browsing experiences",
                 {}},
                {"integrations.discord_rpc.text.joining",
                 "Joining",
                 "",
                 SettingKind::kText,
                 {},
                 "Joining an experience",
                 {}},
                {"integrations.discord_rpc.text.unknown_place",
                 "Unknown experience",
                 "",
                 SettingKind::kText,
                 {},
                 "Unknown experience",
                 {}},
            },
            {},
            {},
            false,
            "{place_name}, {creator_name} and {place_icon} are filled in "
            "from the experience. A line whose value is missing is left "
            "out."},
           {"Images",
            {
                {"integrations.discord_rpc.images.large",
                 "Large image",
                 "",
                 SettingKind::kText,
                 {},
                 "{place_icon}",
                 {}},
                {"integrations.discord_rpc.images.large_text",
                 "Large image text",
                 "",
                 SettingKind::kText,
                 {},
                 "{place_name}",
                 {}},
                {"integrations.discord_rpc.images.small",
                 "Small image",
                 "",
                 SettingKind::kText,
                 {},
                 "roblox_small",
                 {}},
                {"integrations.discord_rpc.images.small_text",
                 "Small image text",
                 "",
                 SettingKind::kText,
                 {},
                 "Roblox",
                 {}},
            },
            {},
            {},
            false,
            "An image key from the Discord app, or {place_icon} for the "
            "experience's icon. The text shows on hover and can use "
            "{place_name}."},
       }},
      // Built by plugins_page.cc from plugins/, not from config.yaml.
      {"plugins", "Plugins", "nightcap-addons-symbolic", "Integrations", {}},
      {"advanced",
       "Advanced",
       "nightcap-system-symbolic",
       "Other",
       {
           {"Fast flags",
            {
                {"fflags",
                 "FFlag overrides",
                 "Turn Roblox's hidden settings on and off, and keep sets "
                 "of them as presets.",
                 SettingKind::kEditor,
                 {},
                 "",
                 {}},
            }},
           {"Updates",
            {
                {"updates.automatic",
                 "Update Roblox automatically",
                 "The launcher installs new Roblox builds when it opens, never "
                 "while you play. Off keeps the build you have, and Roblox "
                 "stops "
                 "old builds from joining after a while.",
                 SettingKind::kToggle,
                 {},
                 "true",
                 {}},
                {"updates.source",
                 "Download source",
                 "Both pick the same sources for now.",
                 SettingKind::kChoice,
                 {
                     {"apk-pure", "APKPure"},
                     {"auto", "Automatic"},
                 },
                 "apk-pure",
                 {}},
            }},
           {"Device identity",
            {
                {"device.platform",
                 "Platform",
                 "",
                 SettingKind::kText,
                 {},
                 "",
                 {}},
                {"device.name",
                 "Device name",
                 "",
                 SettingKind::kText,
                 {},
                 "",
                 {}},
                {"device.manufacturer",
                 "Manufacturer",
                 "",
                 SettingKind::kText,
                 {},
                 "",
                 {}},
                {"device.model", "Model", "", SettingKind::kText, {}, "", {}},
                {"device.brand", "Brand", "", SettingKind::kText, {}, "", {}},
                {"device.code",
                 "Device code",
                 "",
                 SettingKind::kText,
                 {},
                 "",
                 {}},
                {"device.sku", "SKU", "", SettingKind::kText, {}, "", {}},
                {"device.soc_model",
                 "Chip",
                 "",
                 SettingKind::kText,
                 {},
                 "",
                 {}},
            },
            "Custom device identity",
            "What the device reports about itself. Empty fields use the "
            "device preset's values."},
           {"Sign-in",
            {
                {"auth.use_libsecret",
                 "Keep the sign-in in the keyring",
                 "Saves the Roblox sign-in with libsecret, such as GNOME "
                 "Keyring or KWallet, instead of a private file. Applies the "
                 "next time Nightcap starts. Turning it off signs you out.",
                 SettingKind::kToggle,
                 {},
                 "false",
                 {}},
            }},
           {"Runtime",
            {
                {"runtime.headless",
                 "Start without a window",
                 "For testing. The game cannot be seen or played while this "
                 "is on.",
                 SettingKind::kToggle,
                 {},
                 "false",
                 {}},
                {"runtime.roblox_library",
                 "Roblox library (libroblox.so)",
                 "",
                 SettingKind::kFile,
                 {},
                 "",
                 {}},
            },
            {},
            {},
            false,
            "Leave the Roblox library empty to run the verified build "
            "Nightcap downloads."},
           {"Launcher",
            {
                {"launcher.open_game_directly",
                 "Skip launcher",
                 "Start Roblox without showing Home. Turn this off here to "
                 "see Home again.",
                 SettingKind::kToggle,
                 {},
                 "false",
                 {}},
                {"launcher.after_play",
                 "After Play",
                 "What the launcher does once the game window shows. Without a "
                 "tray, Minimize to tray minimizes.",
                 SettingKind::kChoice,
                 {
                     {"keep", "Stay open"},
                     {"minimize", "Minimize to tray"},
                     {"close", "Close"},
                 },
                 "keep",
                 {}},
                {"launcher.reopen_after_game",
                 "Reopen when the game closes",
                 "Brings the launcher back once the game ends, crashes "
                 "included.",
                 SettingKind::kToggle,
                 {},
                 "false",
                 {}},
                {"launcher.server_history",
                 "Servers to remember",
                 "Kept in servers.json in the state folder, with the codes "
                 "of private servers. Off keeps none and empties the list "
                 "when Nightcap next starts.",
                 SettingKind::kNumber,
                 {},
                 "20",
                 {},
                 0,
                 nightcap::session::kServerHistoryMax,
                 1,
                 "Off"},
                {"launcher.check_servers",
                 "Check servers on Rejoin",
                 "Asks Roblox, with your sign-in, whether a public server is "
                 "still running, and joins another one if it is gone.",
                 SettingKind::kToggle,
                 {},
                 "true",
                 {}},
                {"roblox_links",
                 "Open Roblox links",
                 "Play buttons and server links on the Roblox website open "
                 "Nightcap. Off gives them back to the desktop's default.",
                 SettingKind::kLinkHandler,
                 {},
                 "",
                 {}},
            }},
           {"Files",
            {
                {"roblox_cache",
                 "Clear Roblox cache",
                 "Downloaded game assets. Settings and sign-in are kept.",
                 SettingKind::kCache,
                 {},
                 "",
                 {}},
                {"config_folder",
                 "Open config folder",
                 "Where config.yaml and fflags.json are kept.",
                 SettingKind::kFolder,
                 {},
                 "",
                 {}},
            }},
       }},
      {"about",
       "About",
       "nightcap-info-symbolic",
       "Other",
       {
           {"Updates",
            {
                {"nightcap_release",
                 "Newest release",
                 "",
                 SettingKind::kNightcapRelease,
                 {},
                 "",
                 {}},
                {"updates.nightcap",
                 "Install updates",
                 "Automatic updates an AppImage by itself. Off never checks "
                 "GitHub.",
                 SettingKind::kChoice,
                 {
                     {"auto", "Automatic"},
                     {"notify", "Tell me"},
                     {"off", "Off"},
                 },
                 "auto",
                 {}},
            }},
       }},
  };
  static const std::vector<SettingsPage> pages = MarkLive(std::move(built));
  return pages;
}

std::string NumberValue(double number, double step) {
  // The decimals GtkSpinButton shows for this step.
  const int decimals =
      step > 0 && step < 1
          ? std::min(3, static_cast<int>(-std::floor(std::log10(step))))
          : 0;
  const double scale = std::pow(10.0, decimals);
  double rounded = std::round(number * scale) / scale;
  if (rounded == 0) {
    rounded = 0;  // Not -0.
  }
  char text[64];
  const auto result = std::to_chars(text, text + sizeof(text), rounded,
                                    std::chars_format::fixed, decimals);
  std::string value(text, result.ptr);
  if (decimals > 0) {
    value.erase(value.find_last_not_of('0') + 1);
    if (value.back() == '.') {
      value.pop_back();
    }
  }
  return value;
}

std::size_t ChoiceIndex(const Setting& setting, std::string_view value) {
  if (value.empty()) {
    value = setting.default_value;
  }
  for (const auto& [alias, choice] : setting.aliases) {
    if (value == alias) {
      value = choice;
    }
  }
  for (std::size_t index = 0; index < setting.choices.size(); ++index) {
    if (setting.choices[index].value == value) {
      return index;
    }
  }
  return kNoChoice;
}

std::vector<DeviceChoice> DeviceChoices(const Setting& setting,
                                        const std::vector<std::string>& devices,
                                        std::string_view value) {
  std::vector<DeviceChoice> choices;
  for (const SettingChoice& choice : setting.choices) {
    choices.push_back({std::string(choice.value), std::string(choice.label)});
  }
  const auto listed = [&choices](std::string_view name) {
    return std::any_of(choices.begin(), choices.end(),
                       [name](const DeviceChoice& choice) {
                         return choice.value == name;
                       });
  };
  for (const std::string& device : devices) {
    if (device.empty() || listed(device) ||
        std::count(devices.begin(), devices.end(), device) != 1) {
      continue;
    }
    choices.push_back({device, device});
  }
  if (value.empty()) {
    value = setting.default_value;
  }
  if (listed(value)) {
    return choices;
  }
  // The input device can be given as "id:" and SDL's number for it.
  constexpr std::string_view kNumberPrefix = "id:";
  const std::string_view number =
      value.substr(std::min(kNumberPrefix.size(), value.size()));
  if (setting.key == "audio.input_device" &&
      value.substr(0, kNumberPrefix.size()) == kNumberPrefix &&
      !number.empty() &&
      number.find_first_not_of("0123456789") == std::string_view::npos) {
    choices.push_back(
        {std::string(value), "Device number " + std::string(number)});
    return choices;
  }
  const bool shared =
      std::find(devices.begin(), devices.end(), value) != devices.end();
  choices.push_back(
      {std::string(value),
       std::string(value) + (shared ? " (name not unique)" : " (not found)")});
  return choices;
}

bool ToggleState(const Setting& setting, std::string_view value) {
  return (value.empty() ? setting.default_value : value) == "true";
}

std::string PresentModeDefaultLabel(std::string_view vsync,
                                    std::string_view frame_rate_limit) {
  return graphics::ResolvePresentModePolicy(vsync, frame_rate_limit) ==
                 graphics::PresentModePolicy::kUnthrottled
             ? "Default (Immediate)"
             : "Default (VSync)";
}

FrameRate ParseFrameRate(std::string_view value) {
  // The loader's own reading of the key, so the window and Nightcap cannot
  // disagree about what a value means.
  const runtime::FrameRatePolicy policy = runtime::ParseFrameRatePolicy(value);
  FrameRate rate;
  switch (policy.mode) {
    case runtime::FrameRateLimitMode::kDisplay:
      rate.mode = FrameRateMode::kDisplay;
      break;
    case runtime::FrameRateLimitMode::kUnlimited:
      rate.mode = FrameRateMode::kUnlimited;
      break;
    case runtime::FrameRateLimitMode::kFixed:
      rate.mode = FrameRateMode::kCustom;
      rate.custom = policy.fixed_fps;
      break;
    case runtime::FrameRateLimitMode::kUnmanaged:
    case runtime::FrameRateLimitMode::kInvalid:
      break;
  }
  return rate;
}

std::string FrameRateValue(const FrameRate& rate) {
  switch (rate.mode) {
    case FrameRateMode::kDisplay:
      return "display";
    case FrameRateMode::kUnlimited:
      return "unlimited";
    case FrameRateMode::kCustom:
      return std::to_string(rate.custom > 0 ? rate.custom
                                            : kDefaultCustomFrameRate);
    case FrameRateMode::kRoblox:
      break;
  }
  return {};
}

FrameRate FrameRateSettingState(const Setting& setting,
                                std::string_view value) {
  return ParseFrameRate(value.empty() ? setting.default_value : value);
}

std::string FrameRateSettingValue(const Setting& setting,
                                  const FrameRate& rate) {
  std::string value = FrameRateValue(rate);
  if (value.empty() && !setting.default_value.empty()) {
    return "-1";
  }
  return value;
}

SettingsDocument::SettingsDocument(std::filesystem::path config_file)
    : config_file_(std::move(config_file)) {}

bool SettingsDocument::Load(std::string* error) {
  const runtime::RuntimeConfigBootstrapResult ensured =
      runtime::EnsureRuntimeConfigFile(config_file_);
  if (!ensured) {
    *error = ensured.error;
    return false;
  }
  runtime::RuntimeConfigText read =
      runtime::ReadRuntimeConfigText(config_file_);
  if (!read) {
    *error = read.error;
    return false;
  }
  // A file the editor cannot read is reported now, not on the first change.
  const runtime::RuntimeConfigValue probe =
      runtime::GetRuntimeConfigValue(read.text, "graphics.backend");
  if (!probe) {
    *error = probe.error;
    return false;
  }
  Replace(std::move(read.text));
  return true;
}

bool SettingsDocument::Reload() {
  runtime::RuntimeConfigText read =
      runtime::ReadRuntimeConfigText(config_file_);
  if (!read || read.text == text_ ||
      !runtime::GetRuntimeConfigValue(read.text, "graphics.backend")) {
    return false;
  }
  Replace(std::move(read.text));
  undo_.reset();
  return true;
}

void SettingsDocument::Replace(std::string text) {
  text_ = std::move(text);
  values_.clear();
}

std::string SettingsDocument::Value(std::string_view key) const {
  const Reader file(text_, &values_);
  if (key == kTouchKey || key == kMouseKey || key == kKeyboardKey) {
    return DeviceInput(file, key) ? "true" : "false";
  }
  if (key == kDeviceKey) {
    return DevicePreset(file);
  }
  if (key == kVrModeKey) {
    return VrMode(file);
  }
  if (key == kProxyKey) {
    return ProxyValue(file);
  }
  if (key == "overlay.location" && !file.Get(key).found) {
    const auto legacy = file.Get("overlay.server_info");
    if (legacy.found) {
      return legacy.value == "notice" || legacy.value == "always" ? "true"
                                                                  : "false";
    }
  }
  return file.Get(key).value;
}

bool SettingsDocument::IsSet(std::string_view key) const {
  return Reader(text_, &values_)
      .Get(key == kProxyKey ? kProxyHostKey : key)
      .found;
}

bool SettingsDocument::Set(std::string_view key, std::string_view value,
                           std::string* error) {
  return Save(Edit(key, value, true), error);
}

bool SettingsDocument::SetText(std::string_view key, std::string_view value,
                               std::string* error) {
  return Save(Edit(key, value, false), error);
}

std::string SettingsDocument::DefaultValue(const Setting& setting) const {
  if (setting.key == kTouchKey || setting.key == kMouseKey ||
      setting.key == kKeyboardKey) {
    return PresetInput(Reader(text_, &values_), setting.key) ? "true"
                                                             : "false";
  }
  return std::string(setting.default_value);
}

bool SettingsDocument::IsSwitchedOn(std::string_view key) const {
  for (const SettingsPage& page : SettingsPages()) {
    for (const SettingsGroup& group : page.groups) {
      for (const Setting& setting : group.settings) {
        if (setting.key == key && setting.kind == SettingKind::kToggle) {
          return ToggleState(setting, Value(key));
        }
      }
    }
  }
  return true;
}

bool SettingsDocument::IsActive(std::string_view key) const {
  // The loader refuses a fixed proxy next to the system one.
  if (key == kProxyKey && Value(kProxyKey).empty() &&
      IsSwitchedOn("network.use_system_proxy")) {
    return false;
  }
  if ((key == kProxySchemeKey || key == kProxyUsernameKey) &&
      !IsSet(kProxyKey)) {
    return false;
  }
  if (key == kProxyPasswordKey && Value(kProxyUsernameKey).empty()) {
    return false;
  }
  if ((key == "font" || key == "cursor") &&
      !IsSwitchedOn("assets.overlay")) {
    return false;
  }
  if (key.substr(0, 6) == "sound_" && !IsSwitchedOn("assets.overlay")) {
    return false;
  }
  if (key == "cursor" && IsSwitchedOn("input.system_cursor")) {
    return false;
  }
  if ((key == "overlay.location_flag" || key == "overlay.location_offset") &&
      !IsSwitchedOn("overlay.location")) {
    return false;
  }
  if (key == "launcher.reopen_after_game") {
    const std::string after_play = Value("launcher.after_play");
    if (after_play.empty() || after_play == "keep") {
      return false;
    }
  }
  if ((key == "overlay.position" || key == "overlay.update_interval_ms") &&
      !IsSwitchedOn("overlay.fps") && !IsSwitchedOn("overlay.ping")) {
    return false;
  }
  if (key.substr(0, 13) == "overlay.keys_" && !IsSwitchedOn("overlay.keys")) {
    return false;
  }
  if (key == "graphics.present_mode" &&
      runtime::RuntimeConfig::ParseGraphicsBackend(Value("graphics.backend")) ==
          runtime::GraphicsBackend::kSystem) {
    return false;
  }
  for (std::size_t dot = key.find('.'); dot != std::string_view::npos;
       dot = key.find('.', dot + 1)) {
    const std::string switch_key = std::string(key.substr(0, dot)) + ".enabled";
    if (switch_key == key) {
      break;
    }
    if (!IsSwitchedOn(switch_key)) {
      return false;
    }
  }
  return true;
}

std::string SettingsDocument::DefaultChoiceLabel(const Setting& setting) const {
  if (setting.key != "graphics.present_mode") return {};
  return PresentModeDefaultLabel(Value("graphics.vsync"),
                                 Value("graphics.frame_rate_limit"));
}

bool SettingsDocument::IsChanged(const Setting& setting) const {
  const std::string fallback = DefaultValue(setting);
  std::string value = Value(setting.key);
  if (value.empty()) {
    value = fallback;
  }
  switch (setting.kind) {
    case SettingKind::kToggle:
      return (value == "true") != (fallback == "true");
    case SettingKind::kChoice:
    case SettingKind::kDevice:
      return ChoiceIndex(setting, value) != ChoiceIndex(setting, fallback);
    case SettingKind::kFrameRate: {
      const FrameRate now = ParseFrameRate(value);
      const FrameRate then = ParseFrameRate(fallback);
      return now.mode != then.mode ||
             (now.mode == FrameRateMode::kCustom && now.custom != then.custom);
    }
    case SettingKind::kNumber: {
      // from_chars, unlike strtod, ignores the locale's decimal separator.
      const auto number = [](const std::string& text) {
        double parsed = 0;
        std::from_chars(text.data(), text.data() + text.size(), parsed);
        return parsed;
      };
      return number(value) != number(fallback);
    }
    case SettingKind::kText:
    case SettingKind::kPassword:
    case SettingKind::kFile:
    case SettingKind::kKey:
      return value != fallback;
    case SettingKind::kEditor:
    case SettingKind::kFolder:
    case SettingKind::kCache:
    case SettingKind::kNightcapRelease:
    case SettingKind::kFont:
    case SettingKind::kCursor:
    case SettingKind::kSound:
    case SettingKind::kLinkHandler:
      return false;
  }
  return false;
}

bool SettingsDocument::Reset(const Setting& setting, std::string* error) {
  // The device's own inputs come back once the switch is out of the file.
  if (setting.key == kTouchKey || setting.key == kMouseKey ||
      setting.key == kKeyboardKey) {
    runtime::RuntimeConfigEdit edit =
        UnsetIfSet(WithoutEmptyMapping(text_), setting.key);
    if (setting.key == kTouchKey) {
      edit = Then(std::move(edit), [](std::string_view current) {
        return UnsetIfSet(current, kTouchKeyWithoutDevice);
      });
    }
    return Save(std::move(edit), error);
  }
  // An empty device would not load, so it is set to the default preset.
  if (setting.key == kDeviceKey) {
    return Set(setting.key, setting.default_value, error);
  }
  // An empty value unsets the key, which brings the default back.
  return Set(setting.key, "", error);
}

runtime::RuntimeConfigEdit SettingsDocument::Edit(std::string_view key,
                                                  std::string_view value,
                                                  bool empty_unsets) const {
  const std::string text = WithoutEmptyMapping(text_);
  if (key == kTouchKey) {
    return SetTouchInput(text, value);
  }
  if (key == kDeviceKey) {
    return SetDevicePreset(text, value);
  }
  if (key == kProxyKey) {
    return SetProxy(text, value);
  }
  if (key == kVrModeKey) {
    return SetVrMode(text, value);
  }
  if (key == kProxyUsernameKey) {
    return SetProxyLogin(text, value);
  }
  if (key == kProxyPasswordKey) {
    return runtime::SetRuntimeConfigString(text, key, value);
  }
  if (value.empty() && empty_unsets) {
    return runtime::UnsetRuntimeConfigValue(text, key);
  }
  if (IsDeviceDetail(key)) {
    return Then(ToDeviceBlock(text), [key, value](std::string_view block) {
      return runtime::SetRuntimeConfigString(block, key, value);
    });
  }
  return runtime::SetRuntimeConfigString(text, key, value);
}

bool SettingsDocument::Undo(std::string* error) {
  if (!undo_.has_value()) {
    return true;
  }
  const bool saved = Save({std::move(*undo_), {}}, error);
  // An undo is not itself a change to take back.
  undo_.reset();
  return saved;
}

bool SettingsDocument::Save(runtime::RuntimeConfigEdit edit,
                            std::string* error) {
  if (!edit) {
    *error = std::move(edit.error);
    return false;
  }
  std::string edited = std::move(edit.text);
  // Nightcap refuses a file without keys, which taking out the last one
  // leaves. An empty mapping stands for every default.
  if (!HasYamlContent(edited)) {
    if (!edited.empty() && edited.back() != '\n') {
      edited += '\n';
    }
    edited += "{}\n";
  }
  if (edited == text_) {
    return true;
  }
  const runtime::RuntimeConfigSaveResult saved =
      runtime::SaveRuntimeConfigText(config_file_, text_, edited);
  if (!saved) {
    *error = saved.error;
    // The file may have changed under the window. Show what it holds now.
    runtime::RuntimeConfigText read =
        runtime::ReadRuntimeConfigText(config_file_);
    if (read && read.text != text_) {
      Replace(std::move(read.text));
      undo_.reset();
    }
    return false;
  }
  undo_ = std::move(text_);
  Replace(std::move(edited));
  ++saved_changes_;
  return true;
}

std::optional<TextPosition> JsonSyntaxFault(std::string_view text) {
  const JsonSyntaxProbe probe = ProbeJson(text);
  if (!probe.failed) {
    return std::nullopt;
  }
  return FaultPosition(probe, text);
}

std::string JsonSyntaxError(std::string_view text) {
  const std::optional<TextPosition> fault = JsonSyntaxFault(text);
  return fault.has_value() ? FaultMessage(*fault) : std::string();
}

FFlagsDocument::FFlagsDocument(std::filesystem::path file)
    : file_(std::move(file)) {}

runtime::RuntimeConfigText FFlagsDocument::Read() const {
  return runtime::ReadOptionalTextFile(file_);
}

bool FFlagsDocument::Load(std::string* error) {
  runtime::RuntimeConfigText read = Read();
  if (!read) {
    *error = read.error;
    return false;
  }
  if (!IsUtf8Text(read.text)) {
    *error = "fflags.json is not UTF-8 text. Fix or remove " + file_.string();
    return false;
  }
  disk_ = std::move(read.text);
  return true;
}

std::string FFlagsDocument::Text() const {
  if (disk_.find_first_not_of(" \t\r\n") == std::string::npos) {
    return "{\n}\n";
  }
  return disk_;
}

bool FFlagsDocument::Save(std::string_view text, std::string* error) {
  std::string content_error = FFlagsContentError(text);
  if (!content_error.empty()) {
    *error = std::move(content_error);
    return false;
  }
  // Nightcap refuses to start on a file its loader rejects, so the loader
  // itself checks the text.
  const runtime::RuntimeConfigSaveResult saved = runtime::SaveCheckedTextFile(
      file_, disk_, text, [](const std::filesystem::path& candidate) {
        return services::LoadAndMergeFflagsFile(candidate, "{}").error;
      });
  if (!saved) {
    *error = saved.error;
    runtime::RuntimeConfigText read = Read();
    if (!read) {
      *error = read.error;
    } else if (read.text != disk_) {
      disk_ = std::move(read.text);
      *error =
          "fflags.json changed on disk since it was opened. Save again to "
          "replace it.";
    }
    return false;
  }
  disk_ = std::string(text);
  return true;
}

}  // namespace ui
}  // namespace mocktail
