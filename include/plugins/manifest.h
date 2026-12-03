#ifndef NIGHTCAP_PLUGINS_MANIFEST_H_
#define NIGHTCAP_PLUGINS_MANIFEST_H_

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json.hpp>

#include "plugins/capability.h"

namespace nightcap::plugins {

inline constexpr std::size_t kMaxManifestBytes = 64 * 1024;

struct Manifest {
  std::string id;
  std::string name;
  std::string version;
  std::string author;
  std::string description;
  // Relative to the plugin folder. Empty for a data plugin.
  std::string entry;
  std::vector<Capability> capabilities;
  std::vector<std::string> requires_plugins;
  nlohmann::json preferences = nlohmann::json::array();
  nlohmann::json panel;
  // Keys this version does not know. They are logged, not refused.
  std::vector<std::string> ignored_keys;

  bool has_code() const { return !entry.empty(); }
};

struct ManifestResult {
  std::optional<Manifest> manifest;
  std::string error;
};

bool IsValidPluginId(std::string_view id);

// Relative, inside the plugin folder, without "..", ending in .js.
bool IsModulePath(std::string_view path);

// `folder_name` is the plugin's directory name; the id must equal it.
ManifestResult ParseManifest(std::string_view text, std::string_view folder_name);

// Reads `<folder>/plugin.json` and checks that the entry is a regular file
// inside the folder once links are followed.
ManifestResult LoadManifest(const std::filesystem::path& folder);

}

#endif
