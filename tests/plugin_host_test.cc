#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <atomic>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include "plugins/host.h"
#include "plugins/host/launch.h"

extern char** environ;

namespace nightcap::plugins {
namespace {

namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;
using std::chrono::milliseconds;

std::vector<std::string> Environment() {
  std::vector<std::string> out;
  for (char** entry = environ; *entry != nullptr; ++entry) out.push_back(*entry);
  return out;
}

void WriteFile(const fs::path& path, const std::string& text,
               bool executable = false) {
  fs::create_directories(path.parent_path());
  std::ofstream(path) << text;
  if (executable) chmod(path.c_str(), 0755);
}

class PluginHostTest : public ::testing::Test {
 protected:
  void SetUp() override {
    char pattern[] = "/tmp/nightcap-plugin-host-XXXXXX";
    ASSERT_NE(mkdtemp(pattern), nullptr);
    root_ = pattern;
    dir_ = root_ / "plugins";
    fs::create_directories(dir_);
  }

  void TearDown() override {
    std::error_code ignored;
    fs::remove_all(root_, ignored);
  }

  void AddPlugin(const std::string& id, const std::string& code,
                 const std::string& capabilities) {
    WriteFile(dir_ / id / "plugin.json",
              R"({"id":")" + id + R"(","name":")" + id +
                  R"(","version":"1.0.0","entry":"main.js","capabilities":)" +
                  capabilities + "}");
    WriteFile(dir_ / id / "main.js", code);
  }

  void WriteState(const std::string& plugins) {
    WriteFile(dir_ / "state.json",
              R"({"version":1,"plugins":)" + plugins + "}");
  }

  HostOptions Options(const fs::path& helper = NIGHTCAP_PLUGINS_HELPER) {
    HostOptions options;
    options.plugins_dir = dir_;
    options.helper = helper;
    options.environment = Environment();
    options.edition = "nightcap";
    options.version = "1.2.3";
    options.log = [this](std::string_view line) {
      std::lock_guard<std::mutex> lock(mutex_);
      lines_.emplace_back(line);
      logged_.notify_all();
    };
    return options;
  }

  bool WaitForLine(const std::string& text, milliseconds timeout = milliseconds(5000)) {
    std::unique_lock<std::mutex> lock(mutex_);
    return logged_.wait_for(lock, timeout, [&] {
      for (const std::string& line : lines_) {
        if (line.find(text) != std::string::npos) return true;
      }
      return false;
    });
  }

  std::string Lines() {
    std::lock_guard<std::mutex> lock(mutex_);
    std::string out;
    for (const std::string& line : lines_) out += line + "\n";
    return out;
  }

  fs::path root_;
  fs::path dir_;
  std::mutex mutex_;
  std::condition_variable logged_;
  std::vector<std::string> lines_;
};

// No capabilities: nothing to approve, so enabling it is enough.
TEST_F(PluginHostTest, RunsAnEnabledPluginAndLogsItsOutput) {
  AddPlugin("greeter", R"(
    import { session } from "nightcap:plugin";
    console.log("hello from", session.edition, session.version);
    console.warn("careful");
    session.on("stop", () => console.log("bye"));
  )", "[]");
  WriteState(R"({"greeter":{"enabled":true,"granted":[]}})");
  PluginHost host(Options());
  host.Start();
  EXPECT_TRUE(WaitForLine("greeter: hello from nightcap 1.2.3")) << Lines();
  EXPECT_TRUE(WaitForLine("greeter: warning: careful")) << Lines();
  EXPECT_TRUE(WaitForLine("greeter started")) << Lines();
  host.Shutdown(milliseconds(300));
  EXPECT_TRUE(WaitForLine("greeter: bye", milliseconds(0))) << Lines();
  EXPECT_TRUE(WaitForLine("helper started: ", milliseconds(0)));

  std::ifstream status_file(dir_ / "status.json");
  const auto status = nlohmann::json::parse(status_file, nullptr, false);
  ASSERT_TRUE(status.is_object());
  EXPECT_EQ(status["helper"]["state"], "stopped");
  EXPECT_EQ(status["helper"]["starts"], 1);
  EXPECT_EQ(status["plugins"]["greeter"].value("log", nlohmann::json()),
            nlohmann::json({"hello from nightcap 1.2.3", "warning: careful", "bye"}));
}

