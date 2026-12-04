#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include <chrono>
#include <functional>
#include <optional>
#include <string>
#include <variant>

#include <gtest/gtest.h>

#include "plugins/wire.h"

extern char** environ;

namespace nightcap::plugins {
namespace {

using Clock = std::chrono::steady_clock;

class Helper {
 public:
  Helper() {
    int pair[2];
    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, pair) != 0) return;
    socket_ = pair[0];
    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_adddup2(&actions, pair[1], 0);
    char* argv[] = {const_cast<char*>(NIGHTCAP_PLUGINS_HELPER), nullptr};
    if (posix_spawn(&pid_, NIGHTCAP_PLUGINS_HELPER, &actions, nullptr, argv,
                    environ) != 0) {
      pid_ = -1;
    }
    posix_spawn_file_actions_destroy(&actions);
    close(pair[1]);
  }

  ~Helper() {
    if (socket_ >= 0) close(socket_);
    if (pid_ > 0) {
      int status = 0;
      const Clock::time_point give_up = Clock::now() + std::chrono::seconds(5);
      while (waitpid(pid_, &status, WNOHANG) == 0) {
        if (Clock::now() > give_up) {
          kill(pid_, SIGKILL);
          waitpid(pid_, &status, 0);
          break;
        }
        usleep(10000);
      }
    }
  }

  bool ok() const { return socket_ >= 0 && pid_ > 0; }

  void Send(const Message& message) {
    const std::string frame = EncodeFrame(message);
    ASSERT_FALSE(frame.empty());
    ASSERT_EQ(send(socket_, frame.data(), frame.size(), MSG_NOSIGNAL),
              static_cast<ssize_t>(frame.size()));
  }

  void Start(const std::string& plugin, const std::string& source,
             std::uint64_t memory = 32u << 20, std::uint32_t run_ms = 250,
             bool dev = false) {
    nightcap::plugins::Start start;
    start.plugin = plugin;
    start.entry = "main.js";
    start.modules = {{"main.js", source}};
    start.memory_limit_bytes = memory;
    start.run_limit_ms = run_ms;
    start.edition = "nightcap";
    start.version = "9.9.9";
    start.dev = dev;
    Send(start);
  }

  // The next message the helper sends, or nullopt after `timeout`.
  std::optional<Message> Next(std::chrono::milliseconds timeout) {
    const Clock::time_point until = Clock::now() + timeout;
    for (;;) {
      if (auto frame = reader_.Next()) {
        std::string error;
        auto message = DecodeMessage(*frame, &error);
        EXPECT_TRUE(message.has_value()) << error;
        return message;
      }
      const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(
          until - Clock::now());
      if (left.count() <= 0) return std::nullopt;
      pollfd readable{socket_, POLLIN, 0};
      if (poll(&readable, 1, static_cast<int>(left.count())) <= 0) continue;
      char buffer[65536];
      const ssize_t got = read(socket_, buffer, sizeof(buffer));
      if (got <= 0) return std::nullopt;
      reader_.Append(buffer, static_cast<std::size_t>(got));
    }
  }

  // Waits for the first message of type T that `match` accepts.
  template <typename T>
  std::optional<T> WaitFor(std::function<bool(const T&)> match,
                           std::chrono::milliseconds timeout =
                               std::chrono::seconds(5)) {
    const Clock::time_point until = Clock::now() + timeout;
    while (Clock::now() < until) {
      auto message = Next(std::chrono::duration_cast<std::chrono::milliseconds>(
          until - Clock::now()));
      if (!message) return std::nullopt;
      if (const T* value = std::get_if<T>(&*message)) {
        if (match(*value)) return *value;
      }
    }
    return std::nullopt;
  }

  std::optional<Console> Line(const std::string& plugin,
                              const std::string& text) {
    return WaitFor<Console>([&](const Console& line) {
      return line.plugin == plugin && line.text == text;
    });
  }

  std::optional<Exited> ExitOf(const std::string& plugin) {
    return WaitFor<Exited>(
        [&](const Exited& exited) { return exited.plugin == plugin; });
  }

 private:
  int socket_ = -1;
  pid_t pid_ = -1;
  FrameReader reader_;
};

