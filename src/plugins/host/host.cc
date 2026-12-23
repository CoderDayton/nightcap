#include "plugins/host.h"

#include <curl/curl.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <condition_variable>
#include <cstdio>
#include <deque>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <thread>

#include "plugins/capability.h"
#include "plugins/core/files.h"
#include "plugins/host/base64.h"
#include "plugins/host/fetch.h"
#include "plugins/host/launch.h"
#include "plugins/host/plugin_files.h"
#include "plugins/host/work_queue.h"
#include "plugins/launch_layers.h"
#include "plugins/manifest.h"
#include "plugins/state_store.h"
#include "plugins/wire.h"

namespace nightcap::plugins {
namespace {

using Clock = std::chrono::steady_clock;

constexpr std::size_t kOutgoingHighWater = 256 * 1024;
constexpr std::chrono::milliseconds kProbeTimeout{3000};
constexpr std::chrono::milliseconds kStatusInterval{1000};
// Console lines per plugin: a burst, then a steady rate. Enough to debug
// with, not enough to fill a slow disk.
constexpr double kConsoleBurst = 100;
constexpr double kConsolePerSecond = 20;
// The Plugins page shows these from status.json: at most 20 x 240 bytes each.
constexpr std::size_t kRecentConsoleLines = 20;
constexpr std::size_t kRecentConsoleBytes = 240;
constexpr double kRequestBurst = 100;
constexpr double kRequestsPerSecond = 20;
constexpr double kNotifyBurst = 3;
constexpr double kNotifiesPerSecond = 1.0 / 5;
constexpr int kMaxFetchesInFlight = 4;
// How long quitting keeps running calls plugins had already queued.
constexpr std::chrono::seconds kServiceDrain{1};
constexpr std::size_t kMaxDataBytes = 1024 * 1024;
constexpr std::size_t kMaxSubscriptions = 64;
constexpr std::size_t kMaxHudPanels = 2;

bool IsPanelId(std::string_view id) {
  return !id.empty() && id.size() <= 32 &&
         std::all_of(id.begin(), id.end(), [](char c) {
           return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-';
         });
}
constexpr std::size_t kMaxFileReadBytes = 4 * 1024 * 1024;
constexpr std::size_t kMaxPrefsFileBytes = 256 * 1024;

// A token bucket: `burst` at once, refilled at `per_second`.
struct Bucket {
  double tokens;
  Clock::time_point refill = Clock::now();

  bool Take(double burst, double per_second) {
    const Clock::time_point now = Clock::now();
    tokens = std::min(burst, tokens + std::chrono::duration<double>(now - refill)
                                          .count() * per_second);
    refill = now;
    if (tokens < 1) return false;
    tokens -= 1;
    return true;
  }
};

struct Plugin {
  Manifest manifest;
  std::filesystem::path folder;
  std::set<Capability> grant;
  std::map<std::string, std::string> modules;
  // waiting, starting, running, stopped, error, memory-limit, run-time-limit,
  // cpu-limit, disabled, data, invalid.
  std::string state;
  std::string detail;
  std::uint64_t memory_bytes = 0;
  std::uint64_t dropped = 0;
  std::uint64_t sequence = 0;
  std::deque<Event> queue;
  double console_tokens = kConsoleBurst;
  Clock::time_point console_refill = Clock::now();
  std::uint64_t console_dropped = 0;
  std::uint64_t console_unreported = 0;
  std::deque<std::string> recent_console;
  Bucket requests{kRequestBurst};
  Bucket notifies{kNotifyBurst};
  int fetches = 0;
  std::set<std::string> subscriptions;
  std::map<std::string, panel::HudPanel> panels;
  std::uint64_t panels_made = 0;
  // The user hid this plugin's HUD: its panels are kept but never shown.
  bool hud_hidden = false;
  nlohmann::json prefs = nlohmann::json::object();
  // mtime and size of prefs/<id>.json, to notice the Settings window's writes.
  std::pair<std::int64_t, std::int64_t> prefs_stamp{-1, -1};

