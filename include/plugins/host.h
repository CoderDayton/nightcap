#ifndef NIGHTCAP_PLUGINS_HOST_H_
#define NIGHTCAP_PLUGINS_HOST_H_

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json.hpp>

#include "plugins/capability.h"
#include "plugins/panel.h"

namespace nightcap::plugins {

inline constexpr std::size_t kEventQueueDepth = 256;

struct ServiceCall {
  std::string plugin;
  std::string plugin_name;
  std::string method;
  nlohmann::json params;
};

struct ServiceReply {
  std::string error;
  nlohmann::json result;
};

using Service = std::function<ServiceReply(const ServiceCall&)>;

// The edition's side of HUD panels. Called on the host's I/O thread: must not
// block. `id` is unique within its plugin.
class PanelSink {
 public:
  virtual ~PanelSink() = default;
  virtual void Show(const std::string& plugin, const std::string& plugin_name,
                    const std::string& id, const panel::HudPanel& panel) = 0;
  virtual void Close(const std::string& plugin, const std::string& id) = 0;
};

struct HostOptions {
  std::filesystem::path plugins_dir;
  std::filesystem::path helper;
  std::filesystem::path storage_dir;
  std::uint64_t storage_limit_bytes = 50ull << 20;
  std::uint64_t storage_entry_limit = 10000;
  // The account Nightcap started with; 0 or less: signed out.
  std::int64_t account_user_id = 0;
  // The FastFlags this launch applied: name to {value, source}.
  nlohmann::json flags = nlohmann::json::object();
  std::vector<std::string> environment;
  std::string edition;
  std::string version;
  bool use_bwrap = false;
  std::uint64_t memory_limit_bytes = 64u << 20;
  std::uint32_t run_limit_ms = 1000;
  std::chrono::milliseconds restart_min{2000};
  std::chrono::milliseconds restart_max{60000};
  std::function<void(std::string_view)> log;
  // Runs on a host worker thread, never the I/O thread. May block.
  Service service;
  // Not owned; must outlive the host. Null: panel calls are refused.
  PanelSink* panels = nullptr;
  // Tests: the helper's process id, each time it starts.
  std::function<void(int pid)> on_helper_start;
  bool fetch_allow_loopback = false;
  bool fetch_allow_any_port = false;
  std::string fetch_ca_file;
  std::vector<std::string> fetch_connect_to;
};

// The game's side: starts the helper, checks every request against the
// plugin's grants, and queues events. Nothing here waits on a plugin.
class PluginHost {
 public:
  explicit PluginHost(HostOptions options);
  ~PluginHost();
  PluginHost(const PluginHost&) = delete;
  PluginHost& operator=(const PluginHost&) = delete;

  void Start();

  // Queues `event` for every running plugin allowed to see it. A full queue
  // drops the event and counts it. The latest game.phase is kept, and each
  // plugin that can see it gets it first when it starts.
  void Publish(std::string_view event, const nlohmann::json& payload);

  // Whether a starting or running plugin was granted `capability`.
  bool AnyRunningWith(Capability capability) const;

  // Sends session.stop, waits up to `drain` for it to go out, then ends the
  // helper and saves every plugin's data.
  void Shutdown(std::chrono::milliseconds drain);

  nlohmann::json Status() const;

 private:
  struct State;
  std::unique_ptr<State> state_;
};

}

#endif