TEST(PluginHelperTest, ConsoleLevelsReachTheGame) {
  Helper helper;
  ASSERT_TRUE(helper.ok());
  helper.Start("hello", R"(
    console.log("hello", 1, { a: true });
    console.info("info");
    console.warn("careful");
    console.error("broken");
    console.debug("hidden outside dev mode");
    console.log("end");
  )");
  const ConsoleLevel expected[] = {ConsoleLevel::kLog, ConsoleLevel::kLog,
                                   ConsoleLevel::kWarn, ConsoleLevel::kError,
                                   ConsoleLevel::kLog};
  const char* texts[] = {R"(hello 1 {"a":true})", "info", "careful", "broken",
                         "end"};
  for (int i = 0; i < 5; ++i) {
    const auto line = helper.WaitFor<Console>(
        [](const Console& c) { return c.plugin == "hello"; });
    ASSERT_TRUE(line) << texts[i];
    EXPECT_EQ(line->text, texts[i]);
    EXPECT_EQ(line->level, expected[i]) << texts[i];
  }
}

TEST(PluginHelperTest, DebugShowsInDevMode) {
  Helper helper;
  ASSERT_TRUE(helper.ok());
  helper.Start("dev", R"(console.debug("details");)", 32u << 20, 250, true);
  EXPECT_TRUE(helper.Line("dev", "details"));
}

TEST(PluginHelperTest, SessionConstantsAreThere) {
  Helper helper;
  ASSERT_TRUE(helper.ok());
  helper.Start("about", R"(
    import { session } from "nightcap:plugin";
    console.log(session.edition, session.version);
  )");
  EXPECT_TRUE(helper.Line("about", "nightcap 9.9.9"));
}

TEST(PluginHelperTest, StartedReportsMemory) {
  Helper helper;
  ASSERT_TRUE(helper.ok());
  helper.Start("idle", "");
  const auto started = helper.WaitFor<Started>(
      [](const Started& s) { return s.plugin == "idle"; });
  ASSERT_TRUE(started);
  EXPECT_GT(started->memory_bytes, 0u);
  EXPECT_LT(started->memory_bytes, 32u << 20);
}

TEST(PluginHelperTest, RunningOutOfMemoryIsTheMemoryLimit) {
  Helper helper;
  ASSERT_TRUE(helper.ok());
  helper.Start("hog", R"(
    const keep = [];
    for (;;) keep.push(new Array(100000).fill(1));
  )", 8u << 20, 5000);
  const auto exited = helper.ExitOf("hog");
  ASSERT_TRUE(exited);
  EXPECT_EQ(exited->reason, ExitReason::kMemoryLimit) << exited->detail;
}

TEST(PluginHelperTest, AnErrorThatMentionsMemoryIsJustAnError) {
  Helper helper;
  ASSERT_TRUE(helper.ok());
  helper.Start("liar", R"(throw new Error("ran out of memory budget");)");
  const auto exited = helper.ExitOf("liar");
  ASSERT_TRUE(exited);
  EXPECT_EQ(exited->reason, ExitReason::kError) << exited->detail;
}

TEST(PluginHelperTest, RefusedCallRejectsWithPermissionError) {
  Helper helper;
  ASSERT_TRUE(helper.ok());
  helper.Start("asker", R"(
    import { game, PermissionError } from "nightcap:plugin";
    game.state().catch((e) => console.log(
        String(e instanceof PermissionError), e.name, e.capability, e.method));
    game.state().catch((e) => console.log(e.message));
  )");
  const auto first = helper.WaitFor<Request>(
      [](const Request& r) { return r.plugin == "asker"; });
  const auto second = helper.WaitFor<Request>(
      [](const Request& r) { return r.plugin == "asker"; });
  ASSERT_TRUE(first && second);
  Response denied;
  denied.plugin = "asker";
  denied.status = ResponseStatus::kDenied;
  denied.capability = Capability::kGameRead;
  denied.id = first->id;
  helper.Send(denied);
  EXPECT_TRUE(helper.Line("asker", "true PermissionError game.read game.state"));
  denied.id = second->id;
  helper.Send(denied);
  // The message says how to fix it.
  EXPECT_TRUE(helper.Line(
      "asker",
      "game.state needs the \"game.read\" capability. Add it to \"capabilities\" "
      "in plugin.json, and approve it in Settings."));
}