TEST_F(PluginHostTest, ARefusedCallNamesTheCapability) {
  AddPlugin("asker", R"(
    import { game } from "nightcap:plugin";
    game.state().catch((e) => console.log("refused", e.name, e.capability));
  )", R"(["game.read"])");
  WriteState(R"({"asker":{"enabled":true,"granted":[]}})");
  PluginHost host(Options());
  host.Start();
  EXPECT_TRUE(WaitForLine("asker: refused PermissionError game.read")) << Lines();
}

TEST_F(PluginHostTest, GrantsOutsideTheManifestDoNotCount) {
  AddPlugin("narrow", R"(
    import { game } from "nightcap:plugin";
    game.state().catch((e) => console.log("refused", e.capability));
  )", "[]");
  WriteState(R"({"narrow":{"enabled":true,"granted":["game.read"]}})");
  PluginHost host(Options());
  host.Start();
  EXPECT_TRUE(WaitForLine("narrow: refused game.read")) << Lines();
}

TEST_F(PluginHostTest, NothingStartsWithoutAnEnabledPluginWithCode) {
  AddPlugin("off", "", "[]");
  WriteFile(dir_ / "cursors" / "plugin.json",
            R"({"id":"cursors","name":"Cursors"})");
  WriteState(R"({"cursors":{"enabled":true,"granted":[]}})");
  int starts = 0;
  HostOptions options = Options();
  options.on_helper_start = [&](int) { ++starts; };
  PluginHost host(std::move(options));
  host.Start();
  host.Shutdown(milliseconds(0));
  EXPECT_EQ(starts, 0);
  const auto status = host.Status();
  EXPECT_EQ(status["helper"]["state"], "not-needed");
  EXPECT_EQ(status["plugins"]["off"]["state"], "disabled");
  EXPECT_EQ(status["plugins"]["cursors"]["state"], "data");
}

TEST_F(PluginHostTest, ConsoleFloodsAreCappedAndCounted) {
  AddPlugin("chatty", R"(
    for (let i = 0; i < 5000; ++i) console.log("line", i);
  )", "[]");
  WriteState(R"({"chatty":{"enabled":true,"granted":[]}})");
  HostOptions options = Options();
  // Slow builds (sanitizers) must not hit the run limit mid-loop.
  options.run_limit_ms = 5000;
  PluginHost host(std::move(options));
  host.Start();
  EXPECT_TRUE(WaitForLine("console lines dropped (over 20 a second)",
                          milliseconds(3000)))
      << Lines().substr(Lines().size() > 2000 ? Lines().size() - 2000 : 0);
  int kept = 0;
  std::string last;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    for (const std::string& line : lines_) {
      if (line.rfind("chatty: line ", 0) == 0) {
        ++kept;
        last = line.substr(8);
      }
    }
  }
  // A burst of 100, plus whatever refilled while the flood was read.
  EXPECT_GE(kept, 100);
  EXPECT_LE(kept, 110);
  host.Shutdown(milliseconds(0));
  EXPECT_EQ(host.Status()["plugins"]["chatty"]["dropped_console_lines"]
                .get<int>(),
            5000 - kept);
  const nlohmann::json log =
      host.Status()["plugins"]["chatty"].value("log", nlohmann::json::array());
  ASSERT_EQ(log.size(), 20u);
  EXPECT_EQ(log.back(), last);
}

TEST_F(PluginHostTest, RecentOutputIsCutOnACharacterBoundary) {
  AddPlugin("cutter", R"(
    console.log("a".repeat(239) + "é");
  )", "[]");
  WriteState(R"({"cutter":{"enabled":true,"granted":[]}})");
  PluginHost host(Options());
  host.Start();
  EXPECT_TRUE(WaitForLine("cutter: aaa")) << Lines();
  host.Shutdown(milliseconds(0));
  const nlohmann::json log =
      host.Status()["plugins"]["cutter"].value("log", nlohmann::json::array());
  ASSERT_EQ(log.size(), 1u);
  EXPECT_EQ(log[0], std::string(239, 'a'));
}

