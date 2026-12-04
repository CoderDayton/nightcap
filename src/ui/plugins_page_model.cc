// json_file.h must precede nlohmann/json.hpp, which the page header includes.
#include "runtime/json_file.h"
#include "ui/plugins_page_model.h"

#include <stdlib.h>

#include <algorithm>
#include <cstdio>
#include <map>
#include <set>
#include <system_error>
#include <utility>

#include "plugins/prefs.h"
#include "ui/plugin_starter.h"
#include "update/zip_archive.h"

namespace mocktail {
namespace ui {
namespace {

namespace fs = std::filesystem;
namespace plugins = nightcap::plugins;
using nlohmann::json;

constexpr std::size_t kMaxImportEntries = 4096;
constexpr std::uintmax_t kMaxImportBytes = std::uintmax_t{64} << 20;
constexpr std::string_view kMacJunk = "__MACOSX/";

// JSON_NOEXCEPTION is on, so a wrong type would abort rather than throw.
std::string StringField(const json& object, const char* key) {
  if (!object.is_object()) return "";
  const auto it = object.find(key);
  return it != object.end() && it->is_string() ? it->get<std::string>() : "";
}

fs::path StatePath(const fs::path& dir) { return dir / "state.json"; }
fs::path PrefsPath(const fs::path& dir, std::string_view id) {
  return dir / "prefs" / (std::string(id) + ".json");
}

PluginStatus StatusFromGame(const std::string& state) {
  if (state == "running") return PluginStatus::kRunning;
  if (state == "starting" || state == "waiting") return PluginStatus::kStarting;
  // "stopped" is also what every plugin reads after a normal quit.
  if (state.empty() || state == "stopped" || state == "disabled" || state == "data" ||
      state == "not-started") {
    return PluginStatus::kOn;
  }
  return PluginStatus::kFailed;
}

std::string FailureText(const std::string& state, const std::string& detail) {
  std::string text = state == "memory-limit"     ? "Went over its memory limit"
                     : state == "run-time-limit" ? "Ran too long without a pause"
                     : state == "cpu-limit"      ? "Used too much CPU"
                                                 : "";
  if (text.empty()) return detail;
  return detail.empty() ? text : text + ": " + detail;
}

// A folder made inside `dir`, whose dot name the game never loads.
std::optional<fs::path> StagingFolder(const fs::path& dir, std::string* error) {
  std::string pattern = (dir / ".import-XXXXXX").string();
  if (mkdtemp(pattern.data()) == nullptr) {
    *error = "can't make a folder in " + dir.string();
    return std::nullopt;
  }
  return fs::path(pattern);
}

bool CopyFolder(const fs::path& from, const fs::path& to, std::string* error) {
  std::size_t entries = 0;
  std::uintmax_t bytes = 0;
  std::error_code code;
  for (fs::recursive_directory_iterator walk(from, code), end; !code && walk != end;
       walk.increment(code)) {
    const fs::path relative = walk->path().lexically_relative(from);
    if (walk->is_symlink(code)) {
      *error = relative.string() + " is a link; plugins can't contain links";
      return false;
    }
    if (++entries > kMaxImportEntries) {
      *error = "the plugin has more than 4096 files";
      return false;
    }
    if (walk->is_directory(code)) {
      fs::create_directories(to / relative, code);
    } else if (walk->is_regular_file(code)) {
      bytes += walk->file_size(code);
      if (bytes > kMaxImportBytes) {
        *error = "the plugin is over 64 MiB";
        return false;
      }
      fs::copy_file(walk->path(), to / relative, code);
    } else {
      *error = relative.string() + " is neither a file nor a folder";
      return false;
    }
    if (code) break;
  }
  if (code) {
    *error = "can't copy the plugin: " + code.message();
    return false;
  }
  return true;
}

bool UnpackZip(const fs::path& zip, const fs::path& to, std::string* error) {
  const update::ZipListResult listed = update::ListZipEntries(zip, kMaxImportEntries + 1);
  if (!listed) {
    *error = "can't read the zip: " + listed.error;
    return false;
  }
  if (listed.entries.size() > kMaxImportEntries) {
    *error = "the zip has more than 4096 files";
    return false;
  }
  // plugin.json at the top, or inside the one folder that holds everything.
  bool at_top = false;
  std::set<std::string> folders;
  for (const update::ZipEntry& entry : listed.entries) {
    if (entry.name.rfind(kMacJunk, 0) == 0) continue;
    if (entry.name == "plugin.json") at_top = true;
    const std::size_t slash = entry.name.find('/');
    folders.insert(slash == std::string::npos ? std::string() : entry.name.substr(0, slash + 1));
  }
  std::string prefix;
  if (!at_top) {
    const bool one_folder = folders.size() == 1 && !folders.begin()->empty();
    const bool has_manifest =
        one_folder && std::any_of(listed.entries.begin(), listed.entries.end(),
                                  [&](const update::ZipEntry& entry) {
                                    return entry.name == *folders.begin() + "plugin.json";
                                  });
    if (!has_manifest) {
      *error = "the zip has no plugin.json, at the top or in one folder";
      return false;
    }
    prefix = *folders.begin();
  }
  std::size_t files = 0;
  if (!update::ExtractZipPrefix(zip, prefix, to, kMaxImportBytes, &files, error)) return false;
  std::error_code ignored;
  fs::remove_all(to / "__MACOSX", ignored);
  return true;
}

}  // namespace

std::string_view PluginStatusLabel(PluginStatus status) {
  switch (status) {
    case PluginStatus::kOff: return "Off";
    case PluginStatus::kOn: return "On";
    case PluginStatus::kStarting: return "Starting";
    case PluginStatus::kRunning: return "Running";
    case PluginStatus::kNeedsApproval: return "Needs approval";
    case PluginStatus::kFailed: break;
  }
  return "Failed";
}

std::string PluginEntry::name() const { return manifest ? manifest->name : id; }

std::vector<plugins::Capability> PluginEntry::undecided() const {
  std::vector<plugins::Capability> out;
  if (!manifest || state.consented_version == manifest->version) return out;
  for (plugins::Capability capability : manifest->capabilities) {
    if (state.granted.count(capability) == 0) out.push_back(capability);
  }
  return out;
}

PluginsDocument::PluginsDocument(fs::path plugins_dir, fs::path storage_dir)
    : plugins_dir_(std::move(plugins_dir)), storage_dir_(std::move(storage_dir)) {}

bool PluginsDocument::Load(std::string* error) {
  plugins_.clear();
  const plugins::LoadedState saved = plugins::LoadState(StatePath(plugins_dir_));
  state_unreadable_ = saved.status == plugins::StateStatus::kUnreadable;
  const runtime::JsonFileReadResult status =
      runtime::ReadJsonObjectFile(plugins_dir_ / "status.json", "status.json");
  json reported = json::object();
  std::error_code status_time_error;
  const fs::file_time_type reported_at =
      fs::last_write_time(plugins_dir_ / "status.json", status_time_error);
  if (status.status == runtime::JsonFileStatus::kReady) {
    const auto it = status.value.find("plugins");
    if (it != status.value.end() && it->is_object()) reported = *it;
  }

  std::map<std::string, PluginEntry> found;
  std::error_code code;
  for (const fs::directory_entry& folder : fs::directory_iterator(plugins_dir_, code)) {
    std::error_code type;
    if (!folder.is_directory(type) || folder.is_symlink(type)) continue;
    PluginEntry entry;
    entry.id = folder.path().filename().string();
    if (!plugins::IsValidPluginId(entry.id)) continue;
    entry.folder = folder.path();
    plugins::ManifestResult loaded = plugins::LoadManifest(folder.path());
    entry.manifest = std::move(loaded.manifest);
    entry.error = std::move(loaded.error);
    if (const auto it = saved.plugins.find(entry.id); it != saved.plugins.end()) {
      entry.state = it->second;
    }
    // Import and Create write a fresh plugin.json, so a report older than it
    // is about a plugin removed earlier under the same id.
    std::error_code time_error;
    const fs::file_time_type arrived =
        fs::last_write_time(folder.path() / "plugin.json", time_error);
    const bool current = !status_time_error && (time_error || reported_at >= arrived);
    const json game = current && reported.contains(entry.id) && reported[entry.id].is_object()
                          ? reported[entry.id]
                          : json::object();
    if (const auto log = game.find("log"); log != game.end() && log->is_array()) {
      for (const json& line : *log) {
        if (line.is_string()) entry.log.push_back(line.get<std::string>());
      }
    }
    if (!entry.manifest) {
      entry.status = PluginStatus::kFailed;
      entry.status_detail = entry.error;
    } else if (!entry.state.enabled) {
      entry.status = PluginStatus::kOff;
    } else {
      // The game runs it either way, so a failure it reported shows first.
      const std::string state = StringField(game, "state");
      entry.status = StatusFromGame(state);
      if (entry.status == PluginStatus::kFailed) {
        entry.status_detail = FailureText(state, StringField(game, "detail"));
      } else if (!entry.undecided().empty()) {
        entry.status = PluginStatus::kNeedsApproval;
      }
    }
    found.emplace(entry.id, std::move(entry));
  }
  for (auto& [id, entry] : found) plugins_.push_back(std::move(entry));
  if (state_unreadable_) {
    *error = "plugins/state.json can't be read, so no plugin runs: " + saved.error;
    return false;
  }
  return true;
}

bool PluginsDocument::ResetState(std::string* error) {
  if (!plugins::ResetState(StatePath(plugins_dir_), error)) return false;
  return Load(error);
}

const PluginEntry* PluginsDocument::Find(std::string_view id) const {
  for (const PluginEntry& entry : plugins_) {
    if (entry.id == id) return &entry;
  }
  return nullptr;
}

bool PluginsDocument::Change(std::string_view id,
                             const std::function<void(plugins::PluginState&)>& change,
                             std::string* error) {
  if (state_unreadable_) {
    *error = "plugins/state.json can't be read; reset it first";
    return false;
  }
  if (Find(id) == nullptr) {
    *error = "there's no plugin " + std::string(id);
    return false;
  }
  const std::string key(id);
  if (!plugins::UpdateState(
          StatePath(plugins_dir_),
          [&](plugins::PluginStates& states) { change(states[key]); }, error)) {
    return false;
  }
  return Load(error);
}

// A plugin landing under an id must not inherit what an old one there had,
// such as after its folder was deleted by hand. An unreadable state.json
// runs nothing, so there's nothing to forget.
bool PluginsDocument::ForgetState(std::string_view id, std::string* error) {
  if (state_unreadable_) return true;
  const std::string key(id);
  return plugins::UpdateState(
      StatePath(plugins_dir_), [&](plugins::PluginStates& states) { states.erase(key); },
      error);
}

bool PluginsDocument::SetEnabled(std::string_view id, bool enabled, std::string* error) {
  return Change(id, [&](plugins::PluginState& state) { state.enabled = enabled; }, error);
}

bool PluginsDocument::SetHudHidden(std::string_view id, bool hidden, std::string* error) {
  return Change(id, [&](plugins::PluginState& state) { state.hud_hidden = hidden; }, error);
}

bool PluginsDocument::Decide(std::string_view id,
                             const std::vector<plugins::Capability>& granted,
                             std::string* error) {
  const PluginEntry* entry = Find(id);
  if (entry == nullptr || !entry->manifest) {
    *error = "there's no working plugin " + std::string(id);
    return false;
  }
  const plugins::Manifest manifest = *entry->manifest;
  return Change(
      id,
      [&](plugins::PluginState& state) {
        for (plugins::Capability capability : manifest.capabilities) {
          if (std::find(granted.begin(), granted.end(), capability) != granted.end()) {
            state.granted.insert(capability);
          } else {
            state.granted.erase(capability);
          }
        }
        state.consented_version = manifest.version;
      },
      error);
}

json PluginsDocument::Preferences(std::string_view id) const {
  const PluginEntry* entry = Find(id);
  if (entry == nullptr || !entry->manifest) return json::object();
  const runtime::JsonFileReadResult stored =
      runtime::ReadJsonObjectFile(PrefsPath(plugins_dir_, id), "preferences");
  std::vector<std::string> fallbacks;
  return plugins::ResolvePreferences(
      entry->manifest->preferences,
      stored.status == runtime::JsonFileStatus::kReady ? stored.value : json::object(),
      &fallbacks);
}

bool PluginsDocument::SetPreference(std::string_view id, std::string_view key,
                                    const json& value, std::string* error) {
  const PluginEntry* entry = Find(id);
  if (entry == nullptr || !entry->manifest) {
    *error = "there's no working plugin " + std::string(id);
    return false;
  }
  const auto& fields = entry->manifest->preferences;
  const auto field = std::find_if(fields.begin(), fields.end(),
                                  [&](const plugins::PrefField& f) { return f.key == key; });
  if (field == fields.end()) {
    *error = entry->name() + " has no preference " + std::string(key);
    return false;
  }
  if (!plugins::FitsPreference(*field, value)) {
    *error = "that value doesn't fit " + field->title;
    return false;
  }
  const fs::path path = PrefsPath(plugins_dir_, id);
  const runtime::JsonFileReadResult stored = runtime::ReadJsonObjectFile(path, "preferences");
  if (stored.status == runtime::JsonFileStatus::kInvalid) {
    *error = path.string() + " can't be read, so it's left as it is: " + stored.error;
    return false;
  }
  json saved = stored.status == runtime::JsonFileStatus::kReady ? stored.value : json::object();
  saved[std::string(key)] = value;
  std::error_code code;
  fs::create_directories(path.parent_path(), code);
  return runtime::WriteJsonFileAtomically(
      path, saved, {"preferences", "the preferences file", ".prefs.tmp."}, error);
}

// The layers ResolvePluginFlags reads for this plugin at launch.
std::vector<std::pair<std::string, std::string>> PluginsDocument::FlagsSetBy(
    std::string_view id) const {
  const PluginEntry* entry = Find(id);
  if (entry == nullptr || !entry->manifest) return {};
  std::map<std::string, std::string> flags;
  const auto add = [&](const fs::path& path) {
    const runtime::JsonFileReadResult read = runtime::ReadJsonObjectFile(path, "flags");
    if (read.status != runtime::JsonFileStatus::kReady) return;
    for (const auto& [name, value] : read.value.items()) {
      flags[name] = value.is_string() ? value.get<std::string>() : value.dump();
    }
  };
  add(entry->folder / "flags.json");
  const auto& asked = entry->manifest->capabilities;
  if (entry->state.granted.count(plugins::Capability::kFlagsWrite) != 0 &&
      std::find(asked.begin(), asked.end(), plugins::Capability::kFlagsWrite) != asked.end()) {
    add(plugins_dir_ / "flags" / (std::string(id) + ".json"));
  }
  return {flags.begin(), flags.end()};
}

std::vector<fs::path> PluginsDocument::RemovedFiles(std::string_view id) const {
  const std::string name = std::string(id) + ".json";
  std::vector<fs::path> out;
  for (const fs::path& path :
       {plugins_dir_ / std::string(id), plugins_dir_ / "prefs" / name,
        plugins_dir_ / "data" / name, plugins_dir_ / "flags" / name,
        storage_dir_ / std::string(id)}) {
    std::error_code code;
    if (fs::exists(fs::symlink_status(path, code))) out.push_back(path);
  }
  return out;
}

// Only called while plugins/<id> doesn't exist, so the plugin itself is never
// among them.
bool PluginsDocument::ClearLeftovers(std::string_view id, std::string* error) const {
  for (const fs::path& path : RemovedFiles(id)) {
    std::error_code code;
    fs::remove_all(path, code);
    if (code) {
      *error = "can't clear what an old " + std::string(id) + " left in " + path.string() +
               ": " + code.message();
      return false;
    }
  }
  return true;
}

bool PluginsDocument::Remove(std::string_view id, std::string* error) {
  if (Find(id) == nullptr || !plugins::IsValidPluginId(id)) {
    *error = "there's no plugin " + std::string(id);
    return false;
  }
  for (const fs::path& path : RemovedFiles(id)) {
    std::error_code code;
    fs::remove_all(path, code);
    if (code) {
      *error = "can't remove " + path.string() + ": " + code.message();
      return false;
    }
  }
  if (!state_unreadable_) {
    const std::string key(id);
    if (!plugins::UpdateState(
            StatePath(plugins_dir_),
            [&](plugins::PluginStates& states) { states.erase(key); }, error)) {
      return false;
    }
  }
  std::string ignored;
  Load(&ignored);
  return true;
}

std::optional<std::string> PluginsDocument::Create(std::string_view name,
                                                   std::string_view id,
                                                   std::string* error) {
  if (!plugins::IsValidPluginId(id)) {
    *error = "an id is 2 to 48 lowercase letters, digits and dashes, and can't be "
             "data, flags or prefs or start with nightcap";
    return std::nullopt;
  }
  if (name.empty() || plugins::Characters(name) > 64 || !plugins::IsPlainText(name)) {
    *error = "a name is 1 to 64 characters on one line";
    return std::nullopt;
  }
  const fs::path target = plugins_dir_ / std::string(id);
  std::error_code code;
  if (fs::exists(fs::symlink_status(target, code))) {
    *error = "a plugin called " + std::string(id) + " is already there";
    return std::nullopt;
  }
  if (!ForgetState(id, error) || !ClearLeftovers(id, error)) return std::nullopt;
  fs::create_directories(plugins_dir_, code);
  const std::optional<fs::path> staging = StagingFolder(plugins_dir_, error);
  if (!staging) return std::nullopt;
  for (const StarterFile& file : PluginStarterFiles()) {
    std::string contents(file.contents);
    if (file.name == "plugin.json") {
      json manifest = json::parse(contents);
      manifest["id"] = std::string(id);
      manifest["name"] = std::string(name);
      contents = manifest.dump(2) + "\n";
    }
    std::FILE* out = std::fopen((*staging / std::string(file.name)).c_str(), "wb");
    const bool written =
        out != nullptr && std::fwrite(contents.data(), 1, contents.size(), out) == contents.size();
    if (out != nullptr) std::fclose(out);
    if (!written) {
      fs::remove_all(*staging, code);
      *error = "can't write " + std::string(file.name);
      return std::nullopt;
    }
  }
  fs::rename(*staging, target, code);
  if (code) {
    *error = "can't make " + target.string() + ": " + code.message();
    std::error_code ignored;
    fs::remove_all(*staging, ignored);
    return std::nullopt;
  }
  std::string ignored;
  Load(&ignored);
  // Its own author wrote the code, so its permissions start granted.
  const PluginEntry* created = Find(id);
  if (created != nullptr && created->manifest) {
    Decide(id, created->manifest->capabilities, &ignored);
  }
  return std::string(id);
}

std::optional<StagedPlugin> PluginsDocument::Stage(const fs::path& source, std::string* error) {
  std::error_code code;
  fs::create_directories(plugins_dir_, code);
  const std::optional<fs::path> staging = StagingFolder(plugins_dir_, error);
  if (!staging) return std::nullopt;
  const auto fail = [&](std::string message) -> std::optional<StagedPlugin> {
    std::error_code ignored;
    fs::remove_all(*staging, ignored);
    *error = std::move(message);
    return std::nullopt;
  };

  std::string unpack_error;
  const bool is_folder = fs::is_directory(source, code);
  if (is_folder ? !CopyFolder(source, *staging, &unpack_error)
                : !UnpackZip(source, *staging, &unpack_error)) {
    return fail(unpack_error);
  }
  const runtime::JsonFileReadResult read =
      runtime::ReadJsonObjectFile(*staging / "plugin.json", "plugin.json");
  if (read.status != runtime::JsonFileStatus::kReady) {
    return fail(read.status == runtime::JsonFileStatus::kMissing
                    ? "there's no plugin.json in it"
                    : read.error);
  }
  const std::string id = StringField(read.value, "id");
  if (!plugins::IsValidPluginId(id)) return fail("its plugin.json has no usable id");
  plugins::ManifestResult parsed = plugins::ParseManifest(read.value.dump(), id);
  if (!parsed.manifest) return fail("its plugin.json: " + parsed.error);
  if (fs::exists(fs::symlink_status(plugins_dir_ / id, code))) {
    return fail("a plugin called " + id + " is already there; remove it first");
  }
  StagedPlugin staged;
  staged.folder = *staging;
  staged.manifest = std::move(*parsed.manifest);
  staged.leftovers = !RemovedFiles(id).empty();
  // The same checks the game makes at launch, so what installs can start.
  if (staged.manifest.has_code()) {
    std::map<std::string, std::string> modules;
    if (std::string modules_error; !plugins::ReadModules(*staging, &modules, &modules_error)) {
      return fail("its code can't be loaded (plugins may have up to 1 MiB of code): " +
                  modules_error);
    }
    if (modules.count(staged.manifest.entry) == 0) {
      return fail("its entry " + staged.manifest.entry + " isn't in it");
    }
    staged.findings = ScanPluginCode(modules);
  }
  const runtime::JsonFileReadResult flags =
      runtime::ReadJsonObjectFile(*staging / "flags.json", "flags.json");
  if (flags.status == runtime::JsonFileStatus::kReady) {
    for (const auto& [name, value] : flags.value.items()) {
      staged.flags.emplace_back(name, value.is_string() ? value.get<std::string>() : value.dump());
    }
  }
  return staged;
}

bool PluginsDocument::Install(const StagedPlugin& staged, std::string* error) {
  const plugins::Manifest& manifest = staged.manifest;
  const fs::path target = plugins_dir_ / manifest.id;
  std::error_code code;
  if (fs::exists(fs::symlink_status(target, code))) {
    *error = "a plugin called " + manifest.id + " is already there; remove it first";
    return false;
  }
  if (state_unreadable_) {
    *error = "plugins/state.json can't be read; reset it first";
    return false;
  }
  if (!ClearLeftovers(manifest.id, error)) return false;
  // Saying yes grants exactly what this version asks for, whatever an old
  // entry for the same id held.
  if (!plugins::UpdateState(
          StatePath(plugins_dir_),
          [&](plugins::PluginStates& states) {
            plugins::PluginState& state = states[manifest.id] = {};
            state.enabled = true;
            state.granted.insert(manifest.capabilities.begin(), manifest.capabilities.end());
            state.consented_version = manifest.version;
          },
          error)) {
    return false;
  }
  fs::rename(staged.folder, target, code);
  if (code) {
    *error = "can't move it into " + target.string() + ": " + code.message();
    // Don't leave it on and granted for a folder someone might copy in later.
    std::string ignored;
    ForgetState(manifest.id, &ignored);
    return false;
  }
  std::string ignored;
  Load(&ignored);
  return true;
}

void PluginsDocument::Discard(const StagedPlugin& staged) {
  std::error_code ignored;
  fs::remove_all(staged.folder, ignored);
}

void ClearStaleStaging(const fs::path& plugins_dir) {
  // Settings may run twice, and the other window's prompt may hold a fresh one.
  const fs::file_time_type cutoff = fs::file_time_type::clock::now() - std::chrono::hours(24);
  std::error_code code;
  for (const fs::directory_entry& entry : fs::directory_iterator(plugins_dir, code)) {
    std::error_code type;
    std::error_code time;
    if (entry.path().filename().string().rfind(".import-", 0) != 0 ||
        !entry.is_directory(type) || entry.is_symlink(type) ||
        entry.last_write_time(time) > cutoff || time) {
      continue;
    }
    std::error_code ignored;
    fs::remove_all(entry.path(), ignored);
  }
}


namespace {

constexpr std::size_t kLongLine = 2000;
constexpr std::size_t kMaxFindings = 20;

bool IdentifierChar(char c) {
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
         c == '_' || c == '$';
}

bool Base64Char(char c) { return IdentifierChar(c) || c == '+' || c == '/' || c == '='; }

// `name` as a whole identifier, not a property (a.name) or part of a longer one.
bool HasIdentifier(std::string_view line, std::string_view name, bool call) {
  for (std::size_t at = line.find(name); at != std::string_view::npos;
       at = line.find(name, at + 1)) {
    if (at > 0 && (IdentifierChar(line[at - 1]) || line[at - 1] == '.')) continue;
    std::size_t end = at + name.size();
    if (end < line.size() && IdentifierChar(line[end])) continue;
    if (!call) return true;
    while (end < line.size() && line[end] == ' ') ++end;
    if (end < line.size() && line[end] == '(') return true;
  }
  return false;
}

bool ImportsQuickJsModule(std::string_view line) {
  if (line.find("import") == std::string_view::npos) return false;
  for (const char* name : {"std", "os", "qjs:std", "qjs:os"}) {
    for (const char quote : {'\'', '"'}) {
      const std::string quoted = std::string(1, quote) + name + quote;
      if (line.find(quoted) != std::string_view::npos) return true;
    }
  }
  return false;
}

std::size_t LongestBase64Run(std::string_view line) {
  std::size_t longest = 0;
  std::size_t run = 0;
  for (const char c : line) {
    run = Base64Char(c) ? run + 1 : 0;
    longest = std::max(longest, run);
  }
  return longest;
}

std::size_t Count(std::string_view line, std::string_view what) {
  std::size_t count = 0;
  for (std::size_t at = line.find(what); at != std::string_view::npos;
       at = line.find(what, at + what.size())) {
    ++count;
  }
  return count;
}

// The first thing on the line a payload would do, or empty.
std::string LineFinding(std::string_view line) {
  const auto has = [&](std::string_view text) { return line.find(text) != std::string_view::npos; };
  if (HasIdentifier(line, "require", true) || has("child_process")) {
    return "loads Node modules, which plugins can't use";
  }
  if (ImportsQuickJsModule(line)) return "imports QuickJS's std or os module, outside the SDK";
  if (HasIdentifier(line, "process", false) && has("process.")) {
    return "reaches for the process outside the sandbox";
  }
  if (HasIdentifier(line, "Deno", false)) return "reaches for Deno, which plugins can't use";
  if (HasIdentifier(line, "XMLHttpRequest", false) || HasIdentifier(line, "WebSocket", false)) {
    return "opens its own network connection instead of net.fetch";
  }
  if (HasIdentifier(line, "SharedArrayBuffer", false)) {
    return "uses shared memory, common in sandbox escapes";
  }
  if (has("/etc/passwd") || has("/proc/") || has(".ssh/")) return "names system files";
  if (has("ROBLOSECURITY")) return "names Roblox's sign-in cookie";
  if (has("/api/webhooks") && (has("discord.com") || has("discordapp.com"))) {
    return "posts to a Discord webhook, a common way to send stolen data";
  }
  if (HasIdentifier(line, "eval", true) || HasIdentifier(line, "Function", true)) {
    return "builds code from text at run time, which hides what runs";
  }
  if (HasIdentifier(line, "atob", true)) return "decodes hidden text";
  if (Count(line, "String.fromCharCode") >= 5) return "builds text from character codes";
  if (LongestBase64Run(line) >= kLongLine) return "carries a long encoded blob";
  if (line.size() > kLongLine) return "has a line over 2000 characters, as packed code does";
  return "";
}

}  // namespace

std::vector<CodeFinding> ScanPluginCode(const std::map<std::string, std::string>& modules) {
  std::vector<CodeFinding> out;
  for (const auto& [file, code] : modules) {
    std::size_t number = 0;
    for (std::size_t start = 0; start <= code.size();) {
      const std::size_t end = std::min(code.find('\n', start), code.size());
      ++number;
      std::string what = LineFinding(std::string_view(code).substr(start, end - start));
      if (!what.empty()) {
        out.push_back({file, number, std::move(what)});
        if (out.size() >= kMaxFindings) return out;
      }
      start = end + 1;
    }
  }
  return out;
}

std::string SuggestPluginId(std::string_view name) {
  std::string id;
  for (const char c : name) {
    const char lower = static_cast<char>(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c);
    if ((lower >= 'a' && lower <= 'z') || (lower >= '0' && lower <= '9')) {
      id += lower;
    } else if (!id.empty() && id.back() != '-') {
      id += '-';
    }
  }
  while (!id.empty() && id.back() == '-') id.pop_back();
  if (id.size() > 48) id.resize(48);
  while (!id.empty() && id.back() == '-') id.pop_back();
  if (id.size() < 2) return "";
  if (!plugins::IsValidPluginId(id)) id = "my-" + id;
  // The prefix can push it past the limit.
  if (id.size() > 48) id.resize(48);
  while (!id.empty() && id.back() == '-') id.pop_back();
  return plugins::IsValidPluginId(id) ? id : "";
}

}
}