  bool runnable() const {
    return state == "starting" || state == "running" || state == "waiting";
  }
};

std::string_view ExitState(ExitReason reason) {
  switch (reason) {
    case ExitReason::kStopped: return "stopped";
    case ExitReason::kMemoryLimit: return "memory-limit";
    case ExitReason::kRunLimit: return "run-time-limit";
    case ExitReason::kCpuLimit: return "cpu-limit";
    case ExitReason::kError: break;
  }
  return "error";
}

// A plugin's text, with terminal controls shown rather than obeyed: the log
// reaches the user's terminal.
std::string Printable(std::string_view text) {
  std::string out;
  out.reserve(text.size());
  for (const char c : text) {
    const auto byte = static_cast<unsigned char>(c);
    if ((byte < 0x20 && c != '\n' && c != '\t') || byte == 0x7f) {
      char code[5];
      std::snprintf(code, sizeof(code), "\\x%02x", byte);
      out += code;
    } else {
      out += c;
    }
  }
  return out;
}

// value(key, "") aborts on a non-string: exceptions are off.
std::string TextParam(const nlohmann::json& params, const char* key) {
  const auto found = params.find(key);
  return found != params.end() && found->is_string() ? found->get<std::string>()
                                                     : std::string();
}

bool IsPlainText(const nlohmann::json& value, std::size_t max_characters,
                 bool allow_empty = false) {
  if (!value.is_string()) return false;
  const std::string& text = value.get_ref<const std::string&>();
  if (Characters(text) > max_characters || (!allow_empty && text.empty())) return false;
  return plugins::IsPlainText(std::string_view(text));
}

// "score" or "round.end": what follows "<plugin id>/".
bool IsEventName(std::string_view name) {
  if (name.empty() || name.size() > 64) return false;
  for (std::size_t i = 0; i < name.size(); ++i) {
    const char c = name[i];
    const bool ok = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
                    (i > 0 && (c == '.' || c == '_' || c == '-'));
    if (!ok) return false;
  }
  return true;
}

// Discord fetches presence images from its own servers, so a link elsewhere
// would carry what a plugin knows to a server of its choosing.
bool IsAllowedImageUrl(const std::string& url) {
  if (url.size() > 2048) return false;
  CURLU* parsed = curl_url();
  bool ok = curl_url_set(parsed, CURLUPART_URL, url.c_str(), 0) == CURLUE_OK;
  char* scheme = nullptr;
  char* host = nullptr;
  char* user = nullptr;
  ok = ok && curl_url_get(parsed, CURLUPART_SCHEME, &scheme, 0) == CURLUE_OK &&
       std::string_view(scheme) == "https" &&
       curl_url_get(parsed, CURLUPART_HOST, &host, 0) == CURLUE_OK && IsAllowedHost(host) &&
       curl_url_get(parsed, CURLUPART_USER, &user, 0) != CURLUE_OK;
  curl_free(scheme);
  curl_free(host);
  curl_free(user);
  curl_url_cleanup(parsed);
  return ok;
}

bool IsAssetKey(const std::string& text) {
  if (text.empty() || text.size() > 32) return false;
  return std::all_of(text.begin(), text.end(), [](char c) {
    return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_';
  });
}

// What a plugin may hand Discord as an image.
bool IsImageReference(const nlohmann::json& image) {
  if (!image.is_string()) return false;
  const std::string& text = image.get_ref<const std::string&>();
  return IsAssetKey(text) || (text.size() <= 256 && IsAllowedImageUrl(text));
}

// The params the edition gets, or an error for the plugin.
std::optional<nlohmann::json> NormaliseServiceParams(
    const std::string& method, const nlohmann::json& in, std::string* error) {
  if (method == "notify.send") {
    if (!IsPlainText(in.value("title", nlohmann::json()), 128)) {
      *error = "notify.send: title must be text of 1 to 128 characters";
      return std::nullopt;
    }
    nlohmann::json out = {{"title", in["title"]}, {"body", ""}};
    if (in.contains("body")) {
      if (!in["body"].is_string() || Characters(in["body"].get_ref<const std::string&>()) > 1024) {
        *error = "notify.send: body must be text of at most 1024 characters";
        return std::nullopt;
      }
      out["body"] = in["body"];
    }
    return out;
  }
  if (method == "presence.set") {
    nlohmann::json out = nlohmann::json::object();
    for (const char* key : {"details", "state"}) {
      if (!in.contains(key)) continue;
      if (!IsPlainText(in[key], 128)) {
        *error = std::string("presence.set: ") + key +
                 " must be text of 1 to 128 characters";
        return std::nullopt;
      }
      out[key] = in[key];
    }
    if (out.empty()) {
      *error = "presence.set: give details, state, or both";
      return std::nullopt;
    }
    if (in.contains("image")) {
      const nlohmann::json& image = in["image"];
      if (!IsImageReference(image)) {
        *error = "presence.set: image must be a Discord asset key or an https link to "
                 "*.rbxcdn.com";
        return std::nullopt;
      }
      out["image"] = image;
    }
    if (in.contains("startedAt")) {
      // Up to Number.MAX_SAFE_INTEGER, so the cast below stays defined.
      if (!in["startedAt"].is_number() || in["startedAt"].get<double>() < 0 ||
          in["startedAt"].get<double>() > 9007199254740991.0) {
        *error = "presence.set: startedAt must be a time in milliseconds, "
                 "such as Date.now()";
        return std::nullopt;
      }
      out["startedAt"] = static_cast<std::int64_t>(in["startedAt"].get<double>());
    }
    return out;
  }
  if (method == "config.get" || method == "config.set") {
    const nlohmann::json key = in.value("key", nlohmann::json());
    if (!IsPlainText(key, 128)) {
      *error = method + ": the key must be a setting's name";
      return std::nullopt;
    }
    nlohmann::json out = {{"key", key}};
    if (method == "config.get") return out;
    out["value"] = in.value("value", nlohmann::json());
    const nlohmann::json& value = out["value"];
    if ((key == "integrations.discord_rpc.images.large" ||
         key == "integrations.discord_rpc.images.small") &&
        !value.is_null() && value != "" && value != "{place_icon}" &&
        !IsImageReference(value)) {
      *error =
          "config.set: an image must be empty, {place_icon}, a Discord asset "
          "key or an https link to *.rbxcdn.com";
      return std::nullopt;
    }
    return out;
  }
  return nlohmann::json::object();
}

std::vector<std::string> StartOrderOf(const std::map<std::string, Plugin>& plugins) {
  std::map<std::string, std::vector<std::string>> requires_by_id;
  for (const auto& [id, plugin] : plugins) {
    requires_by_id[id] = plugin.manifest.requires_plugins;
  }
  return StartOrder(requires_by_id);
}

std::pair<std::int64_t, std::int64_t> Stamp(const std::filesystem::path& path) {
  struct stat info {};
  if (stat(path.c_str(), &info) != 0) return {0, 0};
  return {static_cast<std::int64_t>(info.st_mtim.tv_sec) * 1000000000 +
              info.st_mtim.tv_nsec,
          static_cast<std::int64_t>(info.st_size)};
}

// Every key is present. A stored value that fails its field's rules yields
// the default, and its key goes in `fallbacks`.
nlohmann::json ReadPrefs(const std::filesystem::path& path, const Manifest& manifest,
                         std::vector<std::string>* fallbacks) {
  nlohmann::json stored = nlohmann::json::object();
  const auto read = files::ReadRegularFile(path, kMaxPrefsFileBytes);
  if (read.status == files::ReadStatus::kOk) {
    stored = nlohmann::json::parse(read.contents, nullptr, false);
  }
  return ResolvePreferences(manifest.preferences, stored, fallbacks);
}

std::map<std::string, Plugin> FindPlugins(const std::filesystem::path& dir,
                                          std::string* problem) {
  std::map<std::string, Plugin> found;
  const LoadedState state = LoadState(dir / "state.json");
  if (state.status == StateStatus::kUnreadable) {
    *problem = "state.json is unreadable, so no plugin runs: " + state.error;
    return found;
  }
  std::error_code list_error;
  for (const auto& entry :
       std::filesystem::directory_iterator(dir, list_error)) {
    std::error_code type_error;
    if (!entry.is_directory(type_error) || entry.is_symlink(type_error)) {
      continue;
    }
    const std::string id = entry.path().filename().string();
    if (!IsValidPluginId(id)) continue;
    Plugin plugin;
    ManifestResult loaded = LoadManifest(entry.path());
    if (!loaded.manifest) {
      plugin.manifest.id = id;
      plugin.state = "invalid";
      plugin.detail = loaded.error;
      found[id] = std::move(plugin);
      continue;
    }
    plugin.manifest = std::move(*loaded.manifest);
    plugin.folder = entry.path();
    const auto saved = state.plugins.find(id);
    const bool enabled =
        saved != state.plugins.end() && saved->second.enabled;
    if (saved != state.plugins.end()) {
      for (Capability capability : plugin.manifest.capabilities) {
        if (saved->second.granted.count(capability) != 0) {
          plugin.grant.insert(capability);
        }
      }
      plugin.hud_hidden = saved->second.hud_hidden;
    }
    // Grants decide what a running plugin's calls may do, not whether it runs.
    if (!enabled) {
      plugin.state = "disabled";
    } else if (!plugin.manifest.has_code()) {
      plugin.state = "data";
    } else if (std::string error;
               !ReadModules(entry.path(), &plugin.modules, &error)) {
      plugin.state = "invalid";
      plugin.detail = error;
    } else if (plugin.modules.count(plugin.manifest.entry) == 0) {
      // ReadModules skips links, and the helper refuses a start without it.
      plugin.state = "invalid";
      plugin.detail = "\"entry\" " + plugin.manifest.entry +
                      " must be a file, not a link";
    } else {
      plugin.state = "waiting";
    }
    found[id] = std::move(plugin);
  }
  return found;
}

}

struct PluginHost::State {
  HostOptions options;

  mutable std::mutex mutex;
  std::condition_variable changed;
  std::map<std::string, Plugin> plugins;
  std::string helper_state = "not-started";
  std::string layers;
  int helper_starts = 0;
  bool stopping = false;
  bool draining = false;
  bool drained = false;
  bool status_dirty = true;
  // The latest game.phase; a starting plugin gets it first.
  nlohmann::json game_state = {{"phase", "browsing"}};
  // session.roblox and session.ready, once they happen; a starting plugin gets them.
  std::map<std::string, nlohmann::json> session_facts;
  // Bumped per helper start; replies from an older helper are dropped.
  std::uint64_t generation = 0;
  // The plugin whose Discord status is showing, if any.
  std::string presence_owner;
  std::deque<Response> replies;
  std::atomic<bool> cancel_fetches{false};
  // Under `mutex`. Set when the helper has stopped for good.
  std::optional<Clock::time_point> service_deadline;