TEST_F(PluginHostTest, AProbeStopsWhenCancelled) {
  // A "bwrap" that never answers.
  const fs::path silent = root_ / "silent";
  WriteFile(silent, "#!/bin/sh\nexec sleep 30\n", true);
  int wake[2];
  ASSERT_EQ(pipe(wake), 0);
  std::atomic<bool> cancelled{false};
  std::thread canceller([&] {
    usleep(100000);
    cancelled = true;
    const char byte = 1;
    [[maybe_unused]] const ssize_t ignored = write(wake[1], &byte, 1);
  });
  const Clock::time_point began = Clock::now();
  std::string error;
  EXPECT_FALSE(host::Probe({silent.string()}, Environment(), milliseconds(3000),
                           &error, {wake[0], [&] { return cancelled.load(); }}));
  const auto took =
      std::chrono::duration_cast<milliseconds>(Clock::now() - began).count();
  canceller.join();
  close(wake[0]);
  close(wake[1]);
  EXPECT_LT(took, 1000) << error;
  EXPECT_EQ(error, "cancelled");
}

TEST_F(PluginHostTest, AnUnreadableStateFileRunsNothingAndIsKept) {
  AddPlugin("greeter", "", "[]");
  WriteFile(dir_ / "state.json", "{not json");
  PluginHost host(Options());
  host.Start();
  host.Shutdown(milliseconds(0));
  EXPECT_TRUE(WaitForLine("state.json is unreadable", milliseconds(0)));
  std::ifstream kept(dir_ / "state.json");
  EXPECT_EQ(std::string(std::istreambuf_iterator<char>(kept), {}), "{not json");
}

// Publishes `count` events and returns how long all the calls took.
milliseconds TimePublish(PluginHost& host, int count) {
  const Clock::time_point began = Clock::now();
  for (int i = 0; i < count; ++i) {
    host.Publish("game.phase", {{"phase", "playing"}, {"n", i}});
  }
  return std::chrono::duration_cast<milliseconds>(Clock::now() - began);
}

TEST_F(PluginHostTest, AHelperThatNeverReadsCannotDelayPublish) {
  AddPlugin("busy", R"(setInterval(() => {}, 1000);)", R"(["game.read"])");
  WriteState(R"({"busy":{"enabled":true,"granted":["game.read"]}})");
  constexpr int kEvents = 20000;

  PluginHost control(Options());
  control.Start();
  ASSERT_TRUE(WaitForLine("busy started")) << Lines();
  const milliseconds control_time = TimePublish(control, kEvents);
  control.Shutdown(milliseconds(0));

  // A helper that never reads its socket.
  const fs::path stuck = root_ / "stuck-helper";
  WriteFile(stuck, "#!/bin/sh\nexec sleep 30\n", true);
  PluginHost host(Options(stuck));
  bool started = false;
  host.Start();
  for (int i = 0; i < 500 && !started; ++i) {
    started = host.Status()["helper"]["state"] == "running";
    usleep(10000);
  }
  ASSERT_TRUE(started);
  const milliseconds stuck_time = TimePublish(host, kEvents);
  const Clock::time_point shutdown_began = Clock::now();
  host.Shutdown(milliseconds(300));
  const auto shutdown_time = std::chrono::duration_cast<milliseconds>(
      Clock::now() - shutdown_began);

  EXPECT_LT(stuck_time.count(), control_time.count() * 3 + 100)
      << "control " << control_time.count() << " ms";
  EXPECT_GT(host.Status()["plugins"]["busy"]["dropped_events"].get<int>(), 0);
  // 300 ms drain, then 100 ms grace before the kill.
  EXPECT_LT(shutdown_time.count(), 1000);
}

