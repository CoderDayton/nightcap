#include "plugins/manifest.h"

#include <algorithm>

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

bool IsPlainText(std::string_view text) {
  return std::none_of(text.begin(), text.end(), [](char c) {
    const auto byte = static_cast<unsigned char>(c);
    return byte < 0x20 || byte == 0x7f;
  });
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

bool IsSafeEntry(std::string_view entry) {
  if (entry.empty() || entry.front() == '/' || entry.size() > 256) return false;
  if (entry.size() < 4 || entry.substr(entry.size() - 3) != ".js") return false;
  if (!IsPlainText(entry) || entry.find('\\') != std::string_view::npos) {
    return false;
  }
  std::size_t start = 0;
  for (;;) {
    const std::size_t slash = entry.find('/', start);
    const std::string_view part = entry.substr(start, slash - start);
    if (part.empty() || part == "..") return false;
    if (slash == std::string_view::npos) return true;
    start = slash + 1;
  }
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

}  // namespace

bool IsValidPluginId(std::string_view id) {
  if (id.size() < 2 || id.size() > 48) return false;
  if (id.front() == '-' || id.back() == '-') return false;
  if (id.find("--") != std::string_view::npos) return false;
  if (id.substr(0, 8) == "nightcap") return false;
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
        !IsSafeEntry(entry->get_ref<const std::string&>())) {
      return Refuse(
          "\"entry\" must be a relative path to a .js file inside the plugin "
          "folder, without \"..\"");
    }
    manifest.entry = entry->get<std::string>();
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

  if (const auto preferences = document.find("preferences");
      preferences != document.end()) {
    if (!preferences->is_array()) return Refuse("\"preferences\" must be an array");
    manifest.preferences = *preferences;
  }
  if (const auto panel = document.find("panel"); panel != document.end()) {
    if (!panel->is_object()) return Refuse("\"panel\" must be an object");
    manifest.panel = *panel;
  }

  static constexpr std::string_view kKnownKeys[] = {
      "id",           "name",     "version",     "author", "description",
      "entry",        "requires", "preferences", "panel",  "capabilities"};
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
