#include "plugins/manifest.h"

#include <algorithm>
#include <functional>
#include <set>

#include "plugins/core/files.h"

namespace nightcap::plugins {
namespace {

constexpr std::size_t kMaxNameLength = 64;
constexpr std::size_t kMaxAuthorLength = 64;
constexpr std::size_t kMaxDescriptionLength = 300;
constexpr std::size_t kMaxVersionLength = 64;

std::string Quoted(std::string_view text) {
  return "\"" + std::string(text) + "\"";
}

ManifestResult Refuse(std::string message) {
  ManifestResult result;
  result.error = "plugin.json: " + std::move(message);
  return result;
}

bool IsNumber(std::string_view part) {
  if (part.empty() || part.size() > 9) return false;
  if (part.size() > 1 && part[0] == '0') return false;
  return std::all_of(part.begin(), part.end(),
                     [](char c) { return c >= '0' && c <= '9'; });
}

bool IsIdentifierList(std::string_view text) {
  if (text.empty()) return false;
  std::size_t start = 0;
  for (;;) {
    const std::size_t dot = text.find('.', start);
    const std::string_view part = text.substr(start, dot - start);
    if (part.empty()) return false;
    for (char c : part) {
      const bool ok = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') ||
                      (c >= 'A' && c <= 'Z') || c == '-';
      if (!ok) return false;
    }
    if (dot == std::string_view::npos) return true;
    start = dot + 1;
  }
}

// MAJOR.MINOR.PATCH, then an optional -prerelease and +build.
bool IsSemanticVersion(std::string_view version) {
  if (version.empty() || version.size() > kMaxVersionLength) return false;
  std::string_view core = version;
  const std::size_t plus = core.find('+');
  if (plus != std::string_view::npos) {
    if (!IsIdentifierList(core.substr(plus + 1))) return false;
    core = core.substr(0, plus);
  }
  const std::size_t dash = core.find('-');
  if (dash != std::string_view::npos) {
    if (!IsIdentifierList(core.substr(dash + 1))) return false;
    core = core.substr(0, dash);
  }
  const std::size_t first = core.find('.');
  if (first == std::string_view::npos) return false;
  const std::size_t second = core.find('.', first + 1);
  if (second == std::string_view::npos) return false;
  return IsNumber(core.substr(0, first)) &&
         IsNumber(core.substr(first + 1, second - first - 1)) &&
         IsNumber(core.substr(second + 1));
}

// An optional string field, at most `limit` characters of plain text.
bool ReadText(const nlohmann::json& object, const char* key, std::size_t limit,
              std::string* out, std::string* error) {
  const auto found = object.find(key);
  if (found == object.end()) return true;
  if (!found->is_string()) {
    *error = Quoted(key) + " must be a string";
    return false;
  }
  const std::string& text = found->get_ref<const std::string&>();
  if (text.size() > limit || !IsPlainText(text)) {
    *error = Quoted(key) + " must be at most " + std::to_string(limit) +
             " characters with no control characters";
    return false;
  }
  *out = text;
  return true;
}

bool ReadStringArray(const nlohmann::json& object, const char* key,
                     std::vector<std::string>* out, std::string* error) {
  const auto found = object.find(key);
  if (found == object.end()) return true;
  if (!found->is_array()) {
    *error = Quoted(key) + " must be an array of strings";
    return false;
  }
  for (const nlohmann::json& item : *found) {
    if (!item.is_string()) {
      *error = Quoted(key) + " must be an array of strings";
      return false;
    }
    out->push_back(item.get<std::string>());
  }
  return true;
}

// "./src/./main.js" as "src/main.js": the helper keys modules by plain path.
std::string WithoutDotSegments(std::string_view path) {
  std::string out;
  std::size_t start = 0;
  for (;;) {
    const std::size_t slash = path.find('/', start);
    const std::string_view part = path.substr(start, slash - start);
    if (part != ".") {
      if (!out.empty()) out += '/';
      out += part;
    }
    if (slash == std::string_view::npos) return out;
    start = slash + 1;
  }
}

// A DNS name of at least two labels, ending in a label with a letter, so an
// IPv4 address never passes. Local-only names are refused.
bool IsPublicHostName(std::string_view host) {
  if (host.empty() || host.size() > 253) return false;
  std::size_t labels = 0;
  bool letter_in_label = false;
  std::size_t start = 0;
  for (std::size_t at = 0; at <= host.size(); ++at) {
    if (at < host.size() && host[at] != '.') {
      const char c = host[at];
      const bool letter = c >= 'a' && c <= 'z';
      if (!letter && !(c >= '0' && c <= '9') && c != '-') return false;
      letter_in_label = letter_in_label || letter;
      continue;
    }
    const std::string_view label = host.substr(start, at - start);
    if (label.empty() || label.size() > 63 || label.front() == '-' ||
        label.back() == '-') {
      return false;
    }
    ++labels;
    if (at == host.size() && !letter_in_label) return false;
    letter_in_label = false;
    start = at + 1;
  }
  const auto ends_with = [&](std::string_view tail) {
    return host == tail.substr(1) ||
           (host.size() > tail.size() &&
            host.substr(host.size() - tail.size()) == tail);
  };
  return labels >= 2 && !ends_with(".localhost") && !ends_with(".local");
}

constexpr std::size_t kMaxPanelTitleLength = 64;

bool ParseHotkey(const nlohmann::json& value, Hotkey* out, std::string* error) {
  const std::string usage =
      "the panel's hotkey is F1 to F12, with any of Ctrl, Alt and Shift, such "
      "as \"F9\" or \"Ctrl+F9\"";
  if (!value.is_string()) {
    *error = usage;
    return false;
  }
  Hotkey hotkey;
  std::string_view rest = value.get_ref<const std::string&>();
  while (true) {
    const std::size_t plus = rest.find('+');
    const std::string part = Lowercase(std::string(rest.substr(0, plus)));
    if (plus == std::string_view::npos) {
      const bool digits = part.size() >= 2 && part.size() <= 3 && part[0] == 'f' &&
                          std::all_of(part.begin() + 1, part.end(), [](char c) {
                            return c >= '0' && c <= '9';
                          });
      const int number = digits ? std::stoi(part.substr(1)) : 0;
      if (number < 1 || number > 12 || part[1] == '0') {
        *error = usage;
        return false;
      }
      if (number == 11) {
        *error = "the panel's hotkey can't use F11, Nightcap's fullscreen key";
        return false;
      }
      hotkey.function_key = number;
      break;
    }
    bool* modifier = part == "ctrl"    ? &hotkey.ctrl
                     : part == "alt"   ? &hotkey.alt
                     : part == "shift" ? &hotkey.shift
                                       : nullptr;
    if (modifier == nullptr || *modifier) {
      *error = usage;
      return false;
    }
    *modifier = true;
    rest.remove_prefix(plus + 1);
  }
  hotkey.text = std::string(hotkey.ctrl ? "Ctrl+" : "") + (hotkey.alt ? "Alt+" : "") +
                (hotkey.shift ? "Shift+" : "") + "F" +
                std::to_string(hotkey.function_key);
  *out = std::move(hotkey);
  return true;
}

bool ParsePanelDeclaration(const nlohmann::json& panel, const Manifest& manifest,
                           PanelDeclaration* out, std::string* error) {
  if (!panel.is_object()) {
    *error = "\"panel\" must be an object";
    return false;
  }
  if (std::find(manifest.capabilities.begin(), manifest.capabilities.end(),
                Capability::kPanels) == manifest.capabilities.end()) {
    *error = "\"panel\" needs \"panels\" in \"capabilities\"";
    return false;
  }
  for (const auto& item : panel.items()) {
    if (item.key() != "title" && item.key() != "hotkey" && item.key() != "keys" &&
        item.key() != "dock") {
      *error = "\"panel\" has no " + Quoted(item.key()) +
               "; it takes title, hotkey, keys and dock";
      return false;
    }
  }
  PanelDeclaration declaration;
  declaration.title = manifest.name;
  if (const auto title = panel.find("title"); title != panel.end()) {
    if (!title->is_string() || title->get_ref<const std::string&>().empty() ||
        Characters(title->get_ref<const std::string&>()) > kMaxPanelTitleLength ||
        !IsPlainText(title->get_ref<const std::string&>())) {
      *error = "the panel's title must be one line of 1 to 64 characters";
      return false;
    }
    declaration.title = *title;
  }
  const auto hotkey = panel.find("hotkey");
  if (hotkey == panel.end()) {
    *error = "the panel needs a hotkey, such as \"F9\": it's the only way to open it";
    return false;
  }
  if (!ParseHotkey(*hotkey, &declaration.hotkey, error)) return false;
  if (const auto keys = panel.find("keys"); keys != panel.end()) {
    if (!keys->is_boolean()) {
      *error = "the panel's keys must be true or false";
      return false;
    }
    declaration.keys = *keys;
  }
  if (const auto dock = panel.find("dock"); dock != panel.end()) {
    if (*dock == "center") declaration.dock = PanelDock::kCenter;
    else if (*dock == "left") declaration.dock = PanelDock::kLeft;
    else if (*dock == "right") declaration.dock = PanelDock::kRight;
    else {
      *error = "the panel's dock must be \"center\", \"left\" or \"right\"";
      return false;
    }
  }
  *out = std::move(declaration);
  return true;
}

}  // namespace

bool IsPlainText(std::string_view text) {
  return std::none_of(text.begin(), text.end(), [](char c) {
    const auto byte = static_cast<unsigned char>(c);
    return byte < 0x20 || byte == 0x7f;
  });
}

std::size_t Characters(std::string_view text) {
  return static_cast<std::size_t>(std::count_if(text.begin(), text.end(), [](char c) {
    return (static_cast<unsigned char>(c) & 0xc0) != 0x80;
  }));
}

std::string Lowercase(std::string text) {
  for (char& c : text) {
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
  }
  return text;
}

bool IsAllowedHost(std::string_view entry) {
  for (std::string_view allowed : kAllowedHosts) {
    if (entry == allowed) return true;
  }
  if (entry.rfind("*.", 0) == 0) return false;
  static const std::vector<std::string> list(std::begin(kAllowedHosts),
                                             std::end(kAllowedHosts));
  return NetworkAllows(list, entry);
}

bool NetworkAllows(const std::vector<std::string>& network,
                   std::string_view host) {
  const std::string wanted = Lowercase(std::string(host));
  if (wanted.empty()) return false;
  for (const std::string& pattern : network) {
    if (pattern.rfind("*.", 0) == 0) {
      const std::string_view suffix = std::string_view(pattern).substr(1);
      if (wanted.size() > suffix.size() &&
          wanted.compare(wanted.size() - suffix.size(), suffix.size(),
                         suffix) == 0) {
        return true;
      }
    } else if (wanted == pattern) {
      return true;
    }
  }
  return false;
}

std::vector<std::string> StartOrder(
    const std::map<std::string, std::vector<std::string>>& requires_by_id) {
  std::vector<std::string> order;
  std::set<std::string> placed;
  std::set<std::string> visiting;
  std::function<void(const std::string&)> place = [&](const std::string& id) {
    if (placed.count(id) != 0 || visiting.count(id) != 0) return;
    visiting.insert(id);
    for (const std::string& other : requires_by_id.at(id)) {
      if (requires_by_id.count(other) != 0) place(other);
    }
    visiting.erase(id);
    placed.insert(id);
    order.push_back(id);
  };
  for (const auto& [id, required] : requires_by_id) place(id);
  return order;
}

bool IsModulePath(std::string_view path) {
  if (path.empty() || path.front() == '/' || path.size() > 256) return false;
  if (path.size() < 4 || path.substr(path.size() - 3) != ".js") return false;
  if (!IsPlainText(path) || path.find('\\') != std::string_view::npos) {
    return false;
  }
  std::size_t start = 0;
  for (;;) {
    const std::size_t slash = path.find('/', start);
    const std::string_view part = path.substr(start, slash - start);
    if (part.empty() || part == "..") return false;
    if (slash == std::string_view::npos) return true;
    start = slash + 1;
  }
}

bool IsValidPluginId(std::string_view id) {
  if (id.size() < 2 || id.size() > 48) return false;
  if (id.front() == '-' || id.back() == '-') return false;
  if (id.find("--") != std::string_view::npos) return false;
  if (id.substr(0, 8) == "nightcap") return false;
  // These folders sit beside the plugins' and hold every plugin's files.
  if (id == "data" || id == "flags" || id == "prefs") return false;
  return std::all_of(id.begin(), id.end(), [](char c) {
    return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-';
  });
}

ManifestResult ParseManifest(std::string_view text,
                             std::string_view folder_name) {
  if (text.size() > kMaxManifestBytes) {
    return Refuse(std::to_string(text.size()) + " bytes; the limit is " +
                  std::to_string(kMaxManifestBytes) + " bytes");
  }
  const nlohmann::json document =
      nlohmann::json::parse(text.begin(), text.end(), nullptr, false);
  if (document.is_discarded()) return Refuse("not valid JSON");
  if (!document.is_object()) return Refuse("must be a JSON object");

  Manifest manifest;
  std::string error;

  const auto id = document.find("id");
  if (id == document.end() || !id->is_string() ||
      !IsValidPluginId(id->get_ref<const std::string&>())) {
    return Refuse(
        "\"id\" must be 2 to 48 lowercase letters, digits or single hyphens, "
        "not starting with \"nightcap\"");
  }
  manifest.id = id->get<std::string>();
  if (manifest.id != folder_name) {
    return Refuse("\"id\" is " + Quoted(manifest.id) + " but the folder is " +
                  Quoted(folder_name) + "; they must match");
  }

  if (!document.contains("name")) return Refuse("\"name\" is required");
  if (!ReadText(document, "name", kMaxNameLength, &manifest.name, &error)) {
    return Refuse(error);
  }
  if (manifest.name.empty()) return Refuse("\"name\" must not be empty");
  if (!ReadText(document, "author", kMaxAuthorLength, &manifest.author,
                &error) ||
      !ReadText(document, "description", kMaxDescriptionLength,
                &manifest.description, &error) ||
      !ReadText(document, "version", kMaxVersionLength, &manifest.version,
                &error)) {
    return Refuse(error);
  }
  if (document.contains("version") && !IsSemanticVersion(manifest.version)) {
    return Refuse("\"version\" must be a semantic version such as 1.2.0");
  }

  if (const auto entry = document.find("entry"); entry != document.end()) {
    if (!entry->is_string() ||
        !IsModulePath(entry->get_ref<const std::string&>())) {
      return Refuse(
          "\"entry\" must be a relative path to a .js file inside the plugin "
          "folder, without \"..\"");
    }
    manifest.entry = WithoutDotSegments(entry->get_ref<const std::string&>());
    if (manifest.version.empty()) {
      return Refuse("\"version\" is required when there is an \"entry\"");
    }
  }

  std::vector<std::string> names;
  if (!ReadStringArray(document, "capabilities", &names, &error)) {
    return Refuse(error);
  }
  for (const std::string& name : names) {
    const std::optional<Capability> capability = CapabilityNamed(name);
    if (!capability) {
      return Refuse("\"capabilities\" lists unknown capability " + Quoted(name));
    }
    manifest.capabilities.push_back(*capability);
  }
  std::sort(manifest.capabilities.begin(), manifest.capabilities.end());
  manifest.capabilities.erase(
      std::unique(manifest.capabilities.begin(), manifest.capabilities.end()),
      manifest.capabilities.end());
  if (!manifest.capabilities.empty() && !manifest.has_code()) {
    return Refuse(
        "\"capabilities\" need an \"entry\"; a plugin without code can't use "
        "them");
  }

  if (!ReadStringArray(document, "requires", &manifest.requires_plugins,
                       &error)) {
    return Refuse(error);
  }
  for (const std::string& other : manifest.requires_plugins) {
    if (!IsValidPluginId(other) || other == manifest.id) {
      return Refuse("\"requires\" lists " + Quoted(other) +
                    ", which is not another plugin's id");
    }
  }

  std::vector<std::string> network;
  if (!ReadStringArray(document, "network", &network, &error)) {
    return Refuse(error);
  }
  if (network.size() > kMaxNetworkHosts) {
    return Refuse("\"network\" lists " + std::to_string(network.size()) +
                  " hosts; the limit is 32");
  }
  for (std::string& host : network) {
    host = Lowercase(std::move(host));
    const std::string_view name = host.rfind("*.", 0) == 0
                                      ? std::string_view(host).substr(2)
                                      : std::string_view(host);
    if (!IsPublicHostName(name)) {
      return Refuse("\"network\" lists " + Quoted(host) +
                    "; list host names such as \"api.example.com\" or "
                    "\"*.example.com\", without a scheme, port or path. "
                    "Addresses and local names are not allowed");
    }
  }
  const bool fetches =
      std::find(manifest.capabilities.begin(), manifest.capabilities.end(),
                Capability::kNetFetch) != manifest.capabilities.end();
  if (fetches && network.empty()) {
    return Refuse(
        "\"net.fetch\" needs a \"network\" list of the hosts it talks to, "
        "such as [\"api.example.com\"]");
  }
  if (!fetches && !network.empty()) {
    return Refuse("\"network\" needs \"net.fetch\" in \"capabilities\"");
  }
  for (const std::string& host : network) {
    if (!IsAllowedHost(host)) {
      return Refuse("\"network\" lists " + Quoted(host) +
                    ", which plugins can't reach. Plugins may use only "
                    "Roblox's public APIs, such as users.roblox.com, and "
                    "discord.com");
    }
  }
  manifest.network = std::move(network);

  if (const auto preferences = document.find("preferences");
      preferences != document.end()) {
    if (!ParsePreferences(*preferences, &manifest.preferences, &error)) {
      return Refuse(error);
    }
  }
  if (const auto panel = document.find("panel"); panel != document.end()) {
    PanelDeclaration declaration;
    if (!ParsePanelDeclaration(*panel, manifest, &declaration, &error)) {
      return Refuse(error);
    }
    manifest.panel = std::move(declaration);
  }

  static constexpr std::string_view kKnownKeys[] = {
      "id",           "name",     "version",     "author", "description",
      "entry",        "requires", "preferences", "panel",  "capabilities",
      "network"};
  for (const auto& item : document.items()) {
    if (std::find(std::begin(kKnownKeys), std::end(kKnownKeys), item.key()) ==
        std::end(kKnownKeys)) {
      manifest.ignored_keys.push_back(item.key());
    }
  }

  ManifestResult result;
  result.manifest = std::move(manifest);
  return result;
}

ManifestResult LoadManifest(const std::filesystem::path& folder) {
  const std::filesystem::path normal = folder.lexically_normal();
  const std::string folder_name = normal.has_filename()
                                      ? normal.filename().string()
                                      : normal.parent_path().filename().string();
  const files::ReadResult read =
      files::ReadRegularFile(folder / "plugin.json", kMaxManifestBytes);
  if (read.status == files::ReadStatus::kMissing) {
    return Refuse("not found in " + folder.string());
  }
  if (read.status == files::ReadStatus::kError) return Refuse(read.error);

  ManifestResult result = ParseManifest(read.contents, folder_name);
  if (!result.manifest || !result.manifest->has_code()) return result;

  std::error_code code;
  const std::filesystem::path root = std::filesystem::canonical(folder, code);
  const std::filesystem::path entry =
      code ? std::filesystem::path()
           : std::filesystem::canonical(folder / result.manifest->entry, code);
  const std::filesystem::path inside = entry.lexically_relative(root);
  const bool contained = !code && !inside.empty() &&
                         *inside.begin() != ".." && inside != ".";
  if (!contained || !std::filesystem::is_regular_file(entry, code)) {
    return Refuse("\"entry\" " + Quoted(result.manifest->entry) +
                  " is not a file inside the plugin folder");
  }
  return result;
}

}  // namespace nightcap::plugins