TEST_F(PluginHostTest, ADeadHelperIsRestartedWithBackoff) {
  AddPlugin("greeter", "", "[]");
  WriteState(R"({"greeter":{"enabled":true,"granted":[]}})");
  const fs::path dying = root_ / "dying-helper";
  WriteFile(dying, "#!/bin/sh\nexit 0\n", true);

  std::mutex mutex;
  std::condition_variable started;
  std::vector<Clock::time_point> starts;
  std::vector<long long> delays;
  HostOptions options = Options(dying);
  options.restart_min = milliseconds(50);
  options.restart_max = milliseconds(400);
  options.log = [&](std::string_view line) {
    constexpr std::string_view kPrefix = "helper stopped; restarting in ";
    if (line.substr(0, kPrefix.size()) != kPrefix) return;
    std::lock_guard<std::mutex> lock(mutex);
    delays.push_back(std::stoll(std::string(line.substr(kPrefix.size()))));
  };
  options.on_helper_start = [&](int) {
    std::lock_guard<std::mutex> lock(mutex);
    starts.push_back(Clock::now());
    started.notify_all();
  };
  PluginHost host(std::move(options));
  host.Start();
  {
    std::unique_lock<std::mutex> lock(mutex);
    ASSERT_TRUE(started.wait_for(lock, milliseconds(20000),
                                 [&] { return starts.size() >= 6; }));
  }
  host.Shutdown(milliseconds(0));
  // The delays come from the log: a busy runner stretches the measured gaps.
  const std::vector<long long> expected = {50, 100, 200, 400, 400};
  ASSERT_GE(delays.size(), expected.size());
  delays.resize(expected.size());
  EXPECT_EQ(delays, expected);
  for (std::size_t i = 0; i < expected.size(); ++i) {
    EXPECT_GE(std::chrono::duration_cast<milliseconds>(starts[i + 1] -
                                                       starts[i])
                  .count(),
              expected[i])
        << "gap " << i;
  }
}

TEST_F(PluginHostTest, ARestartedPluginDoesNotReportMissedEvents) {
  AddPlugin("counter", R"(
    import { game } from "nightcap:plugin";
    game.on("phase", (p, info) => console.log("seen", p.n, info.seq, info.missed));
  )", R"(["game.read"])");
  WriteState(R"({"counter":{"enabled":true,"granted":["game.read"]}})");
  std::atomic<int> helper{0};
  HostOptions options = Options();
  options.restart_min = milliseconds(50);
  options.on_helper_start = [&](int pid) { helper = pid; };
  PluginHost host(std::move(options));
  host.Start();
  ASSERT_TRUE(WaitForLine("counter started")) << Lines();
  for (int n = 1; n <= 5; ++n) {
    host.Publish("game.phase", {{"phase", "playing"}, {"n", n}});
  }
  // The current phase comes first, so the published ones are 2 to 6.
  ASSERT_TRUE(WaitForLine("counter: seen 5 6 0")) << Lines();

  const int first = helper.load();
  ASSERT_GT(first, 0);
  kill(first, SIGKILL);
  bool restarted = false;
  for (int i = 0; i < 300 && !restarted; ++i) {
    usleep(10000);
    restarted = helper.load() != first &&
                host.Status()["plugins"]["counter"]["state"] == "running";
  }
  ASSERT_TRUE(restarted) << Lines();
  host.Publish("game.phase", {{"phase", "playing"}, {"n", 6}});
  // A fresh runtime: numbering starts again with the current phase, and
  // nothing was lost.
  EXPECT_TRUE(WaitForLine("counter: seen 5 1 0")) << Lines();
  EXPECT_TRUE(WaitForLine("counter: seen 6 2 0")) << Lines();
}

