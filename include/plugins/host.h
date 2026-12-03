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

namespace nightcap::plugins {

inline constexpr std::size_t kEventQueueDepth = 256;

struct HostOptions {
  std::filesystem::path plugins_dir;
  std::filesystem::path helper;
  std::vector<std::string> environment;
  std::string edition;
  std::string version;
  bool use_bwrap = false;
  std::uint64_t memory_limit_bytes = 32u << 20;
  std::uint32_t run_limit_ms = 250;
  std::chrono::milliseconds restart_min{2000};
  std::chrono::milliseconds restart_max{60000};
  std::function<void(std::string_view)> log;
  // Tests: the helper's process id, each time it starts.
  std::function<void(int pid)> on_helper_start;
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
  // drops the event and counts it.
  void Publish(std::string_view event, const nlohmann::json& payload);

  // Sends session.stop, waits up to `drain` for it to go out, then ends the
  // helper.
  void Shutdown(std::chrono::milliseconds drain);

  nlohmann::json Status() const;

 private:
  struct State;
  std::unique_ptr<State> state_;
};

}

#endif
