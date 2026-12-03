#include "plugins/nightcap/game_phase_feed.h"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <mutex>
#include <optional>
#include <thread>
#include <vector>

namespace nightcap::plugins {
namespace {

using namespace std::chrono_literals;

class GamePhaseFeedTest : public ::testing::Test {
 protected:
  GamePhaseFeed::Publish Collect() {
    return [this](const nlohmann::json& payload) {
      std::lock_guard<std::mutex> lock(mutex_);
      published_.push_back(payload);
    };
  }
  std::vector<nlohmann::json> Published(std::size_t count) {
    for (int i = 0; i < 300; ++i) {
      {
        std::lock_guard<std::mutex> lock(mutex_);
        if (published_.size() >= count) return published_;
      }
      std::this_thread::sleep_for(10ms);
    }
    std::lock_guard<std::mutex> lock(mutex_);
    return published_;
  }

  std::mutex mutex_;
  std::vector<nlohmann::json> published_;
  std::atomic<int> lookups_{0};
};

TEST_F(GamePhaseFeedTest, AddsTheUniverseAndKeepsTheOrder) {
  GamePhaseFeed feed(
      [this](std::int64_t place, const std::atomic<bool>*) -> std::optional<std::int64_t> {
        ++lookups_;
        std::this_thread::sleep_for(50ms);
        return place == 1818 ? std::optional<std::int64_t>(13058) : std::nullopt;
      },
      Collect());
  feed.Notify("joining", 1818, "");
  feed.Notify("playing", 1818, "job-1");
  feed.Notify("browsing", 0, "");
  const auto events = Published(3);
  ASSERT_EQ(events.size(), 3u);
  EXPECT_EQ(events[0], (nlohmann::json{{"phase", "joining"}, {"placeId", 1818},
                                       {"universeId", 13058}}));
  EXPECT_EQ(events[1], (nlohmann::json{{"phase", "playing"}, {"placeId", 1818},
                                       {"universeId", 13058}, {"jobId", "job-1"}}));
  EXPECT_EQ(events[2], (nlohmann::json{{"phase", "browsing"}}));
  // browsing has no place, so nothing to look up.
  EXPECT_EQ(lookups_.load(), 2);
}

TEST_F(GamePhaseFeedTest, AFailedLookupStillPublishesAndIsTriedAgain) {
  GamePhaseFeed feed(
      [this](std::int64_t, const std::atomic<bool>*) -> std::optional<std::int64_t> {
        ++lookups_;
        return std::nullopt;
      },
      Collect());
  feed.Notify("joining", 920587237, "");
  feed.Notify("playing", 920587237, "");
  const auto events = Published(2);
  ASSERT_EQ(events.size(), 2u);
  EXPECT_FALSE(events[0].contains("universeId"));
  EXPECT_EQ(events[1]["placeId"], 920587237);
  EXPECT_EQ(lookups_.load(), 2);
}

TEST_F(GamePhaseFeedTest, StoppingCancelsALookupAndPublishesNothingMore) {
  const auto started = std::chrono::steady_clock::now();
  {
    GamePhaseFeed feed(
        [](std::int64_t, const std::atomic<bool>* cancel) -> std::optional<std::int64_t> {
          while (!cancel->load()) std::this_thread::sleep_for(5ms);
          return 1;
        },
        Collect());
    feed.Notify("joining", 1818, "");
    feed.Notify("browsing", 0, "");
    std::this_thread::sleep_for(30ms);
  }
  EXPECT_LT(std::chrono::steady_clock::now() - started, 1s);
  std::lock_guard<std::mutex> lock(mutex_);
  EXPECT_TRUE(published_.empty());
}

}
}