TEST(PluginHelperTest, UnknownEventNamesThrowAndListTheKnownOnes) {
  Helper helper;
  ASSERT_TRUE(helper.ok());
  helper.Start("typo", R"(
    import { game, session } from "nightcap:plugin";
    try { session.on("strat", () => {}); } catch (e) { console.log(e.name, e.message); }
    try { game.on("phaze", () => {}); } catch (e) { console.log(e.message); }
  )");
  EXPECT_TRUE(helper.Line(
      "typo",
      "TypeError session.on: no event named \"strat\". The events are: stop, roblox, ready"));
  EXPECT_TRUE(helper.Line(
      "typo", "game.on: no event named \"phaze\". The events are: phase"));
}

TEST(PluginHelperTest, ShortIntervalsWarnOnce) {
  Helper helper;
  ASSERT_TRUE(helper.ok());
  helper.Start("fast", R"(
    setInterval(() => {}, 10);
    setInterval(() => {}, 5);
    setTimeout(() => console.log("done"), 0);
  )");
  const auto warning = helper.Line(
      "fast", "setInterval: 10 ms is below the 50 ms minimum, so it runs every 50 ms");
  ASSERT_TRUE(warning);
  EXPECT_EQ(warning->level, ConsoleLevel::kWarn);
  EXPECT_TRUE(helper.WaitFor<Console>([](const Console& line) {
    EXPECT_EQ(line.text.find("5 ms"), std::string::npos) << "warned twice";
    return line.text == "done";
  }));
}

TEST(PluginHelperTest, SessionEventsReachHandlers) {
  Helper helper;
  ASSERT_TRUE(helper.ok());
  helper.Start("listener", R"(
    import { game } from "nightcap:plugin";
    game.on("phase", (payload, info) =>
        console.log("phase", payload.phase, info.seq, info.missed));
  )");
  ASSERT_TRUE(helper.WaitFor<Started>(
      [](const Started& s) { return s.plugin == "listener"; }));
  Event event;
  event.plugin = "listener";
  event.event = "game.phase";
  event.sequence = 7;
  event.payload = {{"phase", "playing"}};
  helper.Send(event);
  // Events 1 to 6 were dropped before this one.
  EXPECT_TRUE(helper.Line("listener", "phase playing 7 6"));
  event.sequence = 8;
  helper.Send(event);
  EXPECT_TRUE(helper.Line("listener", "phase playing 8 0"));
}

TEST(PluginHelperTest, TimersFire) {
  Helper helper;
  ASSERT_TRUE(helper.ok());
  helper.Start("ticker", R"(
    let n = 0;
    const id = setInterval(() => {
      if (++n === 3) { clearInterval(id); console.log("three"); }
    }, 50);
    setTimeout((word) => console.log(word), 10, "once");
  )");
  EXPECT_TRUE(helper.Line("ticker", "once"));
  EXPECT_TRUE(helper.Line("ticker", "three"));
}

TEST(PluginHelperTest, RunLimitStopsOnlyThatPlugin) {
  Helper helper;
  ASSERT_TRUE(helper.ok());
  helper.Start("steady", R"(setInterval(() => console.log("tick"), 50);)");
  ASSERT_TRUE(helper.Line("steady", "tick"));
  helper.Start("spinner", R"(setTimeout(() => { for (;;) {} }, 0);)",
               32u << 20, 100);
  const auto exited = helper.ExitOf("spinner");
  ASSERT_TRUE(exited);
  EXPECT_EQ(exited->reason, ExitReason::kRunLimit);
  EXPECT_NE(exited->detail.find("await or setTimeout"), std::string::npos)
      << exited->detail;
  EXPECT_TRUE(helper.Line("steady", "tick"));
}

TEST(PluginHelperTest, ALoopAtLoadIsTheRunLimit) {
  Helper helper;
  ASSERT_TRUE(helper.ok());
  helper.Start("spinner", R"(for (;;) {})", 32u << 20, 100);
  const auto exited = helper.ExitOf("spinner");
  ASSERT_TRUE(exited);
  EXPECT_EQ(exited->reason, ExitReason::kRunLimit) << exited->detail;
}

