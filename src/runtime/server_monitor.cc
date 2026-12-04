#include "runtime/server_monitor.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <time.h>

#include <chrono>
#include <cmath>
#include <cstdio>

#include "compat/bionic_socket_runtime.h"
#include "mocktail/platform/android_log_observer.h"
#include "runtime/https_json.h"
#include "runtime/server_info.h"
#include "window/window.h"

namespace mocktail::runtime {
namespace {

constexpr std::int64_t kSecondUs = 1000000;
constexpr std::int64_t kInGameSilenceUs = 5 * kSecondUs;
constexpr std::int64_t kStatsLogUs = 30 * kSecondUs;
constexpr auto kTick = std::chrono::milliseconds(250);

std::int64_t MonotonicMicros() {
  timespec now{};
  clock_gettime(CLOCK_MONOTONIC, &now);
  return static_cast<std::int64_t>(now.tv_sec) * kSecondUs + now.tv_nsec / 1000;
}

// Written by the log and socket hooks, which can fire after a monitor is gone,
// so it is never freed.
struct Shared {
  std::atomic<std::uint64_t> target{0};
  std::atomic<std::int64_t> last_packet_us{0};
  AckPingEstimator ping;
  std::mutex join_mutex;
  std::string join_address;
  std::uint16_t join_port = 0;
  std::uint64_t join_generation = 0;
};

Shared& State() {
  static Shared* shared = new Shared();
  return *shared;
}

std::uint64_t TargetKey(std::uint32_t network_address, std::uint16_t port) {
  return (static_cast<std::uint64_t>(network_address) << 16) | port;
}

void Join(const std::string& text_address, std::uint16_t port, std::uint32_t key_address) {
  Shared& shared = State();
  shared.ping.Reset();
  shared.last_packet_us.store(0, std::memory_order_relaxed);
  shared.target.store(TargetKey(key_address, port), std::memory_order_release);
  std::lock_guard<std::mutex> lock(shared.join_mutex);
  shared.join_address = text_address;
  shared.join_port = port;
  ++shared.join_generation;
}

void Packet(bool outgoing, std::size_t bytes, std::int64_t now) {
  Shared& shared = State();
  if (outgoing) {
    shared.ping.OnSend(now);
    return;
  }
  shared.ping.OnReceive(now, bytes);
  shared.last_packet_us.store(now, std::memory_order_relaxed);
}

void ObserveLog(int, const char*, const char* message) {
  if (message == nullptr) return;
  const std::optional<GameServerEndpoint> endpoint = ParseGameServerLog(message);
  if (!endpoint.has_value()) return;
  in_addr address{};
  if (inet_pton(AF_INET, endpoint->address.c_str(), &address) != 1) return;
  Join(endpoint->address, endpoint->port, address.s_addr);
}

void ObserveDatagram(bool outgoing, const sockaddr* peer, socklen_t peer_length,
                     ssize_t bytes) {
  if (peer->sa_family != AF_INET || peer_length < sizeof(sockaddr_in)) return;
  const std::uint64_t target = State().target.load(std::memory_order_acquire);
  const auto* address = reinterpret_cast<const sockaddr_in*>(peer);
  if (target == 0 ||
      TargetKey(address->sin_addr.s_addr, ntohs(address->sin_port)) != target) {
    return;
  }
  Packet(outgoing, static_cast<std::size_t>(bytes), MonotonicMicros());
}

std::string LookupPlace(const std::string& address, const std::atomic<bool>* cancel) {
  const std::optional<nlohmann::json> reply =
      GetHttpsJson("https://ipinfo.io/" + address + "/json", cancel);
  return reply.has_value() ? ParseIpInfoPlace(*reply) : std::string();
}

}  // namespace

ServerMonitor::ServerMonitor() : ServerMonitor(Options{}) {}

ServerMonitor::ServerMonitor(Options options) : options_(std::move(options)) {
  if (!options_.look_up) options_.look_up = &LookupPlace;
  if (!options_.frames) options_.frames = &window::PresentedFrameCount;
  Shared& shared = State();
  shared.target.store(0, std::memory_order_relaxed);
  shared.last_packet_us.store(0, std::memory_order_relaxed);
  shared.ping.Reset();
  std::lock_guard<std::mutex> lock(shared.join_mutex);
  seen_join_ = shared.join_generation;
}

ServerMonitor::~ServerMonitor() {
  Stop();
  cancel_lookup_.store(true, std::memory_order_relaxed);
}

void ServerMonitor::Start() {
  if (started_) return;
  started_ = true;
  stopping_ = false;
  cancel_lookup_.store(false, std::memory_order_relaxed);
  if (options_.hook) {
    (void)mocktail_android_log_add_observer(&ObserveLog);
    mocktail_bionic_set_datagram_observer(&ObserveDatagram);
  }
  worker_ = std::thread(&ServerMonitor::Run, this);
}

void ServerMonitor::Stop() {
  if (!started_) return;
  if (options_.hook) {
    mocktail_android_log_remove_observer(&ObserveLog);
    mocktail_bionic_set_datagram_observer(nullptr);
  }
  cancel_lookup_.store(true, std::memory_order_relaxed);
  {
    std::lock_guard<std::mutex> lock(wait_mutex_);
    stopping_ = true;
  }
  wake_.notify_all();
  if (worker_.joinable()) worker_.join();
  started_ = false;
}

ServerSnapshot ServerMonitor::Snapshot() const {
  std::lock_guard<std::mutex> lock(snapshot_mutex_);
  return snapshot_;
}

void ServerMonitor::WantLocation(Wanter who, bool wanted) {
  const unsigned bit = static_cast<unsigned>(who);
  if (wanted) {
    wanted_.fetch_or(bit, std::memory_order_relaxed);
  } else {
    wanted_.fetch_and(~bit, std::memory_order_relaxed);
  }
}

void ServerMonitor::SetListener(Listener listener) {
  std::lock_guard<std::mutex> lock(listener_mutex_);
  listener_ = std::move(listener);
}

void ServerMonitor::NoteJoin(const std::string& address, std::uint16_t port) {
  in_addr parsed{};
  Join(address, port, inet_pton(AF_INET, address.c_str(), &parsed) == 1 ? parsed.s_addr : 0);
}

void ServerMonitor::NotePacket(bool outgoing, std::size_t bytes, std::int64_t now_us) {
  Packet(outgoing, bytes, now_us);
}

void ServerMonitor::Tick(std::int64_t now) {
  Shared& shared = State();
  ServerSnapshot next = Snapshot();
  {
    std::lock_guard<std::mutex> lock(shared.join_mutex);
    if (shared.join_generation != seen_join_) {
      seen_join_ = shared.join_generation;
      ++next.join;
      next.address = shared.join_address;
      next.port = shared.join_port;
      next.location.clear();
      looked_up_ = false;
    }
  }
  if (lookup_.valid() &&
      lookup_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
    const std::string found = lookup_.get();
    if (!cancel_lookup_.load(std::memory_order_relaxed)) {
      if (!found.empty()) places_.emplace(lookup_address_, found);
      std::fprintf(stderr, "  [server-info] server=%s location=%s\n",
                   lookup_address_.c_str(), found.empty() ? "unknown" : found.c_str());
      if (lookup_address_ == next.address) next.location = found;
    }
  }
  const bool wanted = wanted_.load(std::memory_order_relaxed) != 0;
  if (wanted && !looked_up_ && !next.address.empty() && !lookup_.valid()) {
    looked_up_ = true;
    const auto cached = places_.find(next.address);
    if (cached != places_.end()) {
      next.location = cached->second;
    } else {
      lookup_address_ = next.address;
      lookup_ = std::async(std::launch::async, options_.look_up, next.address,
                           &cancel_lookup_);
    }
  }
  bool second = false;
  if (frames_at_ == 0) {
    frames_before_ = options_.frames();
    frames_at_ = now;
  } else if (now - frames_at_ >= kSecondUs) {
    const std::uint64_t frames = options_.frames();
    next.fps = static_cast<int>(std::lround(static_cast<double>(frames - frames_before_) *
                                            kSecondUs / static_cast<double>(now - frames_at_)));
    frames_before_ = frames;
    frames_at_ = now;
    second = true;
  }
  const std::int64_t last_packet = shared.last_packet_us.load(std::memory_order_relaxed);
  next.in_game = last_packet != 0 && now - last_packet < kInGameSilenceUs;
  next.ping_ms = shared.ping.EstimateMs(now);
  if (next.in_game && now - logged_at_ >= kStatsLogUs) {
    logged_at_ = now;
    std::fprintf(stderr, "  [server-info] ping=%d ms fps=%d\n", next.ping_ms.value_or(-1),
                 next.fps);
  }
  {
    std::lock_guard<std::mutex> lock(snapshot_mutex_);
    snapshot_ = next;
  }
  const bool left = was_in_game_ && !next.in_game;
  was_in_game_ = next.in_game;
  if ((next.in_game && second) || left) {
    std::lock_guard<std::mutex> lock(listener_mutex_);
    if (listener_) listener_(next);
  }
}

void ServerMonitor::Run() {
  for (;;) {
    {
      std::unique_lock<std::mutex> lock(wait_mutex_);
      if (wake_.wait_for(lock, kTick, [this] { return stopping_; })) break;
    }
    Tick(MonotonicMicros());
  }
}

}  // namespace mocktail::runtime
