#include "runtime/server_monitor.h"

#include <arpa/inet.h>
#include <gtest/gtest.h>

#include <algorithm>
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
  std::atomic<bool> session{false};

  ServerMonitor::Options Options() {
    ServerMonitor::Options options;
    options.hook = false;
    options.look_up = [this](const std::string& address, const std::atomic<bool>*) {
      ++lookups;
      return address == "128.116.1.2" ? ServerPlace{"Frankfurt, Hesse, DE", "nightcap"}
                                       : ServerPlace{};
    };
    options.frames = [this] { return frames.load(); };
    options.session_active = [this] { return session.load(); };
    return options;
  }
};

// The lookup runs on another thread: tick until it lands.
std::string LocationAfterTicks(ServerMonitor* monitor, std::int64_t* now) {
  for (int i = 0; i < 200; ++i) {
    *now += 1000;
    monitor->NotePacket(false, *now);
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
  monitor.NotePacket(false, now);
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

std::size_t Count(const std::string& text, const std::string& line) {
  std::size_t count = 0;
  for (std::size_t at = text.find(line); at != std::string::npos;
       at = text.find(line, at + 1)) {
    ++count;
  }
  return count;
}

TEST(ServerMonitorTest, LogsEachJoinAndWhereItsLocationCameFrom) {
  Fakes fakes;
  ServerMonitor monitor(fakes.Options());
  monitor.WantLocation(ServerMonitor::Wanter::kOverlay, true);
  std::int64_t now = 10 * kSecond;
  testing::internal::CaptureStderr();
  monitor.NoteJoin("128.116.1.2", 50000, 26620);
  LocationAfterTicks(&monitor, &now);
  monitor.NoteJoin("128.116.1.2", 50000);
  monitor.Tick(now += 1000);
  const std::string log = testing::internal::GetCapturedStderr();
  EXPECT_EQ(Count(log, "[server-info] joined server=128.116.1.2:50000 datacenter=26620\n"), 1u);
  EXPECT_EQ(Count(log, "[server-info] joined server=128.116.1.2:50000 datacenter=unknown\n"),
            1u);
  EXPECT_EQ(Count(log, "[server-info] server=128.116.1.2 source=nightcap location=Frankfurt, "
                       "Hesse, DE\n"),
            2u)
      << "a rejoin from the cache is logged too";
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
    monitor.NotePacket(false, now);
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

TEST(ServerMonitorTest, StaysInTheSessionThroughALostConnection) {
  Fakes fakes;
  ServerMonitor monitor(fakes.Options());
  std::int64_t now = 10 * kSecond;
  fakes.session = true;
  monitor.Tick(now);
  EXPECT_FALSE(monitor.Snapshot().in_session) << "still loading, no server yet";
  monitor.NoteJoin("128.116.1.2", 50000);
  monitor.NotePacket(false, now += kSecond);
  monitor.Tick(now);
  EXPECT_TRUE(monitor.Snapshot().in_session);

  for (int tick = 0; tick < 80; ++tick) {
    fakes.frames += 15;
    monitor.Tick(now += kSecond / 4);
  }
  EXPECT_FALSE(monitor.Snapshot().in_game);
  EXPECT_TRUE(monitor.Snapshot().in_session);
  EXPECT_EQ(monitor.Snapshot().fps, 60);

  fakes.session = false;
  monitor.Tick(now += kSecond / 4);
  EXPECT_FALSE(monitor.Snapshot().in_session);
}

std::uint32_t Host(std::uint8_t last) {
  return htonl((128u << 24) | (116u << 16) | (1u << 8) | last);
}

TEST(ServerMonitorTest, PingsTheFirstStunServerToAnswerBesideTheGame) {
  Fakes fakes;
  ServerMonitor::Options options = fakes.Options();
  std::vector<std::uint32_t> sent_to;
  std::vector<PingReply> waiting;
  std::uint32_t answering = Host(70);
  options.ping_send = [&](std::uint32_t address,
                          std::uint16_t sequence) -> std::optional<std::int64_t> {
    sent_to.push_back(address);
    if (address == answering) waiting.push_back({address, sequence, 1000 * kSecond + 37000});
    if (address == Host(72)) waiting.push_back({address, sequence, 1000 * kSecond + 39000});
    return 1000 * kSecond;
  };
  options.ping_drain = [&] { return std::exchange(waiting, {}); };
  ServerMonitor monitor(options);
  monitor.WantPing(ServerMonitor::Wanter::kOverlay, true);
  std::int64_t now = 10 * kSecond;
  monitor.NoteJoin("128.116.1.2", 50000);
  for (int tick = 0; tick < 12; ++tick) {
    now += kSecond / 4;
    monitor.NotePacket(false, now);
    monitor.Tick(now);
  }
  ASSERT_GT(sent_to.size(), 15u);
  for (std::uint8_t host = 65; host <= 79; ++host) {
    EXPECT_EQ(sent_to[host - 65], Host(host));
  }
  for (std::size_t i = 15; i < sent_to.size(); ++i) EXPECT_EQ(sent_to[i], Host(70));
  EXPECT_EQ(monitor.Snapshot().ping_ms, 37);

  // .70 goes quiet: the ping goes, and the block is searched again.
  answering = 0;
  const std::size_t before = sent_to.size();
  for (int tick = 0; tick < 40; ++tick) {
    now += kSecond / 4;
    monitor.NotePacket(false, now);
    monitor.Tick(now);
  }
  EXPECT_NE(std::find(sent_to.begin() + static_cast<std::ptrdiff_t>(before), sent_to.end(),
                      Host(65)),
            sent_to.end());
  EXPECT_EQ(monitor.Snapshot().ping_ms, 39) << "now .72, which still answers";
}

TEST(ServerMonitorTest, MeasuresThePingAgainAfterALongOutage) {
  Fakes fakes;
  ServerMonitor::Options options = fakes.Options();
  std::vector<PingReply> waiting;
  bool online = true;
  options.ping_send = [&](std::uint32_t address,
                          std::uint16_t sequence) -> std::optional<std::int64_t> {
    if (online && address == Host(70)) {
      waiting.push_back({address, sequence, 1000 * kSecond + 37000});
    }
    return 1000 * kSecond;
  };
  options.ping_drain = [&] { return std::exchange(waiting, {}); };
  ServerMonitor monitor(options);
  monitor.WantPing(ServerMonitor::Wanter::kOverlay, true);
  std::int64_t now = 10 * kSecond;
  monitor.NoteJoin("128.116.1.2", 50000);
  const auto play = [&](int seconds) {
    for (int tick = 0; tick < seconds * 4; ++tick) {
      now += kSecond / 4;
      monitor.NotePacket(false, now);
      monitor.Tick(now);
    }
  };
  play(3);
  EXPECT_EQ(monitor.Snapshot().ping_ms, 37);
  online = false;
  play(60);
  EXPECT_FALSE(monitor.Snapshot().ping_ms.has_value());
  online = true;
  play(8);
  EXPECT_EQ(monitor.Snapshot().ping_ms, 37);
}

TEST(ServerMonitorTest, IgnoresAnswersFromOutsideTheStunHosts) {
  Fakes fakes;
  ServerMonitor::Options options = fakes.Options();
  std::vector<PingReply> waiting;
  options.ping_send = [&](std::uint32_t address,
                          std::uint16_t sequence) -> std::optional<std::int64_t> {
    if (address == Host(65)) {
      waiting.push_back({htonl(0x01020304u), sequence, 1000 * kSecond + 5000});
      waiting.push_back({Host(2), sequence, 1000 * kSecond + 6000});
    }
    if (address == Host(70)) waiting.push_back({address, sequence, 1000 * kSecond + 37000});
    return 1000 * kSecond;
  };
  options.ping_drain = [&] { return std::exchange(waiting, {}); };
  ServerMonitor monitor(options);
  monitor.WantPing(ServerMonitor::Wanter::kOverlay, true);
  std::int64_t now = 10 * kSecond;
  monitor.NoteJoin("128.116.1.2", 50000);
  for (int tick = 0; tick < 12; ++tick) {
    now += kSecond / 4;
    monitor.NotePacket(false, now);
    monitor.Tick(now);
  }
  EXPECT_EQ(monitor.Snapshot().ping_ms, 37);
}

TEST(ServerMonitorTest, ShowsNoPingWithoutAMeasurement) {
  Fakes fakes;
  ServerMonitor monitor(fakes.Options());
  std::int64_t now = 10 * kSecond;
  monitor.NoteJoin("128.116.54.33", 50000);
  for (int step = 0; step < 400; ++step) {
    now += 10000;
    monitor.NotePacket(true, now);
    monitor.NotePacket(false, now + 40000);
    if (step % 25 == 0) monitor.Tick(now);
  }
  EXPECT_TRUE(monitor.Snapshot().in_game);
  EXPECT_FALSE(monitor.Snapshot().ping_ms.has_value()) << "no guess from packet timing";
}

TEST(ServerMonitorTest, GivesUpOnABlockWithNoStunServer) {
  Fakes fakes;
  ServerMonitor::Options options = fakes.Options();
  int sends = 0;
  options.ping_send = [&](std::uint32_t, std::uint16_t) -> std::optional<std::int64_t> {
    ++sends;
    return 0;
  };
  options.ping_drain = [] { return std::vector<PingReply>(); };
  ServerMonitor monitor(options);
  monitor.WantPing(ServerMonitor::Wanter::kOverlay, true);
  std::int64_t now = 10 * kSecond;
  monitor.NoteJoin("128.116.54.33", 50000);
  for (int tick = 0; tick < 240; ++tick) {
    now += kSecond / 4;
    monitor.NotePacket(false, now);
    monitor.Tick(now);
  }
  EXPECT_EQ(sends, 3 * 15);
}

TEST(ServerMonitorTest, TimesABlockWithoutStunThroughASameCityOne) {
  Fakes fakes;
  ServerMonitor::Options options = fakes.Options();
  const std::uint32_t sibling = htonl(0x80743500u);  // 128.116.53.0
  options.look_up = [&](const std::string&, const std::atomic<bool>*) {
    ServerPlace place{"Ashburn, US", "nightcap"};
    place.stun_block = sibling;
    return place;
  };
  std::vector<PingReply> waiting;
  options.ping_send = [&](std::uint32_t address,
                          std::uint16_t sequence) -> std::optional<std::int64_t> {
    if (address == htonl(0x80743548u)) {  // 128.116.53.72
      waiting.push_back({address, sequence, 1000 * kSecond + 24000});
    }
    return 1000 * kSecond;
  };
  options.ping_drain = [&] { return std::exchange(waiting, {}); };
  ServerMonitor monitor(options);
  monitor.WantLocation(ServerMonitor::Wanter::kOverlay, true);
  monitor.WantPing(ServerMonitor::Wanter::kOverlay, true);
  std::int64_t now = 10 * kSecond;
  monitor.NoteJoin("128.116.56.33", 50000);
  EXPECT_EQ(LocationAfterTicks(&monitor, &now), "Ashburn, US");
  for (int tick = 0; tick < 12; ++tick) {
    now += kSecond / 4;
    monitor.NotePacket(false, now);
    monitor.Tick(now);
  }
  EXPECT_EQ(monitor.Snapshot().ping_ms, 24);
}

TEST(ServerMonitorTest, StopsPingingOnceTheGameIsLeft) {
  Fakes fakes;
  ServerMonitor::Options options = fakes.Options();
  int sends = 0;
  options.ping_send = [&](std::uint32_t, std::uint16_t) -> std::optional<std::int64_t> {
    ++sends;
    return 0;
  };
  options.ping_drain = [] { return std::vector<PingReply>(); };
  ServerMonitor monitor(options);
  std::int64_t now = 10 * kSecond;
  monitor.NoteJoin("128.116.1.2", 50000);
  monitor.NotePacket(false, now);
  for (int tick = 0; tick < 4; ++tick) monitor.Tick(now += kSecond / 4);
  EXPECT_EQ(sends, 0) << "nobody shows the ping";
  monitor.WantPing(ServerMonitor::Wanter::kPlugins, true);
  for (int tick = 0; tick < 116; ++tick) monitor.Tick(now += kSecond / 4);
  const int after_leaving = sends;
  EXPECT_GT(after_leaving, 0);
  for (int tick = 0; tick < 40; ++tick) monitor.Tick(now += kSecond / 4);
  EXPECT_EQ(sends, after_leaving);
}

}  // namespace
}  // namespace mocktail::runtime
