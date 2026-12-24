#include "runtime/server_monitor.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <time.h>

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <utility>

#include "compat/bionic_socket_runtime.h"
#include "mocktail/platform/android_log_observer.h"
#include "runtime/environment.h"
#include "runtime/https_json.h"
#include "runtime/runtime_paths.h"
#include "runtime/server_info.h"
#include "runtime/server_locations.h"
#include "window/window.h"

namespace mocktail::runtime {
namespace {

constexpr std::int64_t kSecondUs = 1000000;
constexpr std::int64_t kInGameSilenceUs = 5 * kSecondUs;
constexpr std::int64_t kStatsLogUs = 30 * kSecondUs;
// Pings start at the join, before the first game packet is seen.
constexpr std::int64_t kPingAfterJoinUs = 15 * kSecondUs;
constexpr std::int64_t kSearchEveryUs = 5 * kSecondUs;
// Not every datacentre has STUN servers beside its game servers.
constexpr int kSearchesPerJoin = 3;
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
  std::atomic<bool> told_sent{false};
  std::atomic<bool> told_received{false};
  std::mutex join_mutex;
  std::string join_address;
  std::uint16_t join_port = 0;
  std::uint64_t join_generation = 0;
  // From the log line just before the join line.
  std::atomic<std::uint32_t> pending_datacenter{0};
};

Shared& State() {
  static Shared* shared = new Shared();
  return *shared;
}

std::uint64_t TargetKey(std::uint32_t network_address, std::uint16_t port) {
  return (static_cast<std::uint64_t>(network_address) << 16) | port;
}

void Join(const std::string& text_address, std::uint16_t port, std::uint32_t key_address,
          std::uint32_t datacenter) {
  std::fprintf(stderr, "  [server-info] joined server=%s:%u datacenter=%s\n", text_address.c_str(),
               static_cast<unsigned>(port),
               datacenter != 0 ? std::to_string(datacenter).c_str() : "unknown");
  Shared& shared = State();
  shared.last_packet_us.store(0, std::memory_order_relaxed);
  shared.told_sent.store(false, std::memory_order_relaxed);
  shared.told_received.store(false, std::memory_order_relaxed);
  shared.target.store(TargetKey(key_address, port), std::memory_order_release);
  std::lock_guard<std::mutex> lock(shared.join_mutex);
  shared.join_address = text_address;
  shared.join_port = port;
  ++shared.join_generation;
}

void Packet(bool outgoing, std::int64_t now) {
  if (!outgoing) State().last_packet_us.store(now, std::memory_order_relaxed);
}

// Both in network byte order.
bool IsStunHostBeside(std::uint32_t server, std::uint32_t candidate) {
  const std::uint32_t host = ntohl(candidate);
  return (host & 0xFFFFFF00u) == (ntohl(server) & 0xFFFFFF00u) &&
         (host & 0xFFu) >= StunSocket::kFirstHost && (host & 0xFFu) <= StunSocket::kLastHost;
}

void SetBit(std::atomic<unsigned>& bits, ServerMonitor::Wanter who, bool wanted) {
  const unsigned bit = static_cast<unsigned>(who);
  if (wanted) {
    bits.fetch_or(bit, std::memory_order_relaxed);
  } else {
    bits.fetch_and(~bit, std::memory_order_relaxed);
  }
}

void ObserveLog(int, const char*, const char* message) {
  if (message == nullptr) return;
  const std::string_view line(message);
  std::atomic<std::uint32_t>& pending = State().pending_datacenter;
  if (const std::optional<std::uint32_t> datacenter = ParseDatacenterIdLog(line)) {
    pending.store(*datacenter, std::memory_order_relaxed);
    return;
  }
  const std::optional<GameServerEndpoint> endpoint = ParseGameServerLog(line);
  if (!endpoint.has_value()) return;
  in_addr address{};
  if (inet_pton(AF_INET, endpoint->address.c_str(), &address) != 1) return;
  Join(endpoint->address, endpoint->port, address.s_addr,
       pending.exchange(0, std::memory_order_relaxed));
}

void ObserveDatagram(bool outgoing, const sockaddr* peer, socklen_t peer_length,
                     ssize_t, const char* call) {
  if (peer_length < sizeof(sockaddr_in) || peer->sa_family != AF_INET) return;
  Shared& shared = State();
  const std::uint64_t target = shared.target.load(std::memory_order_acquire);
  const auto* address = reinterpret_cast<const sockaddr_in*>(peer);
  if (target == 0 ||
      TargetKey(address->sin_addr.s_addr, ntohs(address->sin_port)) != target) {
    return;
  }
  std::atomic<bool>& told = outgoing ? shared.told_sent : shared.told_received;
  if (!told.exchange(true, std::memory_order_relaxed)) {
    std::fprintf(stderr, "  [server-info] first game packet %s through %s\n",
                 outgoing ? "sent" : "received", call);
  }
  if (!outgoing) Packet(false, MonotonicMicros());
}

nightcap::servers::ServerLocationList* NewServerList(
    const nightcap::servers::ServerListSource& source) {
  return new nightcap::servers::ServerLocationList(
      source,
      RuntimePaths::FromEnvironment(ProcessEnvironment()).cache_root() /
          std::string(source.cache_file),
      [](const std::string& url, const std::atomic<bool>* cancel) {
        return GetHttpsBytes(url, nightcap::servers::kMaximumListBytes, cancel);
      },
      [] { return static_cast<std::int64_t>(::time(nullptr)); });
}

ServerPlace LookupPlace(const std::string& address, const std::atomic<bool>* cancel) {
  // In lookup order.
  static nightcap::servers::ServerLocationList* const lists[] = {
      NewServerList(nightcap::servers::kNightcapServerList),
      NewServerList(nightcap::servers::kCommunityServerList)};
  for (nightcap::servers::ServerLocationList* list : lists) {
    std::string listed = list->Find(address, cancel);
    if (listed.empty()) continue;
    ServerPlace place{std::move(listed), std::string(list->source().tag)};
    if (const std::optional<std::uint32_t> block = list->StunBlockFor(address)) {
      place.stun_block = htonl(*block);
    }
    return place;
  }
  const std::optional<nlohmann::json> reply =
      GetHttpsJson("https://ipinfo.io/" + address + "/json", cancel);
  std::string found = reply.has_value() ? ParseIpInfoPlace(*reply) : std::string();
  if (found.empty()) return {};
  return {std::move(found), "ipinfo"};
}

void LogPlace(const std::string& address, const ServerPlace& place) {
  std::fprintf(stderr, "  [server-info] server=%s source=%s location=%s\n", address.c_str(),
               place.source.c_str(), place.name.empty() ? "unknown" : place.name.c_str());
}

}  // namespace

