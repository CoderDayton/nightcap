#include "runtime/server_monitor.h"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <thread>
#include <utility>
#include <vector>

namespace mocktail::runtime {
namespace {

constexpr std::int64_t kSecond = 1000000;

struct Fakes {
  std::atomic<int> lookups{0};
  std::atomic<std::uint64_t> frames{0};

  ServerMonitor::Options Options() {
    ServerMonitor::Options options;
    options.hook = false;
    options.look_up = [this](const std::string& address, const std::atomic<bool>*) {
      ++lookups;
      return address == "128.116.1.2" ? std::string("Frankfurt, Hesse, DE")
                                       : std::string();
    };
    options.frames = [this] { return frames.load(); };
    return options;
  }
};

// The lookup runs on another thread: tick until it lands.
std::string LocationAfterTicks(ServerMonitor* monitor, std::int64_t* now) {
  for (int i = 0; i < 200; ++i) {
    *now += 1000;
    monitor->NotePacket(false, 100, *now);
    monitor->Tick(*now);
    const std::string location = monitor->Snapshot().location;
    if (!location.empty()) return location;
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  return {};
}

TEST(ServerMonitorTest, LooksUpTheLocationOnlyWhileSomeoneWantsIt) {
  Fakes fakes;
  ServerMonitor monitor(fakes.Options());
  std::int64_t now = 10 * kSecond;
  monitor.NoteJoin("128.116.1.2", 50000);
  monitor.NotePacket(false, 100, now);
  monitor.Tick(now);
  const ServerSnapshot first = monitor.Snapshot();
  EXPECT_TRUE(first.in_game);
  EXPECT_EQ(first.address, "128.116.1.2");
  EXPECT_EQ(first.port, 50000);
  EXPECT_EQ(first.join, 1u);
  for (int i = 0; i < 5; ++i) monitor.Tick(now += 1000);
  EXPECT_EQ(fakes.lookups.load(), 0) << "nobody asked for the location";

  monitor.WantLocation(ServerMonitor::Wanter::kPlugins, true);
  EXPECT_EQ(LocationAfterTicks(&monitor, &now), "Frankfurt, Hesse, DE");
  EXPECT_EQ(fakes.lookups.load(), 1);

  // The same server again: from the cache, with a new join number.
  monitor.NoteJoin("128.116.1.2", 50000);
  EXPECT_EQ(LocationAfterTicks(&monitor, &now), "Frankfurt, Hesse, DE");
  EXPECT_EQ(monitor.Snapshot().join, 2u);
  EXPECT_EQ(fakes.lookups.load(), 1);

  // Another server, once nobody wants it: the old location is gone.
  monitor.WantLocation(ServerMonitor::Wanter::kPlugins, false);
  monitor.NoteJoin("10.0.0.9", 50001);
  for (int i = 0; i < 5; ++i) monitor.Tick(now += 1000);
  EXPECT_EQ(monitor.Snapshot().location, "");
  EXPECT_EQ(fakes.lookups.load(), 1);
}

TEST(ServerMonitorTest, TellsTheListenerEachSecondAndOnceWhenTheGameIsLeft) {
  Fakes fakes;
  ServerMonitor monitor(fakes.Options());
  std::vector<ServerSnapshot> heard;
  monitor.SetListener([&](const ServerSnapshot& snapshot) { heard.push_back(snapshot); });
  std::int64_t now = 10 * kSecond;
  monitor.Tick(now);
  monitor.NoteJoin("128.116.1.2", 50000);
  // Three seconds in a game at 60 frames a second, ticking every 250 ms.
  for (int tick = 1; tick <= 12; ++tick) {
    now += kSecond / 4;
    fakes.frames += 15;
    monitor.NotePacket(false, 100, now);
    monitor.Tick(now);
  }
  ASSERT_EQ(heard.size(), 3u);
  EXPECT_TRUE(heard.back().in_game);
  EXPECT_EQ(heard.back().fps, 60);
  // Silence: the game is left after 5 seconds without packets.
  for (int tick = 0; tick < 40; ++tick) monitor.Tick(now += kSecond / 4);
  ASSERT_GE(heard.size(), 4u);
  EXPECT_FALSE(heard.back().in_game);
  const std::size_t after_leaving = heard.size();
  for (int tick = 0; tick < 12; ++tick) monitor.Tick(now += kSecond / 4);
  EXPECT_EQ(heard.size(), after_leaving) << "nothing more until the next game";
}

TEST(ServerMonitorTest, PrefersTheEchoPingAndFallsBackToPacketTiming) {
  Fakes fakes;
  ServerMonitor::Options options = fakes.Options();
  std::uint32_t pinged = 0;
  std::vector<EchoReply> waiting;
  bool answering = true;
  options.echo_send = [&](std::uint32_t address,
                          std::uint16_t sequence) -> std::optional<std::int64_t> {
    pinged = address;
    if (answering) waiting.push_back({sequence, 1000 * kSecond + 37000});
    return 1000 * kSecond;
  };
  options.echo_drain = [&](std::uint32_t) { return std::exchange(waiting, {}); };
  ServerMonitor monitor(options);
  std::int64_t now = 10 * kSecond;
  monitor.NoteJoin("128.116.1.2", 50000);
  for (int tick = 0; tick < 8; ++tick) {
    now += kSecond / 4;
    monitor.NotePacket(false, 100, now);
    monitor.Tick(now);
  }
  EXPECT_EQ(pinged, 0x02017480u) << "128.116.1.2 in network order";
  EXPECT_EQ(monitor.Snapshot().ping_ms, 37);

  // The server stops answering: back to packet timing, which has nothing here.
  answering = false;
  for (int tick = 0; tick < 28; ++tick) {
    now += kSecond / 4;
    monitor.NotePacket(false, 100, now);
    monitor.Tick(now);
  }
  EXPECT_FALSE(monitor.Snapshot().ping_ms.has_value());
}

TEST(ServerMonitorTest, StopsPingingOnceTheGameIsLeft) {
  Fakes fakes;
  ServerMonitor::Options options = fakes.Options();
  int sends = 0;
  options.echo_send = [&](std::uint32_t, std::uint16_t) -> std::optional<std::int64_t> {
    ++sends;
    return 0;
  };
  options.echo_drain = [](std::uint32_t) { return std::vector<EchoReply>(); };
  ServerMonitor monitor(options);
  std::int64_t now = 10 * kSecond;
  monitor.NoteJoin("128.116.1.2", 50000);
  monitor.NotePacket(false, 100, now);
  for (int tick = 0; tick < 120; ++tick) monitor.Tick(now += kSecond / 4);
  const int after_leaving = sends;
  EXPECT_GT(after_leaving, 0);
  for (int tick = 0; tick < 40; ++tick) monitor.Tick(now += kSecond / 4);
  EXPECT_EQ(sends, after_leaving);
}

}  // namespace
}  // namespace mocktail::runtime
