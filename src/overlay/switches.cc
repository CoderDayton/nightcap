#include "overlay/switches.h"

#include <array>
#include <string_view>

#include "runtime/runtime_config_editor.h"
#include "runtime/runtime_config_store.h"

namespace nightcap::overlay {
namespace {

using Config = Switches::Config;

constexpr int kSaveAttempts = 3;

// In the order of KeyStyle, KeyPreset and MouseParts.
constexpr std::array<std::string_view, 3> kStyles = {"Keycaps", "Outline",
                                                     "Pill"};
constexpr std::array<std::string_view, 3> kPresets = {"Movement", "Action",
                                                      "Full"};
constexpr std::array<std::string_view, 3> kMouse = {"Off", "Clicks",
                                                    "Movement"};
constexpr std::array<std::string_view, 3> kDevices = {"Auto", "Keys",
                                                      "Controller"};

template <typename Value>
Choice ChoiceOf(std::string_view label,
                const std::array<std::string_view, 3>& options, Value chosen) {
  return {label,
          {options.begin(), options.end()},
          static_cast<std::size_t>(chosen)};
}

Choice SwitchOf(std::string_view label, bool on) {
  return {label, {}, on ? std::size_t{1} : std::size_t{0}};
}

std::uint32_t StatsParts(const Config& config) {
  return (config.fps ? kFpsPart : 0U) | (config.ping ? kPingPart : 0U);
}

void SetStats(Config& config, std::uint32_t parts) {
  config.fps = (parts & kFpsPart) != 0;
  config.ping = (parts & kPingPart) != 0;
}

// Both, if neither was ever on.
std::uint32_t LastParts(const Stack& stack) {
  const std::uint32_t last =
      stack.PartsOf(Item::kStats) & (kFpsPart | kPingPart);
  return last != 0 ? last : kFpsPart | kPingPart;
}

}  // namespace

Switches::Switches(std::shared_ptr<Stack> stack, std::function<void()> wake)
    : stack_(std::move(stack)),
      wake_(std::move(wake)),
      stats_parts_(LastParts(*stack_)) {}

Controls Switches::ForEditor() {
  const auto self = shared_from_this();
  Controls controls;
  controls.toggled = wake_;
  controls.turn = [self](Item item, bool on) { self->Turn(item, on); };
  controls.choices = [self](Item item) { return self->Choices(item); };
  controls.choose = [self](Item item, std::size_t choice, std::size_t option) {
    self->Choose(item, choice, option);
  };
  return controls;
}

void Switches::Add(Change change) {
  {
    const std::lock_guard<std::mutex> guard(lock_);
    change(wanted_);
    waiting_.push_back(std::move(change));
  }
  wake_();
}

std::vector<Switches::Change> Switches::Take() {
  const std::lock_guard<std::mutex> guard(lock_);
  return std::exchange(waiting_, {});
}

void Switches::Note(const Config& now) {
  Config wanted = now;
  {
    const std::lock_guard<std::mutex> guard(lock_);
    for (const Change& change : waiting_) change(wanted);
    wanted_ = wanted;
  }
  const std::uint32_t parts = StatsParts(wanted);
  if (parts != 0) {
    stats_parts_ = parts;
    stack_->SetParts(Item::kStats, parts);
  }
  stack_->SetOn(Item::kLocation, wanted.location);
  stack_->SetOn(Item::kStats, parts != 0);
  stack_->SetOn(Item::kKeys, wanted.keys);
}

Config Switches::Previewed(Config config) const {
  config.location = config.keys = true;
  if (StatsParts(config) == 0) SetStats(config, stats_parts_);
  return config;
}

void Switches::Turn(Item item, bool on) {
  switch (item) {
    case Item::kLocation:
      Add([on](Config& config) { config.location = on; });
      break;
    case Item::kKeys:
      Add([on](Config& config) { config.keys = on; });
      break;
    case Item::kStats:
      Add([parts = on ? stats_parts_.load() : 0U](Config& config) {
        SetStats(config, parts);
      });
      break;
  }
}

std::vector<Choice> Switches::Choices(Item item) const {
  const std::lock_guard<std::mutex> guard(lock_);
  switch (item) {
    case Item::kLocation:
      return {SwitchOf("Country flag", wanted_.location_flag)};
    case Item::kStats:
      return {SwitchOf("Ping", wanted_.ping), SwitchOf("FPS", wanted_.fps)};
    case Item::kKeys:
      return {ChoiceOf("Style", kStyles, wanted_.keys_style),
              ChoiceOf("Keys", kPresets, wanted_.keys_preset),
              ChoiceOf("Mouse", kMouse, wanted_.keys_mouse),
              ChoiceOf("Device", kDevices, wanted_.keys_device)};
  }
  return {};
}

void Switches::Choose(Item item, std::size_t choice, std::size_t option) {
  if (item == Item::kLocation && choice == 0) {
    Add([on = option != 0](Config& config) { config.location_flag = on; });
    return;
  }
  if (item == Item::kStats && choice < 2) {
    Add([choice, on = option != 0](Config& config) {
      (choice == 0 ? config.ping : config.fps) = on;
    });
    const bool any = [this] {
      const std::lock_guard<std::mutex> guard(lock_);
      return StatsParts(wanted_) != 0;
    }();
    // With neither left it is off, which edit mode shows at once.
    if (!any) stack_->Switch(item, false);
    return;
  }
  if (item != Item::kKeys || option >= 3) return;
  Add([choice, option](Config& config) {
    if (choice == 0) config.keys_style = static_cast<KeyStyle>(option);
    if (choice == 1) config.keys_preset = static_cast<KeyPreset>(option);
    if (choice == 2) config.keys_mouse = static_cast<MouseParts>(option);
    if (choice == 3) config.keys_device = static_cast<Device>(option);
  });
}

KeysSettings KeysFrom(const Config& config) {
  KeysSettings keys;
  keys.on = config.keys;
  keys.style = config.keys_style;
  keys.preset = config.keys_preset;
  keys.mouse = config.keys_mouse;
  keys.device = config.keys_device;
  if (config.keys_controller == Controller::kXbox) {
    keys.controller = PadKind::kXbox;
  } else if (config.keys_controller == Controller::kPlayStation) {
    keys.controller = PadKind::kPlayStation;
  }
  return keys;
}

ConfigEdits EditsBetween(const Config& before, const Config& after) {
  using mocktail::runtime::NameFor;
  ConfigEdits edits;
  const auto flag = [&](const char* key, bool was, bool is) {
    if (was != is) edits.emplace_back(key, is ? "true" : "false");
  };
  const auto name = [&](const char* key, const auto& names, auto was, auto is) {
    if (was != is) edits.emplace_back(key, NameFor(names, is));
  };
  flag("overlay.location", before.location, after.location);
  flag("overlay.location_flag", before.location_flag, after.location_flag);
  flag("overlay.fps", before.fps, after.fps);
  flag("overlay.ping", before.ping, after.ping);
  flag("overlay.keys", before.keys, after.keys);
  name("overlay.keys_style", mocktail::runtime::kOverlayKeyStyles,
       before.keys_style, after.keys_style);
  name("overlay.keys_preset", mocktail::runtime::kOverlayKeyPresets,
       before.keys_preset, after.keys_preset);
  name("overlay.keys_mouse", mocktail::runtime::kOverlayKeyMouse,
       before.keys_mouse, after.keys_mouse);
  name("overlay.keys_device", mocktail::runtime::kOverlayKeyDevices,
       before.keys_device, after.keys_device);
  return edits;
}

std::string SaveEdits(const std::filesystem::path& file,
                      const ConfigEdits& edits) {
  std::string error;
  // A save is refused when the file changed after the read. Read it again: the
  // click is the newer change.
  for (int attempt = 0; attempt < kSaveAttempts; ++attempt) {
    const mocktail::runtime::RuntimeConfigText disk =
        mocktail::runtime::ReadRuntimeConfigText(file);
    if (!disk) return disk.error;
    std::string text = disk.text;
    for (const auto& [key, value] : edits) {
      mocktail::runtime::RuntimeConfigEdit edit =
          mocktail::runtime::SetRuntimeConfigString(text, key, value);
      if (!edit) return edit.error;
      text = std::move(edit.text);
    }
    const mocktail::runtime::RuntimeConfigSaveResult saved =
        mocktail::runtime::SaveRuntimeConfigText(file, disk.text, text);
    if (saved) return {};
    error = saved.error;
  }
  return error;
}

}  // namespace nightcap::overlay