  host::WorkQueue file_work;
  host::WorkQueue service_work;
  host::WorkQueue fetch_work;

  // Only file_work touches these, until it has stopped.
  // `bytes` is values.dump()'s size, kept from each entry's `"key":value`
  // size so a set never re-serialises the whole document.
  struct DataDoc {
    nlohmann::json values = nlohmann::json::object();
    std::map<std::string, std::size_t> entry_bytes;
    std::size_t bytes = 2;
    bool loaded = false;
    bool dirty = false;
  };

  static std::size_t DumpSize(const nlohmann::json& value) {
    return value
        .dump(-1, ' ', false, nlohmann::json::error_handler_t::replace)
        .size();
  }

  static std::size_t EntrySize(const std::string& key,
                               const nlohmann::json& value) {
    return DumpSize(nlohmann::json(key)) + 1 + DumpSize(value);
  }

  // A comma goes between entries, so the first entry adds none.
  static std::size_t CommaFor(std::size_t entries) {
    return entries > 0 ? 1 : 0;
  }
  std::map<std::string, DataDoc> data_docs;

  int wake_read = -1;
  int wake_write = -1;
  std::thread thread;

  // Only the I/O thread touches these.
  int socket = -1;
  pid_t pid = -1;
  std::string outgoing;
  FrameReader reader;

  void Log(const std::string& line) const {
    if (options.log) {
      options.log(line);
    } else {
      std::fprintf(stderr, "[plugins] %s\n", line.c_str());
    }
  }

  void Wake() const {
    const char byte = 1;
    [[maybe_unused]] const ssize_t ignored = write(wake_write, &byte, 1);
  }

  nlohmann::json StatusLocked() const {
    nlohmann::json out = {
        {"version", 1},
        {"helper",
         {{"state", helper_state}, {"layers", layers}, {"starts", helper_starts}}},
        {"plugins", nlohmann::json::object()}};
    for (const auto& [id, plugin] : plugins) {
      nlohmann::json entry = {{"state", plugin.state},
                              {"dropped_events", plugin.dropped}};
      if (!plugin.detail.empty()) entry["detail"] = plugin.detail;
      if (plugin.memory_bytes != 0) entry["memory_bytes"] = plugin.memory_bytes;
      if (plugin.console_dropped != 0) {
        entry["dropped_console_lines"] = plugin.console_dropped;
      }
      if (!plugin.recent_console.empty()) {
        entry["log"] = plugin.recent_console;
      }
      out["plugins"][id] = std::move(entry);
    }
    return out;
  }

  void WriteStatus() {
    std::string text;
    {
      std::lock_guard<std::mutex> lock(mutex);
      if (!status_dirty) return;
      status_dirty = false;
      text = StatusLocked().dump(2, ' ', false,
                                 nlohmann::json::error_handler_t::replace);
    }
    std::error_code exists_error;
    if (!std::filesystem::is_directory(options.plugins_dir, exists_error)) {
      return;
    }
    std::string error;
    if (!files::WriteFileAtomically(options.plugins_dir / "status.json",
                                    text + "\n", 0600, &error,
                                    /*durable=*/false)) {
      Log("could not write status.json: " + error);
    }
  }

  void Send(const Message& message) { outgoing += EncodeFrame(message); }

  // Under `mutex`. The one way an event reaches a plugin.
  void EnqueueLocked(const std::string& id, Plugin& plugin,
                     std::string_view event, const nlohmann::json& payload) {
    ++plugin.sequence;
    if (plugin.queue.size() >= kEventQueueDepth) {
      ++plugin.dropped;
      status_dirty = true;
      return;
    }
    plugin.queue.push_back(Event{id, std::string(event), plugin.sequence, payload});
  }

  // From any thread.
  void PostReply(std::uint64_t from_generation, Response response) {
    {
      std::lock_guard<std::mutex> lock(mutex);
      if (from_generation != generation) return;
      replies.push_back(std::move(response));
    }
    Wake();
  }

  static Response Ok(const Request& request, nlohmann::json result = nullptr) {
    Response response;
    response.id = request.id;
    response.plugin = request.plugin;
    response.status = ResponseStatus::kOk;
    response.result = std::move(result);
    return response;
  }

  static Response Fail(const Request& request, std::string message) {
    Response response;
    response.id = request.id;
    response.plugin = request.plugin;
    response.status = ResponseStatus::kError;
    response.message = std::move(message);
    return response;
  }

  std::filesystem::path DataPath(const std::string& id) const {
    return options.plugins_dir / "data" / (id + ".json");
  }

  // On file_work.
  DataDoc& Data(const std::string& id) {
    DataDoc& doc = data_docs[id];
    if (!doc.loaded) {
      doc.loaded = true;
      const auto read = files::ReadRegularFile(DataPath(id), kMaxDataBytes);
      if (read.status == files::ReadStatus::kOk) {
        auto parsed = nlohmann::json::parse(read.contents, nullptr, false);
        if (parsed.is_object()) {
          doc.values = std::move(parsed);
          for (const auto& [key, value] : doc.values.items()) {
            const std::size_t size = EntrySize(key, value);
            doc.bytes += CommaFor(doc.entry_bytes.size()) + size;
            doc.entry_bytes[key] = size;
          }
        } else {
          Log(id + ": data/" + id + ".json is unreadable; starting empty and "
              "keeping the old file until the first change");
        }
      }
    }
    return doc;
  }

  // On file_work, or after it has stopped.
  void FlushData() {
    for (auto& [id, doc] : data_docs) {
      if (!doc.dirty) continue;
      std::error_code made;
      std::filesystem::create_directories(DataPath(id).parent_path(), made);
      std::string error;
      if (files::WriteFileAtomically(
              DataPath(id),
              doc.values.dump(-1, ' ', false,
                              nlohmann::json::error_handler_t::replace),
              0600, &error)) {
        doc.dirty = false;
      } else {
        Log(id + ": could not save its data: " + error);
      }
    }
  }

  // Moves queued events into `outgoing`, one plugin at a time. True when
  // every queue is empty.
  bool Fill() {
    std::lock_guard<std::mutex> lock(mutex);
    while (!replies.empty()) {
      Send(replies.front());
      replies.pop_front();
    }
    bool moved = true;
    while (moved && outgoing.size() < kOutgoingHighWater) {
      moved = false;
      for (auto& [id, plugin] : plugins) {
        if (plugin.queue.empty()) continue;
        Send(plugin.queue.front());
        plugin.queue.pop_front();
        moved = true;
      }
    }
    return std::all_of(plugins.begin(), plugins.end(), [](const auto& item) {
      return item.second.queue.empty();
    });
  }