ServerMonitor::ServerMonitor() : ServerMonitor(Options{}) {}

ServerMonitor::ServerMonitor(Options options) : options_(std::move(options)) {
  if (!options_.look_up) options_.look_up = &LookupPlace;
  if (!options_.frames) options_.frames = &window::PresentedFrameCount;
  if (!options_.session_active) options_.session_active = &window::GameSessionActive;
  Shared& shared = State();
  shared.target.store(0, std::memory_order_relaxed);
  shared.last_packet_us.store(0, std::memory_order_relaxed);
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
  if (options_.hook && !options_.ping_send) {
    stun_socket_ = std::make_unique<StunSocket>();
    if (stun_socket_->open()) {
      StunSocket* stun = stun_socket_.get();
      options_.ping_send = [stun](std::uint32_t address, std::uint16_t sequence) {
        return stun->Send(address, sequence);
      };
      options_.ping_drain = [stun] { return stun->Drain(); };
    } else {
      std::fprintf(stderr,
                   "  [server-info] STUN ping unavailable (%s); no ping is shown\n",
                   std::strerror(stun_socket_->open_error()));
      stun_socket_.reset();
    }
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

void ServerMonitor::WantLocation(Wanter who, bool wanted) { SetBit(wanted_, who, wanted); }

void ServerMonitor::WantPing(Wanter who, bool wanted) { SetBit(ping_wanted_, who, wanted); }

void ServerMonitor::SetListener(Listener listener) {
  std::lock_guard<std::mutex> lock(listener_mutex_);
  listener_ = std::move(listener);
}

void ServerMonitor::NoteJoin(const std::string& address, std::uint16_t port,
                             std::uint32_t datacenter) {
  in_addr parsed{};
  Join(address, port, inet_pton(AF_INET, address.c_str(), &parsed) == 1 ? parsed.s_addr : 0,
       datacenter);
}

void ServerMonitor::NotePacket(bool outgoing, std::int64_t now_us) {
  Packet(outgoing, now_us);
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
      in_addr parsed{};
      server_address_ =
          inet_pton(AF_INET, next.address.c_str(), &parsed) == 1 ? parsed.s_addr : 0;
      ping_.Reset();
      responder_ = 0;
      stun_block_ = 0;
      searched_at_ = 0;
      searches_ = 0;
      answered_ = false;
      joined_at_ = now;
    }
  }
  // A same-city STUN server found after the search gave up gets a fresh search.
  const auto use_stun_block = [this](std::uint32_t block) {
    if (block == 0 || block == stun_block_) return;
    stun_block_ = block;
    if (responder_ == 0) {
      searched_at_ = 0;
      searches_ = 0;
    }
  };
  if (lookup_.valid() &&
      lookup_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
    const ServerPlace found = lookup_.get();
    if (!cancel_lookup_.load(std::memory_order_relaxed)) {
      if (!found.name.empty()) places_.emplace(lookup_address_, found);
      LogPlace(lookup_address_, found);
      if (lookup_address_ == next.address) {
        next.location = found.name;
        use_stun_block(found.stun_block);
      }
    }
  }
  const bool wanted = wanted_.load(std::memory_order_relaxed) != 0;
  if (wanted && !looked_up_ && !next.address.empty() && !lookup_.valid()) {
    looked_up_ = true;
    const auto cached = places_.find(next.address);
    if (cached != places_.end()) {
      next.location = cached->second.name;
      use_stun_block(cached->second.stun_block);
      LogPlace(next.address, cached->second);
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
  next.in_session = next.in_game || (next.in_session && options_.session_active());
  Ping(now, next.in_game);
  // No ping without a STUN server in the server's block or a same-city one.
  next.ping_ms = ping_.EstimateMs(now);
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

void ServerMonitor::Ping(std::int64_t now, bool in_game) {
  if (!options_.ping_send || server_address_ == 0) return;
  for (const PingReply& reply : options_.ping_drain()) {
    if (responder_ != 0 ? reply.from != responder_
                        : !IsStunHostBeside(server_address_, reply.from) &&
                              (stun_block_ == 0 || !IsStunHostBeside(stun_block_, reply.from))) {
      continue;
    }
    if (!ping_.OnReply(reply.sequence, reply.arrived_us, now)) continue;
    heard_at_ = now;
    if (responder_ == 0) {
      responder_ = reply.from;
      answered_ = true;
      char text[INET_ADDRSTRLEN] = {};
      in_addr address{};
      address.s_addr = responder_;
      inet_ntop(AF_INET, &address, text, sizeof(text));
      std::fprintf(stderr, "  [server-info] ping times Roblox's STUN server at %s\n", text);
    }
  }
  if (responder_ != 0 && now - heard_at_ >= PingEstimator::kStaleUs) {
    responder_ = 0;
    searched_at_ = 0;
    searches_ = 0;
    ping_.Reset();
  }
  if (ping_wanted_.load(std::memory_order_relaxed) == 0) return;
  if (!in_game && now - joined_at_ >= kPingAfterJoinUs) return;
  if (responder_ == 0 && ((!answered_ && searches_ >= kSearchesPerJoin) ||
                          (searched_at_ != 0 && now - searched_at_ < kSearchEveryUs))) {
    return;
  }
  const std::optional<std::uint16_t> sequence = ping_.Due(now);
  if (!sequence.has_value()) return;
  std::optional<std::int64_t> first;
  if (responder_ != 0) {
    first = options_.ping_send(responder_, *sequence);
  } else {
    // One request to each STUN server in the block (and the same-city one);
    // the first to answer is kept.
    searched_at_ = now;
    ++searches_;
    for (const std::uint32_t base : {server_address_, stun_block_}) {
      if (base == 0) continue;
      const std::uint32_t block = ntohl(base) & 0xFFFFFF00u;
      for (unsigned host = StunSocket::kFirstHost; host <= StunSocket::kLastHost; ++host) {
        const std::optional<std::int64_t> sent =
            options_.ping_send(htonl(block | host), *sequence);
        if (!first.has_value()) first = sent;
      }
    }
  }
  if (first.has_value()) ping_.OnSent(*sequence, *first);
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
