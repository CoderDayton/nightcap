// Adds each server the game joins to the server history, on a worker thread.
// A join without its own request is a teleport and keeps no codes.

#ifndef NIGHTCAP_RUNTIME_SERVER_HISTORY_RECORDER_H_
#define NIGHTCAP_RUNTIME_SERVER_HISTORY_RECORDER_H_

#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>

#include "runtime/roblox_experience_launch_bridge.h"
#include "runtime/roblox_experience_presence.h"
#include "runtime/server_history.h"

namespace nightcap::session {

class ServerHistoryRecorder final {
 public:
  struct Options {
    std::filesystem::path file;
    // 0 keeps none and empties the file on Start.
    std::size_t keep = kServerHistoryDefault;
    // Off in tests, which call NoteLog themselves.
    bool hook = true;
    std::function<std::int64_t()> now;
  };

  explicit ServerHistoryRecorder(Options options);
  ~ServerHistoryRecorder();
  ServerHistoryRecorder(const ServerHistoryRecorder&) = delete;
  ServerHistoryRecorder& operator=(const ServerHistoryRecorder&) = delete;

  void Start();
  void Stop();

  mocktail::runtime::RobloxExperiencePresenceObserver observer(
      mocktail::runtime::RobloxExperiencePresenceObserver next);

  // Called on Roblox's logging threads, so the write goes to a worker.
  void NoteLog(std::string_view message);
  void Flush();

 private:
  static void Notify(void* context,
                     mocktail::runtime::RobloxExperiencePresencePhase phase,
                     const mocktail::runtime::RobloxExperienceLaunchRequest*
                         request);
  struct Request {
    std::int64_t place_id = 0;
    std::string access_code;
    std::string reserved_server_access_code;
    std::string link_code;
  };

  void Post(std::function<void(ServerList&)> change);
  void Run();

  Options options_;
  mocktail::runtime::RobloxExperiencePresenceObserver next_;
  std::mutex mutex_;
  std::condition_variable wake_;
  std::condition_variable idle_;
  std::optional<Request> request_;
  std::deque<std::function<void(ServerList&)>> queue_;
  bool writing_ = false;
  bool stopping_ = false;
  bool started_ = false;
  std::thread worker_;
};

}  // namespace nightcap::session

#endif  // NIGHTCAP_RUNTIME_SERVER_HISTORY_RECORDER_H_