  void Handle(Message& message) {
    if (auto* request = std::get_if<Request>(&message)) {
      HandleRequest(*request);
    } else if (auto* started = std::get_if<Started>(&message)) {
      std::lock_guard<std::mutex> lock(mutex);
      const auto found = plugins.find(started->plugin);
      if (found == plugins.end()) return;
      found->second.state = "running";
      found->second.memory_bytes = started->memory_bytes;
      status_dirty = true;
      Log(started->plugin + " started (" +
          std::to_string(started->memory_bytes / 1024) + " KiB)");
    } else if (auto* exited = std::get_if<Exited>(&message)) {
      std::lock_guard<std::mutex> lock(mutex);
      const auto found = plugins.find(exited->plugin);
      if (found == plugins.end()) return;
      found->second.state = std::string(ExitState(exited->reason));
      found->second.detail = Printable(exited->detail);
      found->second.queue.clear();
      ClearPresenceLocked(found->first, found->second);
      ClosePanelsLocked(found->first, found->second);
      status_dirty = true;
      if (exited->reason != ExitReason::kStopped || !stopping) {
        Log(exited->plugin + " stopped: " + found->second.state +
            (exited->detail.empty() ? "" : ": " + found->second.detail));
      }
    } else if (auto* console = std::get_if<Console>(&message)) {
      if (!TakeConsoleLine(console->plugin)) return;
      std::string text = Printable(console->text);
      for (std::size_t at = text.find('\n'); at != std::string::npos;
           at = text.find('\n', at + 3)) {
        text.replace(at, 1, "\n  ");
      }
      const char* level = console->level == ConsoleLevel::kError  ? "error: "
                          : console->level == ConsoleLevel::kWarn ? "warning: "
                                                                  : "";
      Log(console->plugin + ": " + level + text);
      RememberConsoleLine(console->plugin, level + text);
    }
  }

  void RememberConsoleLine(const std::string& id, std::string line) {
    if (line.size() > kRecentConsoleBytes) {
      // Back off continuation bytes so a character isn't cut in half.
      std::size_t end = kRecentConsoleBytes;
      while (end > 0 && (static_cast<unsigned char>(line[end]) & 0xC0) == 0x80) --end;
      line.resize(end);
    }
    std::lock_guard<std::mutex> lock(mutex);
    const auto found = plugins.find(id);
    if (found == plugins.end()) return;
    std::deque<std::string>& recent = found->second.recent_console;
    recent.push_back(std::move(line));
    if (recent.size() > kRecentConsoleLines) recent.pop_front();
    status_dirty = true;
  }

  bool TakeConsoleLine(const std::string& id) {
    std::lock_guard<std::mutex> lock(mutex);
    const auto found = plugins.find(id);
    if (found == plugins.end()) return false;
    Plugin& plugin = found->second;
    const Clock::time_point now = Clock::now();
    const double seconds =
        std::chrono::duration<double>(now - plugin.console_refill).count();
    plugin.console_refill = now;
    plugin.console_tokens = std::min(
        kConsoleBurst, plugin.console_tokens + seconds * kConsolePerSecond);
    if (plugin.console_tokens >= 1) {
      plugin.console_tokens -= 1;
      return true;
    }
    ++plugin.console_dropped;
    ++plugin.console_unreported;
    status_dirty = true;
    return false;
  }

  void ReportConsoleDrops() {
    std::lock_guard<std::mutex> lock(mutex);
    for (auto& [id, plugin] : plugins) {
      if (plugin.console_unreported == 0) continue;
      Log(id + ": " + std::to_string(plugin.console_unreported) +
          " console lines dropped (over " +
          std::to_string(static_cast<int>(kConsolePerSecond)) + " a second)");
      plugin.console_unreported = 0;
    }
  }

  void HandleRequest(const Request& request) {
    Response response;
    response.id = request.id;
    response.plugin = request.plugin;
    {
      std::lock_guard<std::mutex> lock(mutex);
      const auto found = plugins.find(request.plugin);
      if (found == plugins.end() || !found->second.runnable()) return;
      const MethodInfo* method = FindMethod(request.method);
      if (method == nullptr) {
        response.status = ResponseStatus::kError;
        response.message = "no method named \"" + request.method + "\"";
      } else if (method->capability &&
                 found->second.grant.count(*method->capability) == 0) {
        response.status = ResponseStatus::kDenied;
        response.capability = *method->capability;
      } else if (!found->second.requests.Take(kRequestBurst, kRequestsPerSecond)) {
        response.status = ResponseStatus::kError;
        response.message = request.method +
                           ": too many requests; the limit is 100 at once and "
                           "20 a second";
      } else if (auto answer = DispatchLocked(request, found->second)) {
        response = std::move(*answer);
      } else {
        return;  // A worker replies.
      }
    }
    Send(response);
  }

