#include "plugins/nightcap/config_service.h"

#include <algorithm>
#include <charconv>
#include <string>
#include <string_view>

#include "ui/settings_model.h"

namespace nightcap::plugins {
namespace {

namespace ui = mocktail::ui;

constexpr std::string_view kJoin = "integrations.discord_rpc.join.enabled";
constexpr std::string_view kPublicOnly =
    "integrations.discord_rpc.join.public_servers_only";
constexpr std::size_t kMaxTextBytes = 512;

// Live, but not a plugin's to change: who may join you, which Discord app
// speaks as you, and a limit that can close the game.
bool IsReadOnly(std::string_view key) {
  return key == kPublicOnly ||
         key == "integrations.discord_rpc.application_id" ||
         key == "performance.memory_limit_mb";
}

const ui::Setting* LiveSetting(std::string_view key) {
  for (const ui::SettingsPage& page : ui::SettingsPages()) {
    for (const ui::SettingsGroup& group : page.groups) {
      for (const ui::Setting& setting : group.settings) {
        if (setting.live && setting.key == key) return &setting;
      }
    }
  }
  return nullptr;
}

nlohmann::json Read(const ui::SettingsDocument& document,
                    const ui::Setting& setting) {
  const std::string stored = document.Value(setting.key);
  if (setting.kind == ui::SettingKind::kToggle) {
    return ui::ToggleState(setting, stored);
  }
  const std::string text = document.IsSet(setting.key)
                               ? stored
                               : std::string(setting.default_value);
  if (setting.kind == ui::SettingKind::kNumber) {
    long long number = 0;
    const auto parsed =
        std::from_chars(text.data(), text.data() + text.size(), number);
    if (parsed.ec == std::errc() && parsed.ptr == text.data() + text.size()) {
      return number;
    }
  }
  return text;
}

// The text to save for `value`, or an error naming what the setting takes.
std::string Spell(const ui::Setting& setting, const nlohmann::json& value,
                  std::string* text) {
  if (setting.kind == ui::SettingKind::kToggle) {
    if (!value.is_boolean()) return "takes true or false";
    *text = value.get<bool>() ? "true" : "false";
    return {};
  }
  if (setting.kind == ui::SettingKind::kNumber) {
    const std::string range =
        "takes a whole number from " +
        std::to_string(static_cast<long long>(setting.minimum)) + " to " +
        std::to_string(static_cast<long long>(setting.maximum));
    if (!value.is_number_integer() || value.get<double>() < setting.minimum ||
        value.get<double>() > setting.maximum) {
      return range;
    }
    *text = std::to_string(value.get<long long>());
    return {};
  }
  if (!value.is_string()) return "takes text";
  *text = value.get<std::string>();
  if (setting.kind == ui::SettingKind::kChoice) {
    const bool listed = std::any_of(
        setting.choices.begin(), setting.choices.end(),
        [&](const ui::SettingChoice& choice) { return choice.value == *text; });
    return listed ? std::string() : "does not take \"" + *text + "\"";
  }
  const bool plain =
      std::none_of(text->begin(), text->end(), [](unsigned char byte) {
        return byte < 0x20 || byte == 0x7f;
      });
  if (!plain || text->size() > kMaxTextBytes) {
    return "takes one line of at most 512 bytes";
  }
  return {};
}

}  // namespace

ServiceReply ServeConfig(const ServiceCall& call,
                         const std::filesystem::path& config_file) {
  ui::SettingsDocument document(config_file);
  std::string error;
  if (!document.Load(&error)) return {error, nullptr};

  if (call.method == "config.all") {
    nlohmann::json all = nlohmann::json::object();
    for (const ui::SettingsPage& page : ui::SettingsPages()) {
      for (const ui::SettingsGroup& group : page.groups) {
        for (const ui::Setting& setting : group.settings) {
          if (setting.live) {
            all[std::string(setting.key)] = Read(document, setting);
          }
        }
      }
    }
    return {{}, all};
  }

  const std::string key = call.params.value("key", std::string());
  const ui::Setting* setting = LiveSetting(key);
  if (setting == nullptr) {
    return {"\"" + key + "\" is not a setting that applies while Roblox runs",
            nullptr};
  }
  if (call.method == "config.get") return {{}, Read(document, *setting)};

  if (IsReadOnly(key)) return {key + " can only be read", nullptr};
  const nlohmann::json value = call.params.value("value", nlohmann::json());
  // The default is on, so a reset turns joining on too.
  if (key == kJoin && value != false) {
    const ui::Setting* public_only = LiveSetting(kPublicOnly);
    if (public_only != nullptr && Read(document, *public_only) == false) {
      return {key +
                  " cannot be turned on while private servers can be joined",
              nullptr};
    }
  }
  if (value.is_null()) {
    if (!document.Set(key, "", &error)) return {error, nullptr};
    return {};
  }
  std::string text;
  if (const std::string refused = Spell(*setting, value, &text);
      !refused.empty()) {
    return {key + " " + refused, nullptr};
  }
  if (!document.SetText(key, text, &error)) return {error, nullptr};
  return {};
}

}  // namespace nightcap::plugins
