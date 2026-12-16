#include "runtime/stun_ping.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/random.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>

namespace mocktail::runtime {
namespace {

constexpr std::size_t kHeaderBytes = 20;
constexpr std::uint16_t kBindingRequest = 0x0001;
constexpr std::uint16_t kBindingSuccess = 0x0101;
constexpr std::uint32_t kMagicCookie = 0x2112A442;
constexpr int kMaxRepliesPerDrain = 64;

std::int64_t ClockMicros(clockid_t clock) {
  timespec now{};
  clock_gettime(clock, &now);
  return static_cast<std::int64_t>(now.tv_sec) * 1000000 + now.tv_nsec / 1000;
}

std::uint16_t ReadBig16(const unsigned char* bytes) {
  return static_cast<std::uint16_t>((bytes[0] << 8) | bytes[1]);
}

std::uint32_t ReadBig32(const unsigned char* bytes) {
  return (static_cast<std::uint32_t>(bytes[0]) << 24) |
         (static_cast<std::uint32_t>(bytes[1]) << 16) |
         (static_cast<std::uint32_t>(bytes[2]) << 8) | bytes[3];
}

}  // namespace

std::optional<std::uint16_t> PingEstimator::Due(std::int64_t now_us) {
  if (now_us < next_send_us_) return std::nullopt;
  next_send_us_ = now_us + kIntervalUs;
  return sequence_++;
}

void PingEstimator::OnSent(std::uint16_t sequence, std::int64_t sent_us) {
  pending_[pending_next_] = Pending{sequence, sent_us, true};
  pending_next_ = (pending_next_ + 1) % kPending;
}

bool PingEstimator::OnReply(std::uint16_t sequence, std::int64_t arrived_us,
                            std::int64_t now_us) {
  const auto pending = std::find_if(pending_.begin(), pending_.end(), [&](const Pending& p) {
    return p.waiting && p.sequence == sequence;
  });
  if (pending == pending_.end()) return false;
  pending->waiting = false;
  const std::int64_t round_trip = arrived_us - pending->sent_us;
  if (round_trip < 0 || round_trip >= kReplyTimeoutUs) return false;
  samples_[sample_next_] = round_trip;
  sample_next_ = (sample_next_ + 1) % kSamples;
  sample_count_ = std::min(sample_count_ + 1, kSamples);
  last_reply_us_ = now_us;
  return true;
}

std::optional<int> PingEstimator::EstimateMs(std::int64_t now_us) const {
  if (sample_count_ == 0 || now_us - last_reply_us_ >= kStaleUs) return std::nullopt;
  std::array<std::int64_t, kSamples> sorted = samples_;
  const auto end = sorted.begin() + static_cast<std::ptrdiff_t>(sample_count_);
  const auto middle = sorted.begin() + static_cast<std::ptrdiff_t>((sample_count_ - 1) / 2);
  std::nth_element(sorted.begin(), middle, end);
  return static_cast<int>((*middle + 500) / 1000);
}

// The sequence carries on, so a late reply to the last server matches nothing.
void PingEstimator::Reset() {
  const std::uint16_t sequence = sequence_;
  *this = PingEstimator();
  sequence_ = sequence;
}

StunSocket::StunSocket(std::uint16_t port) : port_(port) {
  fd_ = ::socket(AF_INET, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
  if (fd_ < 0) {
    open_error_ = errno;
    return;
  }
  const int on = 1;
  if (::setsockopt(fd_, SOL_SOCKET, SO_TIMESTAMPNS, &on, sizeof(on)) != 0) {
    std::fprintf(stderr,
                 "  [server-info] STUN arrival stamps unavailable (%s); ping may read high\n",
                 std::strerror(errno));
  }
  // Replies are told apart from stray ones by this per-socket prefix.
  if (::getrandom(id_prefix_.data(), id_prefix_.size(), 0) !=
      static_cast<ssize_t>(id_prefix_.size())) {
    const std::int64_t seed =
        ClockMicros(CLOCK_REALTIME) ^ (static_cast<std::int64_t>(::getpid()) << 32);
    std::memcpy(id_prefix_.data(), &seed, sizeof(seed));
  }
}

StunSocket::~StunSocket() {
  if (fd_ >= 0) ::close(fd_);
}

std::optional<std::int64_t> StunSocket::Send(std::uint32_t address, std::uint16_t sequence) {
  if (fd_ < 0) return std::nullopt;
  std::array<unsigned char, kHeaderBytes> request{};
  request[0] = kBindingRequest >> 8;
  request[1] = kBindingRequest & 0xFF;
  request[4] = kMagicCookie >> 24;
  request[5] = (kMagicCookie >> 16) & 0xFF;
  request[6] = (kMagicCookie >> 8) & 0xFF;
  request[7] = kMagicCookie & 0xFF;
  std::copy(id_prefix_.begin(), id_prefix_.end(), request.begin() + 8);
  request[18] = static_cast<unsigned char>(sequence >> 8);
  request[19] = static_cast<unsigned char>(sequence & 0xFF);
  sockaddr_in to{};
  to.sin_family = AF_INET;
  to.sin_port = htons(port_);
  to.sin_addr.s_addr = address;
  const std::int64_t stamp = ClockMicros(CLOCK_MONOTONIC);
  const ssize_t sent = ::sendto(fd_, request.data(), request.size(), MSG_DONTWAIT,
                                reinterpret_cast<const sockaddr*>(&to), sizeof(to));
  if (sent != static_cast<ssize_t>(request.size())) return std::nullopt;
  return stamp;
}

std::vector<PingReply> StunSocket::Drain() {
  std::vector<PingReply> replies;
  if (fd_ < 0) return replies;
  // The kernel stamps arrivals on the wall clock; this moves them to the
  // monotonic one, so only a step while a reply waits here can skew it.
  const std::int64_t wall_ahead = ClockMicros(CLOCK_REALTIME) - ClockMicros(CLOCK_MONOTONIC);
  for (int i = 0; i < kMaxRepliesPerDrain; ++i) {
    unsigned char packet[512];
    alignas(cmsghdr) unsigned char control[CMSG_SPACE(sizeof(timespec))];
    sockaddr_in from{};
    iovec buffer{packet, sizeof(packet)};
    msghdr message{};
    message.msg_name = &from;
    message.msg_namelen = sizeof(from);
    message.msg_iov = &buffer;
    message.msg_iovlen = 1;
    message.msg_control = control;
    message.msg_controllen = sizeof(control);
    const ssize_t received = ::recvmsg(fd_, &message, MSG_DONTWAIT);
    if (received < 0) break;
    if (received < static_cast<ssize_t>(kHeaderBytes) || from.sin_port != htons(port_) ||
        ReadBig16(packet) != kBindingSuccess ||
        ReadBig32(packet + 4) != kMagicCookie ||
        !std::equal(id_prefix_.begin(), id_prefix_.end(), packet + 8)) {
      continue;
    }
    std::int64_t arrived = 0;
    for (cmsghdr* header = CMSG_FIRSTHDR(&message); header != nullptr;
         header = CMSG_NXTHDR(&message, header)) {
      if (header->cmsg_level == SOL_SOCKET && header->cmsg_type == SCM_TIMESTAMPNS) {
        timespec stamp{};
        std::memcpy(&stamp, CMSG_DATA(header), sizeof(stamp));
        arrived = static_cast<std::int64_t>(stamp.tv_sec) * 1000000 + stamp.tv_nsec / 1000 -
                  wall_ahead;
      }
    }
    replies.push_back(
        {from.sin_addr.s_addr, ReadBig16(packet + 18),
         arrived != 0 ? arrived : ClockMicros(CLOCK_MONOTONIC)});
  }
  return replies;
}

}  // namespace mocktail::runtime