  // Under `mutex`. An answer now, or nullopt when a worker will reply.
  std::optional<Response> DispatchLocked(const Request& request, Plugin& plugin) {
    const std::string& method = request.method;
    const nlohmann::json& params = request.params;
    const std::uint64_t from = generation;
    if (method == "game.state") return Ok(request, game_state);
    if (method == "account.get") {
      return Ok(request, options.account_user_id > 0
                             ? nlohmann::json{{"userId", options.account_user_id}}
                             : nlohmann::json(nullptr));
    }
    if (method == "events.publish") return PublishFromLocked(request);
    if (method == "events.subscribe") {
      const std::string event = TextParam(params, "event");
      const std::size_t slash = event.find('/');
      if (slash == std::string::npos ||
          !IsValidPluginId(std::string_view(event).substr(0, slash)) ||
          !IsEventName(std::string_view(event).substr(slash + 1))) {
        return Fail(request, "events.on: \"" + event +
                                 "\" is not an event; name one as "
                                 "\"<plugin id>/<name>\", such as \"snake/score\"");
      }
      if (plugin.subscriptions.size() >= kMaxSubscriptions &&
          plugin.subscriptions.count(event) == 0) {
        return Fail(request, "events.on: a plugin listens to at most " +
                                 std::to_string(kMaxSubscriptions) +
                                 " events");
      }
      plugin.subscriptions.insert(event);
      return Ok(request);
    }
    if (method == "flags.list") return Ok(request, options.flags);
    if (method == "flags.get") {
      const nlohmann::json name = params.value("name", nlohmann::json());
      if (!name.is_string()) return Fail(request, "flags.get: the name must be text");
      const auto found = options.flags.find(name.get_ref<const std::string&>());
      return Ok(request, found == options.flags.end() ? nlohmann::json() : *found);
    }
    if (method.rfind("data.", 0) == 0 || method == "files.read" ||
        method.rfind("storage.", 0) == 0 || method == "flags.set") {
      const std::filesystem::path folder = plugin.folder;
      file_work.Post([this, request, from, folder] {
        PostReply(from, HandleFileWork(request, folder));
      });
      return std::nullopt;
    }
    if (method == "net.fetch") {
      std::string error;
      auto fetch = host::ParseFetchRequest(params, &error);
      if (!fetch) return Fail(request, error);
      if (plugin.fetches >= kMaxFetchesInFlight) {
        return Fail(request, "net.fetch: at most 4 requests at once");
      }
      ++plugin.fetches;
      host::FetchOptions fetch_options;
      fetch_options.user_agent = "Nightcap-plugin/" + request.plugin;
      fetch_options.cancel = &cancel_fetches;
      fetch_options.allow_loopback = options.fetch_allow_loopback;
      fetch_options.allow_any_port = options.fetch_allow_any_port;
      fetch_options.ca_file = options.fetch_ca_file;
      fetch_options.connect_to = options.fetch_connect_to;
      fetch_work.Post([this, request, from, fetch = std::move(*fetch), fetch_options] {
        const host::FetchResponse got = host::Fetch(fetch, fetch_options);
        {
          std::lock_guard<std::mutex> lock(mutex);
          const auto found = plugins.find(request.plugin);
          // A restart zeroed the count; this fetch is not in the new one.
          if (from == generation && found != plugins.end() &&
              found->second.fetches > 0) {
            --found->second.fetches;
          }
        }
        if (!got.ok) {
          PostReply(from, Fail(request, "net.fetch: " + got.error));
          return;
        }
        nlohmann::json headers = nlohmann::json::object();
        for (const auto& [name, value] : got.headers) headers[name] = value;
        PostReply(from, Ok(request, {{"status", got.status},
                                     {"headers", std::move(headers)},
                                     {"base64", host::EncodeBase64(got.body)}}));
      });
      return std::nullopt;
    }
    if (method == "notify.send" || method == "media.now" ||
        method == "presence.set" || method == "presence.clear" ||
        method.rfind("config.", 0) == 0) {
      if (!options.service) return Fail(request, method + " is not available here");
      std::string error;
      auto normal = NormaliseServiceParams(method, params, &error);
      if (!normal) return Fail(request, error);
      // A bad call costs nothing.
      if (method == "notify.send" &&
          !plugin.notifies.Take(kNotifyBurst, kNotifiesPerSecond)) {
        return Fail(request, "notify.send: at most 3 at once, then one every "
                             "5 seconds");
      }
      ServiceCall call{request.plugin, plugin.manifest.name, method,
                       std::move(*normal)};
      service_work.Post([this, request, from, call = std::move(call)] {
        // A setting being saved is never dropped.
        if (call.method != "presence.clear" && call.method != "config.set") {
          std::lock_guard<std::mutex> lock(mutex);
          if (service_deadline && Clock::now() > *service_deadline) return;
        }
        // Plugins share one status; only the one that set it may clear it.
        // Checked here, after any set this plugin queued before the clear.
        if (call.method == "presence.clear") {
          bool owner = false;
          {
            std::lock_guard<std::mutex> lock(mutex);
            owner = presence_owner == call.plugin;
          }
          if (!owner) {
            PostReply(from, Ok(request, nullptr));
            return;
          }
        }
        const ServiceReply reply = options.service(call);
        if (reply.error.empty() && call.method.rfind("presence.", 0) == 0) {
          NotePresence(call, from);
        }
        PostReply(from, reply.error.empty()
                            ? Ok(request, reply.result)
                            : Fail(request, MethodError(call.method, reply.error)));
      });
      return std::nullopt;
    }
    if (method == "panel.hud" || method == "panel.update" ||
        method == "panel.close") {
      if (options.panels == nullptr) {
        return Fail(request, method + " is not available here");
      }
      return PanelLocked(request, plugin);
    }
    return Fail(request, method + " is not available yet");
  }

  // Under `mutex`.
  Response PanelLocked(const Request& request, Plugin& plugin) {
    const std::string& method = request.method;
    std::string id = TextParam(request.params, "id");
    std::string error;
    if (method == "panel.hud") {
      auto parsed = panel::ParseHudPanel(request.params, &error);
      if (!parsed) return Fail(request, error);
      if (plugin.panels.count(id) == 0) {
        if (!id.empty() && !IsPanelId(id)) {
          return Fail(request, "panel.hud: the id must be 1 to 32 lowercase "
                               "letters, digits or \"-\"");
        }
        if (plugin.panels.size() >= kMaxHudPanels) {
          return Fail(request, "panel.hud: a plugin shows at most " +
                                   std::to_string(kMaxHudPanels) +
                                   " HUD panels");
        }
        while (id.empty() || plugin.panels.count(id) != 0) {
          id = "hud-" + std::to_string(++plugin.panels_made);
        }
      }
      const panel::HudPanel& shown = plugin.panels[id] = std::move(*parsed);
      ShowPanelLocked(request.plugin, plugin, id, shown);
      return Ok(request, {{"id", id}});
    }
    const auto found = plugin.panels.find(id);
    if (found == plugin.panels.end()) {
      return Fail(request, method + ": there is no panel \"" + id + "\"");
    }
    if (method == "panel.close") {
      if (!plugin.hud_hidden) options.panels->Close(request.plugin, id);
      plugin.panels.erase(found);
      return Ok(request);
    }
    if (!panel::UpdateHudPanel(&found->second, request.params, &error)) {
      return Fail(request, error);
    }
    ShowPanelLocked(request.plugin, plugin, id, found->second);
    return Ok(request);
  }

  void ShowPanelLocked(const std::string& plugin_id, const Plugin& plugin,
                       const std::string& id, const panel::HudPanel& shown) {
    if (plugin.hud_hidden) return;
    options.panels->Show(plugin_id, plugin.manifest.name, id, shown);
  }

  // Under `mutex`.
  void ClosePanelsLocked(const std::string& plugin_id, Plugin& plugin) {
    if (options.panels != nullptr && !plugin.hud_hidden) {
      for (const auto& [id, shown] : plugin.panels) {
        options.panels->Close(plugin_id, id);
      }
    }
    plugin.panels.clear();
  }

  static std::string MethodError(const std::string& method,
                                 const std::string& error) {
    return method + ": " + error;
  }

  // Under `mutex`. Delivers `<id>/<name>` to every subscriber.
  Response PublishFromLocked(const Request& request) {
    const std::string name = TextParam(request.params, "name");
    if (!IsEventName(name)) {
      return Fail(request, "events.publish: \"" + name +
                               "\" is not an event name; use lowercase "
                               "letters, digits, \".\", \"_\" or \"-\"");
    }
    const nlohmann::json payload =
        request.params.value("payload", nlohmann::json());
    if (payload.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace)
            .size() > kMaxEventPayloadBytes) {
      return Fail(request, "events.publish: the payload is over 16 KiB");
    }
    const std::string event = request.plugin + "/" + name;
    for (auto& [id, plugin] : plugins) {
      if (plugin.state != "starting" && plugin.state != "running") continue;
      if (plugin.subscriptions.count(event) == 0 ||
          plugin.grant.count(Capability::kEventsSubscribe) == 0) {
        continue;
      }
      EnqueueLocked(id, plugin, event, payload);
    }
    Wake();
    return Ok(request);
  }

