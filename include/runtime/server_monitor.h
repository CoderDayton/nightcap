#ifndef MOCKTAIL_RUNTIME_SERVER_MONITOR_H_
#define MOCKTAIL_RUNTIME_SERVER_MONITOR_H_

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "runtime/server_info.h"
#include "runtime/stun_ping.h"

namespace mocktail::runtime {

struct ServerSnapshot {
  // Game packets arrived in the last few seconds.
  bool in_game = false;
  // Set with in_game, and kept through a lost connection until the game is left.
  bool in_session = false;
  // Bumped each time Roblox joins a server, even the same one again.
  std::uint64_t join = 0;
  std::string address;
  std::uint16_t port = 0;
  std::optional<int> ping_ms;
  int fps = -1;
  // Such as "Frankfurt, Hesse, DE"; empty until looked up, or if unknown.
  std::string location;
};

struct ServerPlace {
  std::string name;  // Empty if unknown.
  std::string source = "none";
  // Network byte order: a same-city block whose STUN server times the ping
  // when the server's own block has none; 0 if not needed or unknown.
  std::uint32_t stun_block = 0;
};

// The server's location is looked up in Nightcap's server list, the community
// server list, else at ipinfo.io, and the ping measured with
// STUN requests to Roblox, only while someone wants each.
class ServerMonitor final {
 public:
  enum class Wanter : unsigned { kOverlay = 1, kPlugins = 2 };
  using Listener = std::function<void(const ServerSnapshot&)>;
  struct Options {
    std::function<ServerPlace(const std::string& address, const std::atomic<bool>* cancel)>
        look_up;
    std::function<std::uint64_t()> frames;
    std::function<bool()> session_active;
    // A StunSocket when hooked and these are unset.
    std::function<std::optional<std::int64_t>(std::uint32_t address, std::uint16_t sequence)>
        ping_send;
    std::function<std::vector<PingReply>()> ping_drain;
    // Off in tests, which call NoteJoin, NotePacket and Tick themselves.
    bool hook = true;
  };

  ServerMonitor();
  explicit ServerMonitor(Options options);
  ~ServerMonitor();
  ServerMonitor(const ServerMonitor&) = delete;
  ServerMonitor& operator=(const ServerMonitor&) = delete;

  void Start();
  void Stop();

  ServerSnapshot Snapshot() const;
  void WantLocation(Wanter who, bool wanted);
  void WantPing(Wanter who, bool wanted);
  // Called on the monitor's thread about once a second while in a game, and
  // once when the game is left.
  void SetListener(Listener listener);

  void NoteJoin(const std::string& address, std::uint16_t port, std::uint32_t datacenter = 0);
  void NotePacket(bool outgoing, std::int64_t now_us);
  void Tick(std::int64_t now_us);

 private:
  void Run();
  void Ping(std::int64_t now, bool in_game);

  Options options_;
  std::unique_ptr<StunSocket> stun_socket_;
  std::atomic<unsigned> wanted_{0};
  std::atomic<unsigned> ping_wanted_{0};
  std::atomic<bool> cancel_lookup_{false};

  mutable std::mutex snapshot_mutex_;
  ServerSnapshot snapshot_;

  std::mutex listener_mutex_;
  Listener listener_;

  // Tick's own state; only Tick touches it.
  std::uint64_t seen_join_ = 0;
  bool looked_up_ = false;
  std::map<std::string, ServerPlace> places_;
  std::future<ServerPlace> lookup_;
  std::string lookup_address_;
  std::uint64_t frames_before_ = 0;
  std::int64_t frames_at_ = 0;
  std::int64_t logged_at_ = 0;
  bool was_in_game_ = false;
  PingEstimator ping_;
  // Network byte order; the joined server, and the STUN server that answered.
  std::uint32_t server_address_ = 0;
  std::uint32_t responder_ = 0;
  std::uint32_t stun_block_ = 0;  // From the lookup; see ServerPlace.
  std::int64_t joined_at_ = 0;
  std::int64_t searched_at_ = 0;
  int searches_ = 0;
  bool answered_ = false;  // A STUN server has answered since the join.
  std::int64_t heard_at_ = 0;

  std::thread worker_;
  std::mutex wait_mutex_;
  std::condition_variable wake_;
  bool stopping_ = false;
  bool started_ = false;
};

}

#endif
