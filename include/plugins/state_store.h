#ifndef NIGHTCAP_PLUGINS_STATE_STORE_H_
#define NIGHTCAP_PLUGINS_STATE_STORE_H_

#include <filesystem>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "plugins/capability.h"

// plugins/state.json: what the user decided about each plugin.
namespace nightcap::plugins {

struct PluginState {
  bool enabled = false;
  std::set<Capability> granted;
  // Grant names this version does not know, e.g. after a downgrade. They grant
  // nothing and are written back unchanged.
  std::vector<std::string> unknown_grants;
  std::string consented_version;
  bool hud_hidden = false;

  bool operator==(const PluginState& other) const;
};

using PluginStates = std::map<std::string, PluginState>;

enum class StateStatus { kOk, kMissing, kUnreadable };

struct LoadedState {
  StateStatus status = StateStatus::kMissing;
  PluginStates plugins;
  std::string error;
};

// A missing file is an empty state. An unreadable one is reported, never
// treated as empty.
LoadedState LoadState(const std::filesystem::path& path);

// Under the lock, reads the file, applies `change` and writes the result.
// Refuses without writing when the file on disk is unreadable.
bool UpdateState(const std::filesystem::path& path,
                 const std::function<void(PluginStates&)>& change,
                 std::string* error);

// Replaces an unreadable file with an empty state. Only for an explicit reset.
bool ResetState(const std::filesystem::path& path, std::string* error);

}

#endif