  // On file_work. The plugin's own layer, applied at the next launch.
  Response SetFlag(const Request& request) {
    const nlohmann::json name = request.params.value("name", nlohmann::json());
    if (!name.is_string() || !IsFlagName(name.get_ref<const std::string&>())) {
      return Fail(request, "flags.set: " + name.dump() + " is not a flag name");
    }
    const nlohmann::json value = request.params.value("value", nlohmann::json());
    if (!value.is_null() && !FlagValueText(value)) {
      return Fail(request, "flags.set: the value must be text, true or false, or a "
                           "whole number");
    }
    const std::filesystem::path path =
        options.plugins_dir / "flags" / (request.plugin + ".json");
    nlohmann::json layer = nlohmann::json::object();
    const auto read = files::ReadRegularFile(path, kMaxFlagLayerBytes);
    if (read.status == files::ReadStatus::kError) {
      return Fail(request, "flags.set: " + read.error);
    }
    if (read.status == files::ReadStatus::kOk) {
      auto parsed = nlohmann::json::parse(read.contents, nullptr, false);
      if (parsed.is_object()) {
        layer = std::move(parsed);
      } else {
        Log(request.plugin + ": flags/" + request.plugin +
            ".json was unreadable; it starts again from this flag");
      }
    }
    // One bad entry would skip the whole layer at launch.
    for (auto entry = layer.begin(); entry != layer.end();) {
      if (IsFlagName(entry.key()) && FlagValueText(entry.value())) {
        ++entry;
        continue;
      }
      Log(request.plugin + ": dropped " + entry.key() + " from flags/" +
          request.plugin + ".json; it is not a flag Roblox can read");
      entry = layer.erase(entry);
    }
    if (value.is_null()) {
      layer.erase(name.get_ref<const std::string&>());
    } else {
      layer[name.get_ref<const std::string&>()] = value;
    }
    const std::string text = layer.dump();
    if (layer.size() > kMaxFlagsPerLayer || text.size() > kMaxFlagLayerBytes) {
      return Fail(request, "flags.set: at most " + std::to_string(kMaxFlagsPerLayer) +
                               " flags and 256 KiB per plugin");
    }
    std::error_code made;
    std::filesystem::create_directories(path.parent_path(), made);
    std::string error;
    if (!files::WriteFileAtomically(path, text, 0600, &error)) {
      return Fail(request, "flags.set: " + error);
    }
    return Ok(request);
  }

  // On file_work: data, files, storage and flags.set, in order per plugin.
  Response HandleFileWork(const Request& request,
                          const std::filesystem::path& folder) {
    const std::string& method = request.method;
    const nlohmann::json& params = request.params;
    if (method == "flags.set") return SetFlag(request);
    if (method.rfind("data.", 0) == 0) {
      DataDoc& doc = Data(request.plugin);
      if (method == "data.all") return Ok(request, doc.values);
      const nlohmann::json key = params.value("key", nlohmann::json());
      if (!key.is_string() || key.get_ref<const std::string&>().empty() ||
          key.get_ref<const std::string&>().size() > 256) {
        return Fail(request, method + ": the key must be text of 1 to 256 "
                                      "characters");
      }
      const std::string& name = key.get_ref<const std::string&>();
      if (method == "data.get") {
        const auto found = doc.values.find(name);
        return Ok(request, found == doc.values.end() ? nlohmann::json()
                                                     : *found);
      }
      const auto old = doc.entry_bytes.find(name);
      // Without this entry: its own size, and a comma if others remain.
      std::size_t without = doc.bytes;
      if (old != doc.entry_bytes.end()) {
        without -= old->second + CommaFor(doc.entry_bytes.size() - 1);
      }
      if (method == "data.delete") {
        if (old != doc.entry_bytes.end()) {
          doc.values.erase(name);
          doc.entry_bytes.erase(old);
          doc.bytes = without;
          doc.dirty = true;
        }
        return Ok(request);
      }
      nlohmann::json value = params.value("value", nlohmann::json());
      const std::size_t size = EntrySize(name, value);
      const std::size_t others =
          doc.entry_bytes.size() - (old != doc.entry_bytes.end() ? 1 : 0);
      const std::size_t next = without + CommaFor(others) + size;
      if (next > kMaxDataBytes) {
        return Fail(request, "data.set: the data would be over 1 MiB");
      }
      doc.values[name] = std::move(value);
      doc.entry_bytes[name] = size;
      doc.bytes = next;
      doc.dirty = true;
      return Ok(request);
    }

    const std::string path = TextParam(params, "path");
    if (method == "files.read") {
      const host::FileRead read =
          host::ReadInside(folder, path, kMaxFileReadBytes);
      if (read.missing) return Ok(request, {{"missing", true}});
      if (!read.ok) return Fail(request, "files.read: " + read.error);
      return Ok(request, {{"base64", host::EncodeBase64(read.contents)}});
    }

    if (options.storage_dir.empty()) {
      return Fail(request, method + " is not available here");
    }
    const std::filesystem::path root = options.storage_dir / request.plugin;
    std::string error;
    if (method == "storage.list") {
      auto entries = host::ListInside(root, path, &error);
      if (!entries) return Fail(request, "storage.list: " + error);
      nlohmann::json out = nlohmann::json::array();
      for (const host::Entry& entry : *entries) {
        out.push_back({{"name", entry.name},
                       {"directory", entry.directory},
                       {"size", entry.size}});
      }
      return Ok(request, std::move(out));
    }
    if (!host::IsInsidePath(path)) {
      return Fail(request, method + ": \"" + path +
                               "\" must be a relative path without \"..\"");
    }
    if (method == "storage.read") {
      const host::FileRead read = host::ReadInside(root, path, kMaxFileReadBytes);
      if (read.missing) return Ok(request, {{"missing", true}});
      if (!read.ok) return Fail(request, "storage.read: " + read.error);
      return Ok(request, {{"base64", host::EncodeBase64(read.contents)}});
    }
    if (method == "storage.delete") {
      if (!host::DeleteInside(root, path, &error)) {
        return Fail(request, "storage.delete: " + error);
      }
      return Ok(request);
    }
    // storage.write
    const nlohmann::json base64 = params.value("base64", nlohmann::json());
    const nlohmann::json text = params.value("text", nlohmann::json());
    std::string contents;
    if (text.is_string()) {
      contents = text.get<std::string>();
    } else if (base64.is_string()) {
      auto decoded = host::DecodeBase64(base64.get_ref<const std::string&>());
      if (!decoded) return Fail(request, "storage.write: bad bytes");
      contents = std::move(*decoded);
    } else {
      return Fail(request, "storage.write: write text or bytes");
    }
    std::uint64_t existing = 0;
    // A missing folder may hide several missing parents: charge one entry
    // per path part, which overcounts only near the limit.
    std::uint64_t added =
        1 + static_cast<std::uint64_t>(std::count(path.begin(), path.end(), '/'));
    const std::size_t slash = path.rfind('/');
    if (auto siblings = host::ListInside(
            root, slash == std::string::npos ? "" : path.substr(0, slash),
            &error)) {
      added = 1;
      const std::string leaf =
          slash == std::string::npos ? path : path.substr(slash + 1);
      for (const host::Entry& entry : *siblings) {
        if (entry.name == leaf && !entry.directory) {
          existing = entry.size;
          added = 0;
        }
      }
    }
    const host::Usage usage = host::UsageOf(root);
    if (usage.entries + added > options.storage_entry_limit) {
      return Fail(request, "storage.write: storage holds at most " +
                               std::to_string(options.storage_entry_limit) +
                               " files and folders per plugin");
    }
    const std::uint64_t used = usage.bytes;
    if (used - std::min(used, existing) + contents.size() >
        options.storage_limit_bytes) {
      return Fail(request, "storage.write: storage is limited to " +
                               std::to_string(options.storage_limit_bytes >> 20) +
                               " MiB per plugin, and " +
                               std::to_string(used >> 20) + " MiB is used");
    }
    if (!host::WriteInside(root, path, contents, &error)) {
      return Fail(request, "storage.write: " + error);
    }
    return Ok(request);
  }

