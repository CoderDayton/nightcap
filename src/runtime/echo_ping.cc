#include "runtime/echo_ping.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/ip_icmp.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>

namespace mocktail::runtime {
namespace {

constexpr int kMaxRepliesPerDrain = 32;

std::int64_t RealtimeMicros() {
  timespec now{};
  clock_gettime(CLOCK_REALTIME, &now);
  return static_cast<std::int64_t>(now.tv_sec) * 1000000 + now.tv_nsec / 1000;
}

}  // namespace

std::optional<std::uint16_t> EchoPingEstimator::Due(std::int64_t now_us) {
  if (now_us < next_send_us_) return std::nullopt;
  next_send_us_ = now_us + kIntervalUs;
  return sequence_++;
}

void EchoPingEstimator::OnSent(std::uint16_t sequence, std::int64_t sent_us) {
  pending_[pending_next_] = Pending{sequence, sent_us, true};
  pending_next_ = (pending_next_ + 1) % kPending;
}

void EchoPingEstimator::OnReply(const EchoReply& reply, std::int64_t now_us) {
  const auto pending = std::find_if(pending_.begin(), pending_.end(), [&](const Pending& p) {
    return p.waiting && p.sequence == reply.sequence;
  });
  if (pending == pending_.end()) return;
  pending->waiting = false;
  const std::int64_t round_trip = reply.arrived_us - pending->sent_us;
  if (round_trip < 0 || round_trip >= kReplyTimeoutUs) return;
  samples_[sample_next_] = round_trip;
  sample_next_ = (sample_next_ + 1) % kSamples;
  sample_count_ = std::min(sample_count_ + 1, kSamples);
  last_reply_us_ = now_us;
}

std::optional<int> EchoPingEstimator::EstimateMs(std::int64_t now_us) const {
  if (sample_count_ == 0 || now_us - last_reply_us_ >= kStaleUs) return std::nullopt;
  std::array<std::int64_t, kSamples> sorted = samples_;
  const auto middle = sorted.begin() + static_cast<std::ptrdiff_t>((sample_count_ - 1) / 2);
  std::nth_element(sorted.begin(), middle,
                   sorted.begin() + static_cast<std::ptrdiff_t>(sample_count_));
  return static_cast<int>((*middle + 500) / 1000);
}

void EchoPingEstimator::Reset() { *this = EchoPingEstimator(); }

IcmpEchoSocket::IcmpEchoSocket() {
  fd_ = ::socket(AF_INET, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, IPPROTO_ICMP);
  if (fd_ < 0) {
    open_error_ = errno;
    return;
  }
  const int on = 1;
  (void)::setsockopt(fd_, SOL_SOCKET, SO_TIMESTAMPNS, &on, sizeof(on));
}

IcmpEchoSocket::~IcmpEchoSocket() {
  if (fd_ >= 0) ::close(fd_);
}

std::optional<std::int64_t> IcmpEchoSocket::Send(std::uint32_t address,
                                                 std::uint16_t sequence) {
  if (fd_ < 0) return std::nullopt;
  // The kernel fills in the identifier and checksum on a ping socket.
  icmphdr request{};
  request.type = ICMP_ECHO;
  request.un.echo.sequence = htons(sequence);
  sockaddr_in to{};
  to.sin_family = AF_INET;
  to.sin_addr.s_addr = address;
  const std::int64_t stamp = RealtimeMicros();
  const ssize_t sent = ::sendto(fd_, &request, sizeof(request), 0,
                                reinterpret_cast<const sockaddr*>(&to), sizeof(to));
  if (sent != static_cast<ssize_t>(sizeof(request))) return std::nullopt;
  return stamp;
}

std::vector<EchoReply> IcmpEchoSocket::Drain(std::uint32_t address) {
  std::vector<EchoReply> replies;
  if (fd_ < 0) return replies;
  for (int i = 0; i < kMaxRepliesPerDrain; ++i) {
    unsigned char packet[64];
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
    icmphdr reply{};
    if (from.sin_addr.s_addr != address ||
        received < static_cast<ssize_t>(sizeof(reply))) {
      continue;
    }
    std::copy_n(packet, sizeof(reply), reinterpret_cast<unsigned char*>(&reply));
    if (reply.type != ICMP_ECHOREPLY) continue;
    std::int64_t arrived = 0;
    for (cmsghdr* header = CMSG_FIRSTHDR(&message); header != nullptr;
         header = CMSG_NXTHDR(&message, header)) {
      if (header->cmsg_level == SOL_SOCKET && header->cmsg_type == SCM_TIMESTAMPNS) {
        timespec stamp{};
        std::copy_n(CMSG_DATA(header), sizeof(stamp), reinterpret_cast<unsigned char*>(&stamp));
        arrived = static_cast<std::int64_t>(stamp.tv_sec) * 1000000 + stamp.tv_nsec / 1000;
      }
    }
    replies.push_back({ntohs(reply.un.echo.sequence), arrived != 0 ? arrived : RealtimeMicros()});
  }
  return replies;
}

}  // namespace mocktail::runtime
