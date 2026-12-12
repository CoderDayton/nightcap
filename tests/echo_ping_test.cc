#include "runtime/echo_ping.h"

#include <arpa/inet.h>
#include <gtest/gtest.h>
#include <time.h>

#include <chrono>
#include <thread>

namespace mocktail::runtime {
namespace {

constexpr std::int64_t kMs = 1000;
constexpr std::int64_t kSecond = 1000 * kMs;

// Sends one echo at now and answers it rtt later, on a clock 7 s ahead.
void Exchange(EchoPingEstimator* estimator, std::int64_t now, std::int64_t rtt) {
  const std::optional<std::uint16_t> sequence = estimator->Due(now);
  ASSERT_TRUE(sequence.has_value());
  const std::int64_t stamp = now + 7 * kSecond;
  estimator->OnSent(*sequence, stamp);
  estimator->OnReply({*sequence, stamp + rtt}, now + kSecond / 4);
}

TEST(EchoPingEstimatorTest, SendsOnceASecond) {
  EchoPingEstimator estimator;
  const std::optional<std::uint16_t> first = estimator.Due(10 * kSecond);
  ASSERT_TRUE(first.has_value());
  EXPECT_FALSE(estimator.Due(10 * kSecond + 500 * kMs).has_value());
  const std::optional<std::uint16_t> second = estimator.Due(11 * kSecond);
  ASSERT_TRUE(second.has_value());
  EXPECT_NE(*first, *second);
}

TEST(EchoPingEstimatorTest, ReportsTheMedianOfRecentRepliesWhateverThePolling) {
  EchoPingEstimator estimator;
  EXPECT_FALSE(estimator.EstimateMs(0).has_value());
  std::int64_t now = 10 * kSecond;
  for (const std::int64_t rtt : {40 * kMs, 42 * kMs, 300 * kMs, 41 * kMs, 43 * kMs}) {
    Exchange(&estimator, now, rtt);
    now += kSecond;
  }
  EXPECT_EQ(estimator.EstimateMs(now), 42);
}

TEST(EchoPingEstimatorTest, IgnoresLateUnknownAndRepeatedReplies) {
  EchoPingEstimator estimator;
  const std::uint16_t sequence = *estimator.Due(10 * kSecond);
  estimator.OnSent(sequence, 0);
  estimator.OnReply({static_cast<std::uint16_t>(sequence + 9), 30 * kMs}, 10 * kSecond);
  estimator.OnReply({sequence, 3 * kSecond}, 10 * kSecond);
  EXPECT_FALSE(estimator.EstimateMs(10 * kSecond).has_value());

  const std::uint16_t next = *estimator.Due(11 * kSecond);
  estimator.OnSent(next, 0);
  estimator.OnReply({next, 50 * kMs}, 11 * kSecond);
  estimator.OnReply({next, 900 * kMs}, 11 * kSecond);
  EXPECT_EQ(estimator.EstimateMs(11 * kSecond), 50);
}

TEST(EchoPingEstimatorTest, ForgetsThePingOnceRepliesStopOrOnReset) {
  EchoPingEstimator estimator;
  Exchange(&estimator, 10 * kSecond, 30 * kMs);
  EXPECT_EQ(estimator.EstimateMs(12 * kSecond), 30);
  EXPECT_FALSE(estimator.EstimateMs(16 * kSecond).has_value());

  Exchange(&estimator, 20 * kSecond, 30 * kMs);
  estimator.Reset();
  EXPECT_FALSE(estimator.EstimateMs(20 * kSecond).has_value());
  EXPECT_TRUE(estimator.Due(20 * kSecond).has_value());
}

TEST(IcmpEchoSocketTest, LoopbackAnswersAnEcho) {
  IcmpEchoSocket echo;
  if (!echo.open()) GTEST_SKIP() << "no ping socket for this group: " << echo.open_error();
  const std::uint32_t loopback = htonl(INADDR_LOOPBACK);
  const std::optional<std::int64_t> sent = echo.Send(loopback, 77);
  ASSERT_TRUE(sent.has_value());
  std::vector<EchoReply> replies;
  for (int i = 0; i < 100 && replies.empty(); ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
    replies = echo.Drain(loopback);
  }
  ASSERT_EQ(replies.size(), 1u);
  EXPECT_EQ(replies[0].sequence, 77);
  EXPECT_GE(replies[0].arrived_us, *sent);
  EXPECT_LT(replies[0].arrived_us - *sent, 100 * kMs);
  EXPECT_TRUE(echo.Drain(htonl(INADDR_LOOPBACK + 1)).empty());
}

}
}