  void Session() {
    reader = FrameReader();
    outgoing.clear();
    fcntl(socket, F_SETFL, fcntl(socket, F_GETFL) | O_NONBLOCK);
    {
      std::lock_guard<std::mutex> lock(mutex);
      for (const std::string& id : StartOrderOf(plugins)) {
        Plugin& plugin = plugins[id];
        if (plugin.state != "waiting") continue;
        for (const std::string& other : plugin.manifest.requires_plugins) {
          const auto required = plugins.find(other);
          if (required == plugins.end() || !required->second.runnable()) {
            Log(id + " requires " + other + ", which is not running");
          }
        }
        std::vector<std::string> fallbacks;
        const std::filesystem::path prefs_path =
            options.plugins_dir / "prefs" / (id + ".json");
        plugin.prefs = ReadPrefs(prefs_path, plugin.manifest, &fallbacks);
        plugin.prefs_stamp = Stamp(prefs_path);
        for (const std::string& key : fallbacks) {
          Log(id + ": preference \"" + key +
              "\" no longer fits, so it uses the default");
        }
        plugins::Start start;
        start.prefs = plugin.prefs;
        start.plugin = id;
        start.entry = plugin.manifest.entry;
        start.modules = plugin.modules;
        start.memory_limit_bytes = options.memory_limit_bytes;
        start.run_limit_ms = options.run_limit_ms;
        start.edition = options.edition;
        start.version = options.version;
        const std::string frame = EncodeFrame(start);
        if (frame.empty()) {
          plugin.state = "invalid";
          plugin.detail = "the code is too large to send";
          continue;
        }
        outgoing += frame;
        plugin.state = "starting";
        // No race at start: where the user is now comes first.
        if (plugin.grant.count(Capability::kGameRead) != 0) {
          EnqueueLocked(id, plugin, "game.phase", game_state);
        }
        for (const auto& [event, payload] : session_facts) {
          EnqueueLocked(id, plugin, event, payload);
        }
      }
      status_dirty = true;
    }
    Clock::time_point next_status = Clock::now();
    bool stops_sent = false;
    for (;;) {
      bool draining_now = false;
      {
        std::lock_guard<std::mutex> lock(mutex);
        if (stopping) return;
        draining_now = draining;
      }
      const bool queues_empty = Fill();
      // The drain: queued events first, then a stop per plugin, then wait
      // for every plugin to report that it exited.
      if (draining_now && queues_empty) {
        std::lock_guard<std::mutex> lock(mutex);
        bool running = false;
        for (const auto& [id, plugin] : plugins) {
          if (plugin.state != "starting" && plugin.state != "running") continue;
          running = true;
          if (!stops_sent) Send(plugins::Stop{id});
        }
        stops_sent = true;
        if (!running && !drained) {
          drained = true;
          changed.notify_all();
        }
      }
      pollfd watched[2] = {
          {socket, static_cast<short>(POLLIN | (outgoing.empty() ? 0 : POLLOUT)),
           0},
          {wake_read, POLLIN, 0}};
      const auto wait = std::chrono::duration_cast<std::chrono::milliseconds>(
          next_status - Clock::now());
      const int ready =
          poll(watched, 2, static_cast<int>(std::max<long long>(0, wait.count())));
      if (ready < 0 && errno != EINTR) return;
      if (ready > 0 && (watched[1].revents & POLLIN) != 0) {
        char drain[256];
        while (read(wake_read, drain, sizeof(drain)) > 0) {
        }
      }
      if (ready > 0 && (watched[0].revents & POLLOUT) != 0) {
        const ssize_t sent = send(socket, outgoing.data(), outgoing.size(),
                                  MSG_DONTWAIT | MSG_NOSIGNAL);
        if (sent > 0) {
          outgoing.erase(0, static_cast<std::size_t>(sent));
        } else if (sent < 0 && errno != EAGAIN && errno != EINTR) {
          return;
        }
      }
      if (ready > 0 && (watched[0].revents & (POLLIN | POLLHUP | POLLERR)) != 0) {
        char buffer[64 * 1024];
        const ssize_t got = read(socket, buffer, sizeof(buffer));
        if (got == 0 || (got < 0 && errno != EAGAIN && errno != EINTR)) return;
        if (got > 0) reader.Append(buffer, static_cast<std::size_t>(got));
        while (auto frame = reader.Next()) {
          std::string error;
          auto message = DecodeMessage(*frame, &error);
          if (!message) {
            Log("bad message from the helper: " + error);
            continue;
          }
          Handle(*message);
        }
        if (reader.failed()) {
          Log("the helper sent an oversized frame");
          return;
        }
      }
      if (Clock::now() >= next_status) {
        ReportConsoleDrops();
        WatchPrefs();
        file_work.Post([this] { FlushData(); });
        WriteStatus();
        next_status = Clock::now() + kStatusInterval;
      }
    }
  }

  void Run() {
    std::string problem;
    auto found = FindPlugins(options.plugins_dir, &problem);
    if (!problem.empty()) Log(problem);
    std::size_t runnable = 0;
    {
      std::lock_guard<std::mutex> lock(mutex);
      plugins = std::move(found);
      for (const auto& [id, plugin] : plugins) {
        if (plugin.state == "waiting") ++runnable;
        if (plugin.state == "invalid") Log(id + " is invalid: " + plugin.detail);
      }
      helper_state = runnable == 0 ? "not-needed" : "starting";
      status_dirty = true;
    }
    if (runnable == 0) {
      WriteStatus();
      return;
    }
    file_work.Start(1);
    service_work.Start(1);
    fetch_work.Start(kMaxFetchesInFlight);

    std::vector<std::string> command = {options.helper.string()};
    std::string layers_text = "seccomp + quickjs + broker";
    std::string note;
    if (host::InFlatpak(options.environment)) {
      note = " (Flatpak: no bwrap)";
    } else if (options.use_bwrap) {
      const auto bwrap = host::FindOnPath("bwrap", options.environment);
      std::string error;
      if (!bwrap) {
        note = " (bwrap not found)";
      } else if (auto wrapped = host::BwrapCommand(*bwrap, options.helper);
                 host::Probe(wrapped, options.environment, kProbeTimeout,
                             &error, {wake_read, [this] {
                               std::lock_guard<std::mutex> lock(mutex);
                               return stopping;
                             }})) {
        command = std::move(wrapped);
        layers_text = "bwrap + " + layers_text;
      } else {
        note = " (bwrap failed: " + error + ")";
      }
    }
    {
      std::lock_guard<std::mutex> lock(mutex);
      layers = layers_text;
    }

    auto backoff = options.restart_min;
    for (;;) {
      {
        std::lock_guard<std::mutex> lock(mutex);
        if (stopping) break;
      }
      const Clock::time_point began = Clock::now();
      std::string error;
      if (auto child = host::Spawn(command, options.environment, &error)) {
        socket = child->socket;
        pid = child->pid;
        std::size_t starting = 0;
        {
          std::lock_guard<std::mutex> lock(mutex);
          ++helper_starts;
          ++generation;
          replies.clear();
          helper_state = "running";
          status_dirty = true;
          for (auto& [id, plugin] : plugins) {
            plugin.fetches = 0;
            plugin.subscriptions.clear();
            ClosePanelsLocked(id, plugin);
          }
          for (const auto& [id, plugin] : plugins) {
            if (plugin.state == "waiting") ++starting;
          }
        }
        if (options.on_helper_start) options.on_helper_start(pid);
        Log("helper started: " + layers_text + note + " (" +
            std::to_string(starting) + " plugins)");
        Session();
        close(socket);
        socket = -1;
        bool quitting = false;
        {
          std::lock_guard<std::mutex> lock(mutex);
          quitting = stopping;
        }
        host::EndChild(pid, std::chrono::milliseconds(quitting ? 100 : 0));
        pid = -1;
        if (quitting) break;
      } else {
        Log("helper did not start: " + error);
      }
      if (Clock::now() - began > options.restart_max) {
        backoff = options.restart_min;
      }
      Log("helper stopped; restarting in " + std::to_string(backoff.count()) +
          " ms");
      {
        std::unique_lock<std::mutex> lock(mutex);
        helper_state = "restarting";
        for (auto& [id, plugin] : plugins) {
          ClosePanelsLocked(id, plugin);
          if (plugin.state == "starting" || plugin.state == "running") {
            plugin.state = "waiting";
            plugin.queue.clear();
            ClearPresenceLocked(id, plugin);
            // The restarted runtime counts from 1, so an old count would
            // show up as missed events.
            plugin.sequence = 0;
          }
        }
        status_dirty = true;
        // A Shutdown waiting on the drain need not wait out its time.
        changed.notify_all();
        if (changed.wait_for(lock, backoff, [this] { return stopping; })) break;
      }
      WriteStatus();
      backoff = std::min(backoff * 2, options.restart_max);
    }
    {
      std::lock_guard<std::mutex> lock(mutex);
      helper_state = "stopped";
      for (auto& [id, plugin] : plugins) {
        ClosePanelsLocked(id, plugin);
        if (plugin.runnable()) plugin.state = "stopped";
      }
      status_dirty = true;
      service_deadline = Clock::now() + kServiceDrain;
    }
    ReportConsoleDrops();
    WriteStatus();
    cancel_fetches = true;
    fetch_work.Stop();
    service_work.Stop();
    file_work.Stop();
    FlushData();
  }

