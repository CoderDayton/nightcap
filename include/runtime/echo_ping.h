#ifndef NIGHTCAP_RUNTIME_ECHO_PING_H_
#define NIGHTCAP_RUNTIME_ECHO_PING_H_

#include <array>
#include <cstdint>
#include <optional>
#include <vector>

namespace mocktail::runtime {

struct EchoReply {
  std::uint16_t sequence = 0;
  std::int64_t arrived_us = 0;
};

// Round trips come from send and arrival stamps on one clock, so they do not
// depend on how often the caller polls. now_us only paces sends and staleness.
class EchoPingEstimator {
 public:
  static constexpr std::int64_t kIntervalUs = 1000000;
  static constexpr std::int64_t kReplyTimeoutUs = 2000000;
  static constexpr std::int64_t kStaleUs = 5000000;

  // The sequence number to send now, or nothing until the next is due.
  std::optional<std::uint16_t> Due(std::int64_t now_us);
  void OnSent(std::uint16_t sequence, std::int64_t sent_us);
  void OnReply(const EchoReply& reply, std::int64_t now_us);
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

// An unprivileged ICMP ping socket. Linux offers one to the groups in
// net.ipv4.ping_group_range; elsewhere it stays closed.
class IcmpEchoSocket {
 public:
  IcmpEchoSocket();
  ~IcmpEchoSocket();
  IcmpEchoSocket(const IcmpEchoSocket&) = delete;
  IcmpEchoSocket& operator=(const IcmpEchoSocket&) = delete;

  bool open() const { return fd_ >= 0; }
  int open_error() const { return open_error_; }
  // Addresses are in network byte order. Returns the send stamp.
  std::optional<std::int64_t> Send(std::uint32_t address, std::uint16_t sequence);
  // The replies from address waiting now, stamped on arrival. Never blocks.
  std::vector<EchoReply> Drain(std::uint32_t address);

 private:
  int fd_ = -1;
  int open_error_ = 0;
};

}

#endif
