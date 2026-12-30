#ifndef MOCKTAIL_RUNTIME_SERVER_INFO_OVERLAY_H_
#define MOCKTAIL_RUNTIME_SERVER_INFO_OVERLAY_H_

#include <condition_variable>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

#include "overlay/input/keys_overlay.h"
#include "overlay/stack.h"
#include "overlay/switches.h"
#include "runtime/runtime_config.h"
#include "runtime/server_info.h"
#include "runtime/server_monitor.h"

namespace mocktail::runtime {

// The server's location, the frame rate and the ping over the game. Also runs
// the keys overlay and the edit mode that moves all of them.
class ServerInfoOverlay final {
 public:
  struct Options {
    OverlayConfig config;
    // Followed while playing, and where edit mode saves what it switches.
    std::filesystem::path config_file;
    // The file as the launch read it, so a save made since then is applied.
    std::optional<OverlayConfigReloader::Baseline> baseline;
    std::filesystem::path places_file;
    std::string last_place;  // for edit mode before any server is joined
  };

  ServerInfoOverlay(ServerMonitor& monitor, Options options);
  ~ServerInfoOverlay();

  ServerInfoOverlay(const ServerInfoOverlay&) = delete;
  ServerInfoOverlay& operator=(const ServerInfoOverlay&) = delete;

  // Both on the thread that pumps window events.
  void Start();
  void Stop();

  static void ShowLocationAgain();

 private:
  void Run();
  void Wake();
  void Apply(const OverlayConfig& config);

  ServerMonitor& monitor_;
  Options options_;
  std::shared_ptr<nightcap::overlay::Stack> stack_;
  std::shared_ptr<nightcap::overlay::Switches> switches_;
  std::unique_ptr<nightcap::overlay::KeysOverlay> keys_;
  std::thread worker_;
  std::mutex wait_mutex_;
  std::condition_variable wake_;
  bool stopping_ = false;
  bool woken_ = false;
  bool show_again_ = false;
  bool started_ = false;
};

}  // namespace mocktail::runtime

#endif