  // On service_work, after the edition accepted a presence call. A set that
  // lands after its plugin stopped is cleared at once, so a stopped plugin's
  // status never stays up.
  void NotePresence(const ServiceCall& call, std::uint64_t from) {
    {
      std::lock_guard<std::mutex> lock(mutex);
      if (call.method == "presence.clear") {
        if (presence_owner == call.plugin) presence_owner.clear();
        return;
      }
      const auto found = plugins.find(call.plugin);
      if (from == generation && found != plugins.end() &&
          (found->second.state == "starting" ||
           found->second.state == "running")) {
        presence_owner = call.plugin;
        return;
      }
      if (presence_owner == call.plugin) presence_owner.clear();
    }
    options.service(ServiceCall{call.plugin, call.plugin_name, "presence.clear",
                                nlohmann::json::object()});
  }

  // Under `mutex`. A plugin's Discord status goes when it does.
  void ClearPresenceLocked(const std::string& id, Plugin& plugin) {
    if (presence_owner != id || !options.service) return;
    presence_owner.clear();
    service_work.Post([this, call = ServiceCall{id, plugin.manifest.name,
                                                "presence.clear",
                                                nlohmann::json::object()}] {
      options.service(call);
    });
  }

  // Sends prefs.change for each key the Settings window changed.
  void WatchPrefs() {
    std::lock_guard<std::mutex> lock(mutex);
    bool queued = false;
    for (auto& [id, plugin] : plugins) {
      if (plugin.state != "running" || plugin.manifest.preferences.empty()) {
        continue;
      }
      const std::filesystem::path path =
          options.plugins_dir / "prefs" / (id + ".json");
      const auto stamp = Stamp(path);
      if (stamp == plugin.prefs_stamp) continue;
      plugin.prefs_stamp = stamp;
      std::vector<std::string> fallbacks;
      nlohmann::json next = ReadPrefs(path, plugin.manifest, &fallbacks);
      for (const auto& [key, value] : next.items()) {
        if (plugin.prefs.value(key, nlohmann::json()) == value) continue;
        EnqueueLocked(id, plugin, "prefs.change", {{"key", key}, {"value", value}});
        queued = true;
      }
      plugin.prefs = std::move(next);
    }
    if (queued) Wake();
  }
};

PluginHost::PluginHost(HostOptions options) : state_(new State) {
  state_->options = std::move(options);
  int wake[2];
  if (pipe2(wake, O_CLOEXEC | O_NONBLOCK) == 0) {
    state_->wake_read = wake[0];
    state_->wake_write = wake[1];
  }
}

PluginHost::~PluginHost() {
  Shutdown(std::chrono::milliseconds(0));
  if (state_->wake_read >= 0) close(state_->wake_read);
  if (state_->wake_write >= 0) close(state_->wake_write);
}

void PluginHost::Start() {
  if (state_->thread.joinable() || state_->wake_read < 0) return;
  state_->thread = std::thread([state = state_.get()] { state->Run(); });
}

bool PluginHost::AnyRunningWith(Capability capability) const {
  std::lock_guard<std::mutex> lock(state_->mutex);
  for (const auto& [id, plugin] : state_->plugins) {
    if ((plugin.state == "starting" || plugin.state == "running") &&
        plugin.grant.count(capability) != 0) {
      return true;
    }
  }
  return false;
}

void PluginHost::Publish(std::string_view event, const nlohmann::json& payload) {
  const auto& events = Events();
  const auto info = std::find_if(events.begin(), events.end(),
                                 [&](const EventInfo& known) {
                                   return known.event == event;
                                 });
  if (info == events.end()) return;
  if (payload.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace)
          .size() > kMaxEventPayloadBytes) {
    state_->Log("event " + std::string(event) + " is too large to send");
    return;
  }
  {
    std::lock_guard<std::mutex> lock(state_->mutex);
    if (event == "game.phase") state_->game_state = payload;
    if (event == "session.roblox" || event == "session.ready") {
      state_->session_facts[std::string(event)] = payload;
    }
    if (state_->stopping) return;
    for (auto& [id, plugin] : state_->plugins) {
      if (plugin.state != "starting" && plugin.state != "running") continue;
      if (info->capability && plugin.grant.count(*info->capability) == 0) {
        continue;
      }
      state_->EnqueueLocked(id, plugin, event, payload);
    }
  }
  state_->Wake();
}

void PluginHost::Shutdown(std::chrono::milliseconds drain) {
  if (!state_->thread.joinable()) return;
  Publish("session.stop", nlohmann::json::object());
  {
    std::unique_lock<std::mutex> lock(state_->mutex);
    state_->draining = true;
    state_->Wake();
    state_->changed.wait_for(lock, drain, [this] {
      return state_->drained || state_->helper_state != "running";
    });
    state_->stopping = true;
  }
  state_->changed.notify_all();
  state_->Wake();
  state_->thread.join();
}

nlohmann::json PluginHost::Status() const {
  std::lock_guard<std::mutex> lock(state_->mutex);
  return state_->StatusLocked();
}

}
