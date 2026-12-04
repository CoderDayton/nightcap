#ifndef NIGHTCAP_PLUGINS_MANIFEST_H_
#define NIGHTCAP_PLUGINS_MANIFEST_H_

#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json.hpp>

#include "plugins/capability.h"
#include "plugins/prefs.h"

namespace nightcap::plugins {

inline constexpr std::size_t kMaxManifestBytes = 64 * 1024;

// F1 to F12 with any of Ctrl, Alt and Shift. Never F11: Nightcap's
// fullscreen key, whatever the modifiers.
struct Hotkey {
  int function_key = 0;
  bool ctrl = false;
  bool alt = false;
  bool shift = false;
  // Written the one way, such as "Ctrl+Shift+F9".
  std::string text;
};

enum class PanelDock { kCenter, kLeft, kRight };

// The interactive panel a plugin offers. Only the user opens it.
struct PanelDeclaration {
  std::string title;
  Hotkey hotkey;
  // The panel hears the arrows, W, A, S, D, Space and Enter.
  bool keys = false;
  PanelDock dock = PanelDock::kCenter;
};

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
  // Hosts net.fetch may reach, lowercase: "api.example.com" or
  // "*.example.org" (subdomains only).
  std::vector<std::string> network;
  std::vector<PrefField> preferences;
  std::optional<PanelDeclaration> panel;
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

// No control characters.
bool IsPlainText(std::string_view text);
// UTF-8 characters, as limits are stated: not bytes.
std::size_t Characters(std::string_view text);
// ASCII only, as host and header names are.
std::string Lowercase(std::string text);

inline constexpr std::size_t kMaxNetworkHosts = 32;

// True when `host` is in `network`, ignoring case.
bool NetworkAllows(const std::vector<std::string>& network,
                   std::string_view host);

// The only hosts any plugin may reach: read-only Roblox APIs, where writing
// needs a credential plugins never get. Plugins can't reach a server of their
// own, so nothing they learn about you can be collected. Checked 2026-12-03
// against Roblox's published specs (prod.docsiteassets.roblox.com/assets/
// en-us/cloud/legacy/<api>/<version>.json): every write on these hosts needs a
// signed-in session.
inline constexpr std::string_view kAllowedHosts[] = {
    "users.roblox.com",  "friends.roblox.com",    "presence.roblox.com",
    "games.roblox.com",  "thumbnails.roblox.com", "groups.roblox.com",
    "badges.roblox.com", "avatar.roblox.com",     "catalog.roblox.com",
    "*.rbxcdn.com",      "discord.com",
};

// Hosts in kAllowedHosts that take only GET and HEAD, so a plugin can't post
// what it knows there (a Discord webhook, say).
inline constexpr std::string_view kReadOnlyHosts[] = {"discord.com"};

// True for a `network` entry inside kAllowedHosts. A wildcard must be one
// of the list's own.
bool IsAllowedHost(std::string_view entry);

// Ids with the plugins each requires first; a cycle falls back to id order.
std::vector<std::string> StartOrder(
    const std::map<std::string, std::vector<std::string>>& requires_by_id);

// `folder_name` is the plugin's directory name; the id must equal it.
ManifestResult ParseManifest(std::string_view text, std::string_view folder_name);

// Reads `<folder>/plugin.json` and checks that the entry is a regular file
// inside the folder once links are followed.
ManifestResult LoadManifest(const std::filesystem::path& folder);

}

#endif
