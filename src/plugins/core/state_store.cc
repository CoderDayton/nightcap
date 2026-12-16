#include "plugins/state_store.h"

#include <algorithm>
#include <chrono>

#include <nlohmann/json.hpp>

#include "plugins/core/files.h"
#include "plugins/manifest.h"

namespace nightcap::plugins {
namespace {

constexpr int kFormatVersion = 1;
constexpr std::size_t kMaxStateBytes = 1024 * 1024;
constexpr std::chrono::milliseconds kLockWait{2000};

std::filesystem::path LockPath(const std::filesystem::path& path) {
  return path.string() + ".lock";
}

bool Fail(std::string* error, std::string message) {
  *error = std::move(message);
  return false;
}

bool ParsePlugin(const nlohmann::json& value, PluginState* state,
                 std::string* error) {
  if (!value.is_object()) return Fail(error, "must be an object");
  if (const auto enabled = value.find("enabled"); enabled != value.end()) {
    if (!enabled->is_boolean()) return Fail(error, "\"enabled\" must be true or false");
    state->enabled = enabled->get<bool>();
  }
  if (const auto hidden = value.find("hud_hidden"); hidden != value.end()) {
    if (!hidden->is_boolean()) {
      return Fail(error, "\"hud_hidden\" must be true or false");
    }
    state->hud_hidden = hidden->get<bool>();
  }
  if (const auto version = value.find("consented_version");
      version != value.end()) {
    if (!version->is_string()) {
      return Fail(error, "\"consented_version\" must be a string");
    }
    state->consented_version = version->get<std::string>();
  }
  if (const auto granted = value.find("granted"); granted != value.end()) {
    if (!granted->is_array()) {
      return Fail(error, "\"granted\" must be an array of strings");
    }
    for (const nlohmann::json& name : *granted) {
      if (!name.is_string()) {
        return Fail(error, "\"granted\" must be an array of strings");
      }
      const std::string& text = name.get_ref<const std::string&>();
      if (const std::optional<Capability> capability = CapabilityNamed(text)) {
        state->granted.insert(*capability);
      } else if (std::find(state->unknown_grants.begin(),
                           state->unknown_grants.end(),
                           text) == state->unknown_grants.end()) {
        state->unknown_grants.push_back(text);
      }
    }
  }
  return true;
}

LoadedState Parse(const std::string& text, const std::filesystem::path& path) {
  LoadedState state;
  state.status = StateStatus::kUnreadable;
  const auto unreadable = [&](const std::string& why) {
    state.plugins.clear();
    state.error = path.string() + ": " + why;
    return state;
  };
  const nlohmann::json document =
      nlohmann::json::parse(text, nullptr, false);
  if (document.is_discarded()) return unreadable("not valid JSON");
  if (!document.is_object()) return unreadable("must be a JSON object");
  const auto version = document.find("version");
  if (version == document.end() || !version->is_number_integer()) {
    return unreadable("\"version\" must be a whole number");
  }
  if (version->get<std::int64_t>() != kFormatVersion) {
    return unreadable("written in format " +
                      std::to_string(version->get<std::int64_t>()) +
                      ", which this Nightcap does not read");
  }
  const auto plugins = document.find("plugins");
  if (plugins == document.end() || !plugins->is_object()) {
    return unreadable("\"plugins\" must be an object");
  }
  for (const auto& item : plugins->items()) {
    if (!IsValidPluginId(item.key())) {
      return unreadable("\"" + item.key() + "\" is not a plugin id");
    }
    std::string error;
    if (!ParsePlugin(item.value(), &state.plugins[item.key()], &error)) {
      return unreadable("\"" + item.key() + "\": " + error);
    }
  }
  state.status = StateStatus::kOk;
  return state;
}

std::string Serialize(const PluginStates& plugins) {
  nlohmann::json out = nlohmann::json::object();
  for (const auto& [id, state] : plugins) {
    nlohmann::json granted = nlohmann::json::array();
    for (const Capability capability : state.granted) {
      granted.push_back(std::string(Describe(capability).name));
    }
    for (const std::string& name : state.unknown_grants) granted.push_back(name);
    out[id] = {{"enabled", state.enabled},
               {"granted", std::move(granted)},
               {"consented_version", state.consented_version},
               {"hud_hidden", state.hud_hidden}};
  }
  const nlohmann::json document = {{"version", kFormatVersion},
                                   {"plugins", std::move(out)}};
  return document.dump(2, ' ', false, nlohmann::json::error_handler_t::replace) +
         "\n";
}

}  // namespace

bool PluginState::operator==(const PluginState& other) const {
  return enabled == other.enabled && granted == other.granted &&
         unknown_grants == other.unknown_grants &&
         consented_version == other.consented_version &&
         hud_hidden == other.hud_hidden;
}

LoadedState LoadState(const std::filesystem::path& path) {
  const files::ReadResult read = files::ReadRegularFile(path, kMaxStateBytes);
  if (read.status == files::ReadStatus::kMissing) return {};
  if (read.status == files::ReadStatus::kError) {
    LoadedState state;
    state.status = StateStatus::kUnreadable;
    state.error = read.error;
    return state;
  }
  return Parse(read.contents, path);
}

bool UpdateState(const std::filesystem::path& path,
                 const std::function<void(PluginStates&)>& change,
                 std::string* error) {
  files::ExclusiveLock lock;
  if (!lock.Acquire(LockPath(path), kLockWait, error)) return false;
  LoadedState state = LoadState(path);
  if (state.status == StateStatus::kUnreadable) {
    return Fail(error, state.error + "; not changed until it is fixed or reset");
  }
  change(state.plugins);
  for (const auto& entry : state.plugins) {
    if (!IsValidPluginId(entry.first)) {
      return Fail(error, "\"" + entry.first + "\" is not a plugin id");
    }
  }
  return files::WriteFileAtomically(path, Serialize(state.plugins), 0600, error);
}

bool ResetState(const std::filesystem::path& path, std::string* error) {
  files::ExclusiveLock lock;
  if (!lock.Acquire(LockPath(path), kLockWait, error)) return false;
  return files::WriteFileAtomically(path, Serialize({}), 0600, error);
}

}  // namespace nightcap::plugins