// The helper is sent only the plugin's own files, never links, so a linked
// entry can't start; it must say so rather than wait forever.
TEST_F(PluginHostTest, AnEntryThatIsALinkIsInvalid) {
  AddPlugin("linked", "", "[]");
  WriteFile(dir_ / "linked" / "real.js", "console.log('ran');");
  fs::remove(dir_ / "linked" / "main.js");
  fs::create_symlink("real.js", dir_ / "linked" / "main.js");
  WriteState(R"({"linked":{"enabled":true,"granted":[]}})");
  PluginHost host(Options());
  host.Start();
  EXPECT_TRUE(WaitForLine("linked is invalid")) << Lines();
  host.Shutdown(milliseconds(0));
  EXPECT_EQ(host.Status()["plugins"]["linked"]["state"], "invalid");
}

// Runs `command` and returns its exit status and output.
std::pair<int, std::string> RunCommand(
    const std::vector<std::string>& command) {
  int output[2];
  if (pipe(output) != 0) return {-1, ""};
  posix_spawn_file_actions_t actions;
  posix_spawn_file_actions_init(&actions);
  posix_spawn_file_actions_adddup2(&actions, output[1], 1);
  std::vector<char*> argv;
  for (const std::string& part : command) {
    argv.push_back(const_cast<char*>(part.c_str()));
  }
  argv.push_back(nullptr);
  pid_t pid = -1;
  const int failed = posix_spawn(&pid, argv[0], &actions, nullptr, argv.data(),
                                 environ);
  posix_spawn_file_actions_destroy(&actions);
  close(output[1]);
  std::string said;
  char buffer[4096];
  ssize_t got = 0;
  while ((got = read(output[0], buffer, sizeof(buffer))) > 0) {
    said.append(buffer, static_cast<std::size_t>(got));
  }
  close(output[0]);
  if (failed != 0) return {-1, said};
  int status = 0;
  waitpid(pid, &status, 0);
  return {WIFEXITED(status) ? WEXITSTATUS(status) : -1, said};
}

class PluginBwrapTest : public ::testing::Test {
 protected:
  void SetUp() override {
    const auto found = host::FindOnPath("bwrap", Environment());
    if (!found) GTEST_SKIP() << "bwrap is not installed";
    bwrap_ = *found;
    // Ubuntu 24.04+ may block the user namespace bwrap needs.
    std::string error;
    if (!host::Probe(host::BwrapCommand(bwrap_, NIGHTCAP_PLUGINS_HELPER),
                     Environment(), milliseconds(3000), &error)) {
      GTEST_SKIP() << "bwrap cannot run here: " << error;
    }
  }

  fs::path bwrap_;
};

TEST_F(PluginBwrapTest, BwrapAloneHidesFilesAndTheNetwork) {
  auto command = host::BwrapCommand(bwrap_, NIGHTCAP_LOCKDOWN_PROBE);
  command.push_back(NIGHTCAP_SECRET_FILE);
  command.push_back("--no-lockdown");
  const auto [status, output] = RunCommand(command);
  EXPECT_EQ(status, 0) << output;
}

TEST_F(PluginBwrapTest, TheHelpersSandboxRefusesEverything) {
  auto command = host::BwrapCommand(bwrap_, NIGHTCAP_LOCKDOWN_PROBE);
  command.push_back(NIGHTCAP_SECRET_FILE);
  const auto [status, output] = RunCommand(command);
  EXPECT_EQ(status, 0) << output;
  EXPECT_NE(output.find("started thread"), std::string::npos) << output;
}

TEST_F(PluginHostTest, HelperRunsUnderBwrapWhenAsked) {
  if (!host::FindOnPath("bwrap", Environment())) GTEST_SKIP();
  AddPlugin("greeter", R"(console.log("inside");)", "[]");
  WriteState(R"({"greeter":{"enabled":true,"granted":[]}})");
  HostOptions options = Options();
  options.use_bwrap = true;
  PluginHost host(std::move(options));
  host.Start();
  EXPECT_TRUE(WaitForLine("greeter: inside")) << Lines();
  const std::string layers = host.Status()["helper"]["layers"];
  if (WaitForLine("bwrap failed", milliseconds(0))) {
    GTEST_SKIP() << "bwrap cannot run here: " << Lines();
  }
  EXPECT_EQ(layers, "bwrap + seccomp + quickjs + broker") << Lines();
}

}
}
