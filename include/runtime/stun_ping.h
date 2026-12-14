#ifndef NIGHTCAP_RUNTIME_STUN_PING_H_
#define NIGHTCAP_RUNTIME_STUN_PING_H_

#include <array>
#include <cstdint>
#include <optional>
#include <vector>

namespace mocktail::runtime {

struct PingReply {
  // Network byte order.
  std::uint32_t from = 0;
  std::uint16_t sequence = 0;
  std::int64_t arrived_us = 0;
};

// Round trips come from send and arrival stamps on one clock, so they do not
// depend on how often the caller polls. now_us only paces sends and staleness.
class PingEstimator {
 public:
  static constexpr std::int64_t kIntervalUs = 1000000;
  static constexpr std::int64_t kReplyTimeoutUs = 2000000;
  static constexpr std::int64_t kStaleUs = 5000000;

  // The sequence number to send now, or nothing until the next is due.
  std::optional<std::uint16_t> Due(std::int64_t now_us);
  void OnSent(std::uint16_t sequence, std::int64_t sent_us);
  // True when the reply answers a request still waiting, in time.
  bool OnReply(std::uint16_t sequence, std::int64_t arrived_us, std::int64_t now_us);
  std::optional<int> EstimateMs(std::int64_t now_us) const;
  void Reset();

 private:
  static constexpr std::size_t kPending = 4;
  static constexpr std::size_t kSamples = 5;

  struct Pending {
    std::uint16_t sequence = 0;
    std::int64_t sent_us = 0;
    bool waiting = false;
  };

  std::array<Pending, kPending> pending_{};
  std::size_t pending_next_ = 0;
  std::array<std::int64_t, kSamples> samples_{};
  std::size_t sample_count_ = 0;
  std::size_t sample_next_ = 0;
  std::int64_t next_send_us_ = 0;
  std::int64_t last_reply_us_ = 0;
  std::uint16_t sequence_ = 0;
};

// STUN binding requests (RFC 5389). Roblox's game servers answer only the
// game, but its STUN servers at .65 to .79 of the same /24 answer these.
class StunSocket {
 public:
  static constexpr std::uint16_t kPort = 3478;
  static constexpr std::uint8_t kFirstHost = 65;
  static constexpr std::uint8_t kLastHost = 79;

  explicit StunSocket(std::uint16_t port = kPort);
  ~StunSocket();
  StunSocket(const StunSocket&) = delete;
  StunSocket& operator=(const StunSocket&) = delete;

  bool open() const { return fd_ >= 0; }
  int open_error() const { return open_error_; }
  // Returns the send stamp.
  std::optional<std::int64_t> Send(std::uint32_t address, std::uint16_t sequence);
  // Our replies waiting now, stamped on arrival. Never blocks.
  std::vector<PingReply> Drain();

 private:
  int fd_ = -1;
  int open_error_ = 0;
  std::uint16_t port_;
  std::array<std::uint8_t, 10> id_prefix_{};
};

}

#endif
