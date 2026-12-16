#include "runtime/stun_ping.h"

#include <arpa/inet.h>
#include <gtest/gtest.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <time.h>

#include <chrono>
#include <cstdlib>
#include <cstring>
#include <thread>

namespace mocktail::runtime {
namespace {

constexpr std::int64_t kMs = 1000;
constexpr std::int64_t kSecond = 1000 * kMs;

// Sends one request at now and answers it rtt later, on a clock 7 s ahead.
void Exchange(PingEstimator* estimator, std::int64_t now, std::int64_t rtt) {
  const std::optional<std::uint16_t> sequence = estimator->Due(now);
  ASSERT_TRUE(sequence.has_value());
  const std::int64_t stamp = now + 7 * kSecond;
  estimator->OnSent(*sequence, stamp);
  EXPECT_TRUE(estimator->OnReply(*sequence, stamp + rtt, now + kSecond / 4));
}

TEST(PingEstimatorTest, SendsOnceASecond) {
  PingEstimator estimator;
  const std::optional<std::uint16_t> first = estimator.Due(10 * kSecond);
  ASSERT_TRUE(first.has_value());
  EXPECT_FALSE(estimator.Due(10 * kSecond + 500 * kMs).has_value());
  const std::optional<std::uint16_t> second = estimator.Due(11 * kSecond);
  ASSERT_TRUE(second.has_value());
  EXPECT_NE(*first, *second);
}

TEST(PingEstimatorTest, ReportsTheMedianOfRecentRepliesWhateverThePolling) {
  PingEstimator estimator;
  EXPECT_FALSE(estimator.EstimateMs(0).has_value());
  std::int64_t now = 10 * kSecond;
  for (const std::int64_t rtt : {40 * kMs, 42 * kMs, 300 * kMs, 41 * kMs, 43 * kMs}) {
    Exchange(&estimator, now, rtt);
    now += kSecond;
  }
  EXPECT_EQ(estimator.EstimateMs(now), 42);
}

TEST(PingEstimatorTest, IgnoresLateUnknownAndRepeatedReplies) {
  PingEstimator estimator;
  const std::uint16_t sequence = *estimator.Due(10 * kSecond);
  estimator.OnSent(sequence, 0);
  EXPECT_FALSE(estimator.OnReply(static_cast<std::uint16_t>(sequence + 9), 30 * kMs, 10 * kSecond));
  EXPECT_FALSE(estimator.OnReply(sequence, 3 * kSecond, 10 * kSecond));
  EXPECT_FALSE(estimator.EstimateMs(10 * kSecond).has_value());

  const std::uint16_t next = *estimator.Due(11 * kSecond);
  estimator.OnSent(next, 0);
  EXPECT_TRUE(estimator.OnReply(next, 50 * kMs, 11 * kSecond));
  EXPECT_FALSE(estimator.OnReply(next, 900 * kMs, 11 * kSecond));
  EXPECT_EQ(estimator.EstimateMs(11 * kSecond), 50);
}

TEST(PingEstimatorTest, ForgetsThePingOnceRepliesStopOrOnReset) {
  PingEstimator estimator;
  Exchange(&estimator, 10 * kSecond, 30 * kMs);
  EXPECT_EQ(estimator.EstimateMs(12 * kSecond), 30);
  EXPECT_FALSE(estimator.EstimateMs(16 * kSecond).has_value());

  Exchange(&estimator, 20 * kSecond, 30 * kMs);
  estimator.Reset();
  EXPECT_FALSE(estimator.EstimateMs(20 * kSecond).has_value());
  // A late reply to the old server must not match a new request.
  EXPECT_EQ(estimator.Due(20 * kSecond), std::optional<std::uint16_t>(2));
}

// A STUN server on loopback that answers each binding request, plus one
// reply with the wrong cookie that must be ignored.
TEST(StunSocketTest, ReadsTheAnswerToItsBindingRequest) {
  const int server = socket(AF_INET, SOCK_DGRAM, 0);
  sockaddr_in address{};
  address.sin_family = AF_INET;
  address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  ASSERT_EQ(bind(server, reinterpret_cast<sockaddr*>(&address), sizeof(address)), 0);
  socklen_t length = sizeof(address);
  getsockname(server, reinterpret_cast<sockaddr*>(&address), &length);

  StunSocket stun(ntohs(address.sin_port));
  ASSERT_TRUE(stun.open()) << stun.open_error();
  const std::optional<std::int64_t> sent = stun.Send(htonl(INADDR_LOOPBACK), 77);
  ASSERT_TRUE(sent.has_value());
  // Stamps are on the monotonic clock, so a wall-clock step can't skew them.
  timespec monotonic{};
  clock_gettime(CLOCK_MONOTONIC, &monotonic);
  const std::int64_t monotonic_us =
      static_cast<std::int64_t>(monotonic.tv_sec) * kSecond + monotonic.tv_nsec / 1000;
  EXPECT_LT(std::llabs(monotonic_us - *sent), kSecond);

  unsigned char request[64];
  sockaddr_in client{};
  socklen_t client_length = sizeof(client);
  ASSERT_EQ(recvfrom(server, request, sizeof(request), 0,
                     reinterpret_cast<sockaddr*>(&client), &client_length),
            20);
  EXPECT_EQ(request[0], 0x00);
  EXPECT_EQ(request[1], 0x01);
  EXPECT_EQ(request[2], 0x00);
  EXPECT_EQ(request[3], 0x00);
  const unsigned char cookie[4] = {0x21, 0x12, 0xA4, 0x42};
  EXPECT_EQ(std::memcmp(request + 4, cookie, 4), 0);

  unsigned char wrong[20];
  std::memcpy(wrong, request, 20);
  wrong[1] = 0x01;
  wrong[0] = 0x01;
  wrong[4] = 0x00;
  sendto(server, wrong, 20, 0, reinterpret_cast<sockaddr*>(&client), client_length);
  unsigned char answer[32] = {};
  std::memcpy(answer, request, 20);
  answer[0] = 0x01;
  answer[1] = 0x01;
  answer[3] = 12;
  sendto(server, answer, sizeof(answer), 0, reinterpret_cast<sockaddr*>(&client), client_length);

  std::vector<PingReply> replies;
  for (int i = 0; i < 100 && replies.empty(); ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
    replies = stun.Drain();
  }
  ASSERT_EQ(replies.size(), 1u);
  EXPECT_EQ(replies[0].sequence, 77);
  EXPECT_EQ(replies[0].from, htonl(INADDR_LOOPBACK));
  EXPECT_GE(replies[0].arrived_us, *sent);
  EXPECT_LT(replies[0].arrived_us - *sent, 100 * kMs);

  // The answer to another socket's request, sent here, is not ours.
  const sockaddr_in ours = client;
  StunSocket other(ntohs(address.sin_port));
  ASSERT_TRUE(other.Send(htonl(INADDR_LOOPBACK), 77).has_value());
  client_length = sizeof(client);
  ASSERT_EQ(recvfrom(server, request, sizeof(request), 0,
                     reinterpret_cast<sockaddr*>(&client), &client_length),
            20);
  std::memcpy(answer, request, 20);
  answer[0] = 0x01;
  answer[1] = 0x01;
  answer[3] = 12;
  sendto(server, answer, sizeof(answer), 0, reinterpret_cast<const sockaddr*>(&ours),
         sizeof(ours));
  std::this_thread::sleep_for(std::chrono::milliseconds(50));
  EXPECT_TRUE(stun.Drain().empty());
  close(server);
}

}
}