// The boot promise is still held when a job fails; the helper must free it
// and carry on.
TEST(PluginHelperTest, ALoopAfterTopLevelAwaitLeavesTheHelperRunning) {
  Helper helper;
  ASSERT_TRUE(helper.ok());
  helper.Start("spinner", R"(await 0; for (;;) {})", 32u << 20, 100);
  const auto exited = helper.ExitOf("spinner");
  ASSERT_TRUE(exited);
  EXPECT_EQ(exited->reason, ExitReason::kRunLimit) << exited->detail;
  helper.Start("after", R"(console.log("alive");)");
  EXPECT_TRUE(helper.Line("after", "alive"));
}

TEST(PluginHelperTest, MemoryLimitStopsOnlyThatPlugin) {
  Helper helper;
  ASSERT_TRUE(helper.ok());
  helper.Start("steady", R"(setInterval(() => console.log("tick"), 50);)");
  ASSERT_TRUE(helper.Line("steady", "tick"));
  helper.Start("hog", R"(
    setTimeout(() => { const a = []; for (;;) a.push("x".repeat(4096) + a.length); }, 0);
  )", 8u << 20, 5000);
  const auto exited = helper.ExitOf("hog");
  ASSERT_TRUE(exited);
  EXPECT_EQ(exited->reason, ExitReason::kMemoryLimit) << exited->detail;
  EXPECT_TRUE(helper.Line("steady", "tick"));
}

TEST(PluginHelperTest, SteadyCpuUseStopsOnlyThatPlugin) {
  Helper helper;
  ASSERT_TRUE(helper.ok());
  helper.Start("steady", R"(setInterval(() => console.log("tick"), 50);)");
  ASSERT_TRUE(helper.Line("steady", "tick"));
  // Each step stays under the run limit; together they hold a whole core.
  helper.Start("miner", R"(
    const burn = () => {
      const end = Date.now() + 150;
      while (Date.now() < end) {}
      setTimeout(burn, 0);
    };
    setTimeout(burn, 0);
  )");
  const auto exited = helper.ExitOf("miner");
  ASSERT_TRUE(exited);
  EXPECT_EQ(exited->reason, ExitReason::kCpuLimit) << exited->detail;
  EXPECT_TRUE(helper.Line("steady", "tick"));
}

TEST(PluginHelperTest, AnInternalErrorOfItsOwnIsNotTheMemoryLimit) {
  Helper helper;
  ASSERT_TRUE(helper.ok());
  helper.Start("faker", R"(throw new InternalError();)");
  const auto exited = helper.ExitOf("faker");
  ASSERT_TRUE(exited);
  EXPECT_EQ(exited->reason, ExitReason::kError) << exited->detail;
}

TEST(PluginHelperTest, ThrowingAtLoadIsAnError) {
  Helper helper;
  ASSERT_TRUE(helper.ok());
  helper.Start("broken", R"(throw new Error("nope");)");
  const auto exited = helper.ExitOf("broken");
  ASSERT_TRUE(exited);
  EXPECT_EQ(exited->reason, ExitReason::kError);
  EXPECT_NE(exited->detail.find("nope"), std::string::npos);
}

TEST(PluginHelperTest, ImportsStayInsideThePlugin) {
  Helper helper;
  ASSERT_TRUE(helper.ok());
  for (const char* source :
       {R"(import "../outside.js";)", R"(import "nightcap:native";)",
        R"(import "nightcap:internal";)", R"(import "fs";)"}) {
    helper.Start("escaper", source);
    const auto exited = helper.ExitOf("escaper");
    ASSERT_TRUE(exited) << source;
    EXPECT_EQ(exited->reason, ExitReason::kError) << source;
  }
  helper.Start("bare", R"(import "lodash";)");
  const auto bare = helper.ExitOf("bare");
  ASSERT_TRUE(bare);
  EXPECT_NE(bare->detail.find("bundle"), std::string::npos) << bare->detail;
}

TEST(PluginHelperTest, StopEndsThePlugin) {
  Helper helper;
  ASSERT_TRUE(helper.ok());
  helper.Start("quitter", R"(setInterval(() => {}, 1000);)");
  ASSERT_TRUE(helper.WaitFor<Started>(
      [](const Started& s) { return s.plugin == "quitter"; }));
  helper.Send(Stop{"quitter"});
  const auto exited = helper.ExitOf("quitter");
  ASSERT_TRUE(exited);
  EXPECT_EQ(exited->reason, ExitReason::kStopped);
}

}
}
