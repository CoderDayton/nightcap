#include "plugins/host.h"

#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <condition_variable>
#include <cstdio>
#include <deque>
#include <map>
#include <mutex>
#include <set>
#include <thread>

#include "plugins/capability.h"
#include "plugins/core/files.h"
#include "plugins/host/launch.h"
#include "plugins/manifest.h"
#include "plugins/state_store.h"
#include "plugins/wire.h"

namespace nightcap::plugins {
namespace {

using Clock = std::chrono::steady_clock;

constexpr std::size_t kMaxCodeBytes = 1024 * 1024;
constexpr std::size_t kOutgoingHighWater = 256 * 1024;
constexpr std::chrono::milliseconds kProbeTimeout{3000};
constexpr std::chrono::milliseconds kStatusInterval{1000};
// Console lines per plugin: a burst, then a steady rate. Enough to debug
// with, not enough to fill a slow disk.
constexpr double kConsoleBurst = 100;
constexpr double kConsolePerSecond = 20;

struct Plugin {
  Manifest manifest;
  std::set<Capability> grant;
  std::map<std::string, std::string> modules;
  // waiting, starting, running, stopped, error, memory-limit, run-time-limit,
  // disabled, data, invalid.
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

  bool runnable() const {
    return state == "starting" || state == "running" || state == "waiting";
  }
};

std::string_view ExitState(ExitReason reason) {
  switch (reason) {
    case ExitReason::kStopped: return "stopped";
    case ExitReason::kMemoryLimit: return "memory-limit";
    case ExitReason::kRunLimit: return "run-time-limit";
    case ExitReason::kError: break;
  }
  return "error";
}

// Every .js file in the plugin folder, by its path inside it. Links are
// skipped, so nothing outside the folder is read.
bool ReadModules(const std::filesystem::path& folder,
                 std::map<std::string, std::string>* modules,
                 std::string* error) {
  std::error_code walk_error;
  std::filesystem::recursive_directory_iterator walk(
      folder, std::filesystem::directory_options::none, walk_error);
  std::size_t total = 0;
  for (; !walk_error && walk != std::filesystem::recursive_directory_iterator();
       walk.increment(walk_error)) {
    std::error_code type_error;
    if (!walk->is_regular_file(type_error) || walk->is_symlink(type_error) ||
        walk->path().extension() != ".js") {
      continue;
    }
    const std::string relative =
        walk->path().lexically_relative(folder).generic_string();
    if (!IsModulePath(relative)) continue;
    auto read = files::ReadRegularFile(walk->path(), kMaxCodeBytes);
    if (read.status != files::ReadStatus::kOk) {
      *error = relative + ": " + read.error;
      return false;
    }
    total += read.contents.size() + relative.size();
    if (total > kMaxCodeBytes) {
      *error = "the code is over 1 MiB";
      return false;
    }
    (*modules)[relative] = std::move(read.contents);
  }
  if (walk_error) {
    *error = walk_error.message();
    return false;
  }
  return true;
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
    const auto saved = state.plugins.find(id);
    const bool enabled =
        saved != state.plugins.end() && saved->second.enabled;
    if (saved != state.plugins.end()) {
      for (Capability capability : plugin.manifest.capabilities) {
        if (saved->second.granted.count(capability) != 0) {
          plugin.grant.insert(capability);
        }
      }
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
                                    text + "\n", 0600, &error)) {
      Log("could not write status.json: " + error);
    }
  }

  void Send(const Message& message) { outgoing += EncodeFrame(message); }

  // Moves queued events into `outgoing`, one plugin at a time. True when
  // every queue is empty.
  bool Fill() {
    std::lock_guard<std::mutex> lock(mutex);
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
      found->second.detail = exited->detail;
      found->second.queue.clear();
      status_dirty = true;
      if (exited->reason != ExitReason::kStopped || !stopping) {
        Log(exited->plugin + " stopped: " + found->second.state +
            (exited->detail.empty() ? "" : ": " + exited->detail));
      }
    } else if (auto* console = std::get_if<Console>(&message)) {
      if (!TakeConsoleLine(console->plugin)) return;
      std::string text = console->text;
      for (std::size_t at = text.find('\n'); at != std::string::npos;
           at = text.find('\n', at + 3)) {
        text.replace(at, 1, "\n  ");
      }
      const char* level = console->level == ConsoleLevel::kError  ? "error: "
                          : console->level == ConsoleLevel::kWarn ? "warning: "
                                                                  : "";
      Log(console->plugin + ": " + level + text);
    }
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
      const auto capability = CapabilityForMethod(request.method);
      if (!capability) {
        response.status = ResponseStatus::kError;
        response.message = "no method named \"" + request.method + "\"";
      } else if (found->second.grant.count(*capability) == 0) {
        response.status = ResponseStatus::kDenied;
        response.capability = *capability;
      } else {
        response.status = ResponseStatus::kError;
        response.message = request.method + " is not available yet";
      }
    }
    Send(response);
  }

  void Session() {
    reader = FrameReader();
    outgoing.clear();
    fcntl(socket, F_SETFL, fcntl(socket, F_GETFL) | O_NONBLOCK);
    {
      std::lock_guard<std::mutex> lock(mutex);
      for (auto& [id, plugin] : plugins) {
        if (plugin.state != "waiting") continue;
        plugins::Start start;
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
          helper_state = "running";
          status_dirty = true;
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
          if (plugin.state == "starting" || plugin.state == "running") {
            plugin.state = "waiting";
            plugin.queue.clear();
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
        if (plugin.runnable()) plugin.state = "stopped";
      }
      status_dirty = true;
    }
    ReportConsoleDrops();
    WriteStatus();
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
    if (state_->stopping) return;
    for (auto& [id, plugin] : state_->plugins) {
      if (plugin.state != "starting" && plugin.state != "running") continue;
      if (info->capability && plugin.grant.count(*info->capability) == 0) {
        continue;
      }
      ++plugin.sequence;
      if (plugin.queue.size() >= kEventQueueDepth) {
        ++plugin.dropped;
        state_->status_dirty = true;
        continue;
      }
      plugin.queue.push_back(
          Event{id, std::string(event), plugin.sequence, payload});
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
