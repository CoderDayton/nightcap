#include "runtime/payload_update_preflight.h"

#include <fcntl.h>
#include <gtest/gtest.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/resource.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <csignal>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#ifndef MOCKTAIL_TEST_UPDATE_HELPER
#error "MOCKTAIL_TEST_UPDATE_HELPER is required"
#endif

#ifndef MOCKTAIL_TEST_PROGRESS_HELPER
#error "MOCKTAIL_TEST_PROGRESS_HELPER is required"
#endif

namespace mocktail::runtime {
namespace {

class MapEnvironment final : public Environment {
 public:
  explicit MapEnvironment(std::unordered_map<std::string, std::string> values)
      : values_(std::move(values)) {}

  std::optional<std::string> Get(std::string_view name) const override {
    const auto found = values_.find(std::string(name));
    return found == values_.end() ? std::nullopt
                                  : std::optional<std::string>(found->second);
  }

 private:
  std::unordered_map<std::string, std::string> values_;
};

class TemporaryDirectory final {
 public:
  TemporaryDirectory() {
    char pattern[] = "/tmp/mocktail_update_preflight_XXXXXX";
    const char* created = mkdtemp(pattern);
    if (created != nullptr) root_ = created;
  }

  ~TemporaryDirectory() {
    std::error_code error;
    std::filesystem::remove_all(root_, error);
  }

  const std::filesystem::path& root() const { return root_; }

 private:
  std::filesystem::path root_;
};

class ScopedVariable final {
 public:
  ScopedVariable(const char* name, const std::string& value) : name_(name) {
    const char* previous = std::getenv(name);
    if (previous != nullptr) previous_ = previous;
    EXPECT_EQ(setenv(name, value.c_str(), 1), 0);
  }

  ~ScopedVariable() {
    if (previous_.has_value()) {
      (void)setenv(name_.c_str(), previous_->c_str(), 1);
    } else {
      (void)unsetenv(name_.c_str());
    }
  }

 private:
  std::string name_;
  std::optional<std::string> previous_;
};

class ReservedDescriptors final {
 public:
  explicit ReservedDescriptors(int first_available) {
    while (true) {
      const int descriptor = open("/dev/null", O_RDONLY | O_CLOEXEC);
      if (descriptor < 0) break;
      if (descriptor >= first_available) {
        close(descriptor);
        break;
      }
      descriptors_.push_back(descriptor);
    }
  }

  ~ReservedDescriptors() {
    for (const int descriptor : descriptors_) close(descriptor);
  }

 private:
  std::vector<int> descriptors_;
};

std::vector<std::string> ReadLines(const std::filesystem::path& path) {
  std::ifstream input(path);
  std::vector<std::string> lines;
  for (std::string line; std::getline(input, line);) lines.push_back(line);
  return lines;
}

MapEnvironment NativeEnvironment(
    std::unordered_map<std::string, std::string> additions = {}) {
  additions["MOCKTAIL_UPDATE_HELPER"] = MOCKTAIL_TEST_UPDATE_HELPER;
  return MapEnvironment(std::move(additions));
}

TEST(BackgroundPayloadUpdateTest, DownloadsWithoutActivatingAndStopsItsChild) {
  TemporaryDirectory temporary;
  const auto capture = temporary.root() / "argument";
  ScopedVariable captured("MOCKTAIL_TEST_UPDATE_ARGUMENT_CAPTURE",
                          capture.string());
  ScopedVariable delay("MOCKTAIL_TEST_UPDATE_SLEEP_MS", "5000");
  const auto environment = NativeEnvironment();
  BackgroundPayloadUpdate update;
  update.Start(environment, RuntimePaths::FromEnvironment(environment),
               std::chrono::milliseconds(10));
  const auto deadline =
      std::chrono::steady_clock::now() + std::chrono::seconds(3);
  while (ReadLines(capture).empty() &&
         std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  EXPECT_EQ(ReadLines(capture), std::vector<std::string>{"--download-only"});
  const auto before = std::chrono::steady_clock::now();
  update.Stop();
  EXPECT_LT(std::chrono::steady_clock::now() - before, std::chrono::seconds(1));
}

TEST(BackgroundPayloadUpdateTest, ChecksNightcapOnceBeforeRoblox) {
  TemporaryDirectory temporary;
  const auto nightcap = temporary.root() / "nightcap";
  const auto roblox = temporary.root() / "argument";
  ScopedVariable nightcap_capture("MOCKTAIL_TEST_NIGHTCAP_CAPTURE",
                                  nightcap.string());
  ScopedVariable roblox_capture("MOCKTAIL_TEST_UPDATE_ARGUMENT_CAPTURE",
                                roblox.string());
  const auto environment = NativeEnvironment();
  BackgroundPayloadUpdate update;
  update.Start(environment, RuntimePaths::FromEnvironment(environment),
               std::chrono::milliseconds(10));
  const auto deadline =
      std::chrono::steady_clock::now() + std::chrono::seconds(3);
  while (ReadLines(roblox).empty() &&
         std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  std::this_thread::sleep_for(std::chrono::milliseconds(100));
  update.Stop();
  EXPECT_EQ(ReadLines(roblox), std::vector<std::string>{"--download-only"});
  EXPECT_EQ(ReadLines(nightcap), std::vector<std::string>{"auto"});
}

TEST(BackgroundPayloadUpdateTest, StopsAChildThatInheritedAnIgnoredSigterm) {
  TemporaryDirectory temporary;
  const auto capture = temporary.root() / "argument";
  ScopedVariable captured("MOCKTAIL_TEST_UPDATE_ARGUMENT_CAPTURE",
                          capture.string());
  ScopedVariable delay("MOCKTAIL_TEST_UPDATE_SLEEP_MS", "5000");
  const auto environment = NativeEnvironment();
  const auto previous = std::signal(SIGTERM, SIG_IGN);
  BackgroundPayloadUpdate update;
  update.Start(environment, RuntimePaths::FromEnvironment(environment),
               std::chrono::milliseconds(10));
  const auto deadline =
      std::chrono::steady_clock::now() + std::chrono::seconds(3);
  while (ReadLines(capture).empty() &&
         std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  const auto before = std::chrono::steady_clock::now();
  update.Stop();
  std::signal(SIGTERM, previous);
  EXPECT_LT(std::chrono::steady_clock::now() - before, std::chrono::seconds(1));
}

// The updater uses it to end itself if Nightcap crashes.
TEST(BackgroundPayloadUpdateTest, TellsTheUpdaterWhichProcessStartedIt) {
  TemporaryDirectory temporary;
  const auto capture = temporary.root() / "parent";
  ScopedVariable captured("MOCKTAIL_TEST_UPDATE_PARENT_CAPTURE",
                          capture.string());
  // Keeps the first run alive, so a second one cannot truncate the capture.
  ScopedVariable delay("MOCKTAIL_TEST_UPDATE_SLEEP_MS", "5000");
  const auto environment = NativeEnvironment();
  BackgroundPayloadUpdate update;
  update.Start(environment, RuntimePaths::FromEnvironment(environment),
               std::chrono::milliseconds(10));
  const auto deadline =
      std::chrono::steady_clock::now() + std::chrono::seconds(3);
  while (ReadLines(capture).empty() &&
         std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  update.Stop();
  EXPECT_EQ(ReadLines(capture),
            std::vector<std::string>{std::to_string(getpid())});
}

TEST(BackgroundPayloadUpdateTest, RunsTheUpdaterAtLowCpuAndDiskPriority) {
  TemporaryDirectory temporary;
  const auto capture = temporary.root() / "priority";
  ScopedVariable captured("MOCKTAIL_TEST_UPDATE_NICE_CAPTURE",
                          capture.string());
  ScopedVariable delay("MOCKTAIL_TEST_UPDATE_SLEEP_MS", "5000");
  errno = 0;
  const int own_nice = getpriority(PRIO_PROCESS, 0);
  ASSERT_EQ(errno, 0);
  const auto environment = NativeEnvironment();
  BackgroundPayloadUpdate update;
  update.Start(environment, RuntimePaths::FromEnvironment(environment),
               std::chrono::milliseconds(10));
  const auto deadline =
      std::chrono::steady_clock::now() + std::chrono::seconds(3);
  while (ReadLines(capture).empty() &&
         std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  update.Stop();
  EXPECT_EQ(ReadLines(capture),
            std::vector<std::string>{std::to_string(std::min(own_nice + 10, 19)) +
                                     " " + std::to_string((2 << 13) | 7)});
  errno = 0;
  EXPECT_EQ(getpriority(PRIO_PROCESS, 0), own_nice);
}

void WriteActivePayload(const std::filesystem::path& data_home,
                        const std::string& version_name) {
  const auto root = data_home / "mocktail";
  std::filesystem::create_directories(root);
  std::ofstream(root / "current.json")
      << R"({"schema_version":1,"version_name":")" << version_name << R"("})";
}

struct NeedFixture {
  TemporaryDirectory temporary;
  std::filesystem::path root = temporary.root() / "mocktail";
  MapEnvironment environment =
      NativeEnvironment({{"XDG_DATA_HOME", temporary.root().string()}});
  int asked = 0;
  std::string answer = "Required";

  NeedFixture() {
    std::filesystem::create_directories(root);
    std::ofstream(root / "current.json")
        << R"({"schema_version":1,"version_name":"2.748.1527","version_code":1527})";
  }

  void Reject(int code, const std::string& build_id) {
    std::ofstream(root / "update.json")
        << nlohmann::json{{"latest_rejected",
                           {{"version_name", "2.750." + std::to_string(code)},
                            {"version_code", code},
                            {"runtime_build_id", build_id}}}}
               .dump();
  }

  NightcapUpdateNeed Assess() {
    return AssessNightcapUpdateNeed(
        RuntimePaths::FromEnvironment(environment), "abc123",
        [this](const std::string& version, const std::atomic<bool>*) {
          ++asked;
          EXPECT_EQ(version, "2.748.1527");
          return answer;
        });
  }
};

TEST(NightcapUpdateNeedTest, NothingRejectedNeverAsksRoblox) {
  NeedFixture fixture;
  EXPECT_FALSE(fixture.Assess().required);
  EXPECT_EQ(fixture.asked, 0);
}

TEST(NightcapUpdateNeedTest, RequiredWhenRobloxRefusesTheOldOneAndTheNewFailed) {
  NeedFixture fixture;
  fixture.Reject(1600, "abc123");
  const NightcapUpdateNeed need = fixture.Assess();
  EXPECT_TRUE(need.required);
  EXPECT_EQ(need.installed_roblox, "2.748.1527");
  EXPECT_EQ(need.newest_roblox, "2.750.1600");
}

TEST(NightcapUpdateNeedTest, NotRequiredWhileTheOldOneStillJoins) {
  NeedFixture fixture;
  fixture.Reject(1600, "abc123");
  for (const char* answer : {"Recommended", "None", ""}) {
    fixture.answer = answer;
    EXPECT_FALSE(fixture.Assess().required) << answer;
  }
}

TEST(NightcapUpdateNeedTest, ARejectionByAnotherBuildOrOfAnOlderRobloxDoesNotCount) {
  NeedFixture fixture;
  fixture.Reject(1600, "another-build");
  EXPECT_FALSE(fixture.Assess().required);
  fixture.Reject(1527, "abc123");
  EXPECT_FALSE(fixture.Assess().required);
  EXPECT_EQ(fixture.asked, 0);
}

TEST(NightcapUpdaterStatusTest, ReadsTheUpdatersAnswer) {
  TemporaryDirectory temporary;
  ScopedVariable status(
      "MOCKTAIL_TEST_NIGHTCAP_STATUS",
      R"({"can_install":true,"command":"","kind":"appimage","latest":"0.6.0","newer":true,"note":""})");
  const auto environment = NativeEnvironment();
  const NightcapUpdaterStatus read = ReadNightcapUpdaterStatus(
      environment, RuntimePaths::FromEnvironment(environment),
      NightcapCheck::kCached);
  ASSERT_TRUE(read.error.empty()) << read.error;
  EXPECT_TRUE(read.can_install);
  EXPECT_TRUE(read.newer);
  EXPECT_EQ(read.kind, "appimage");
  EXPECT_EQ(read.latest, "0.6.0");
}

TEST(NightcapUpdaterStatusTest, InstallReportsTheUpdatersReason) {
  ScopedVariable failure("MOCKTAIL_TEST_UPDATE_STDERR",
                         "[native-updater] the release signature does not match");
  ScopedVariable exit_code("MOCKTAIL_TEST_UPDATE_EXIT", "1");
  const auto environment = NativeEnvironment();
  const PayloadUpdatePreflightResult result = RunNightcapInstall(
      environment, RuntimePaths::FromEnvironment(environment));
  EXPECT_FALSE(result);
  EXPECT_EQ(result.details, "the release signature does not match");
}

TEST(RobloxUpgradeActionTest, ReadsTheActionFromTheVersionEndpoint) {
  EXPECT_EQ(ReadRobloxUpgradeAction(nlohmann::json::parse(
                R"({"activeVersion":"x","data":{"UpgradeAction":"Required"}})")),
            "Required");
  EXPECT_EQ(ReadRobloxUpgradeAction(nlohmann::json::parse(R"({"data":{}})")), "");
  EXPECT_EQ(ReadRobloxUpgradeAction(
                nlohmann::json::parse(R"({"data":{"UpgradeAction":3}})")),
            "");
  EXPECT_EQ(ReadRobloxUpgradeAction(nlohmann::json::parse("[1]")), "");
}

TEST(BackgroundPayloadUpdateTest, ChecksRightAwayWhenRobloxAsksForAnUpdate) {
  for (const std::string answer : {"Required", "Recommended"}) {
    TemporaryDirectory temporary;
    WriteActivePayload(temporary.root(), "2.742.1059");
    const auto capture = temporary.root() / "argument";
    ScopedVariable captured("MOCKTAIL_TEST_UPDATE_ARGUMENT_CAPTURE",
                            capture.string());
    const auto environment =
        NativeEnvironment({{"XDG_DATA_HOME", temporary.root().string()}});
    std::string asked;
    BackgroundPayloadUpdate update;
    update.Start(environment, RuntimePaths::FromEnvironment(environment),
                 std::chrono::minutes(30),
                 [&asked, answer](const std::string& version,
                                  const std::atomic<bool>*) {
                   asked = version;
                   return answer;
                 });
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (ReadLines(capture).empty() &&
           std::chrono::steady_clock::now() < deadline) {
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    update.Stop();
    EXPECT_EQ(asked, "2.742.1059") << answer;
    EXPECT_EQ(ReadLines(capture), std::vector<std::string>{"--download-only"})
        << answer;
  }
}

TEST(BackgroundPayloadUpdateTest, KeepsTheTimerWhenRobloxHasNoUpdate) {
  for (const std::string answer : {"None", ""}) {
    TemporaryDirectory temporary;
    WriteActivePayload(temporary.root(), "2.742.1059");
    const auto capture = temporary.root() / "argument";
    ScopedVariable captured("MOCKTAIL_TEST_UPDATE_ARGUMENT_CAPTURE",
                            capture.string());
    const auto environment =
        NativeEnvironment({{"XDG_DATA_HOME", temporary.root().string()}});
    std::atomic<bool> asked{false};
    BackgroundPayloadUpdate update;
    update.Start(environment, RuntimePaths::FromEnvironment(environment),
                 std::chrono::minutes(30),
                 [&asked, answer](const std::string&, const std::atomic<bool>*) {
                   asked = true;
                   return answer;
                 });
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    const auto before = std::chrono::steady_clock::now();
    update.Stop();
    EXPECT_LT(std::chrono::steady_clock::now() - before, std::chrono::seconds(1));
    EXPECT_TRUE(asked) << answer;
    EXPECT_FALSE(std::filesystem::exists(capture)) << answer;
  }
}

TEST(BackgroundPayloadUpdateTest, StopInterruptsASlowUpgradeQuestion) {
  TemporaryDirectory temporary;
  WriteActivePayload(temporary.root(), "2.742.1059");
  const auto capture = temporary.root() / "argument";
  ScopedVariable captured("MOCKTAIL_TEST_UPDATE_ARGUMENT_CAPTURE",
                          capture.string());
  const auto environment =
      NativeEnvironment({{"XDG_DATA_HOME", temporary.root().string()}});
  std::atomic<bool> asking{false};
  BackgroundPayloadUpdate update;
  update.Start(environment, RuntimePaths::FromEnvironment(environment),
               std::chrono::minutes(30),
               [&asking](const std::string&, const std::atomic<bool>* cancel) {
                 asking = true;
                 while (!cancel->load()) {
                   std::this_thread::sleep_for(std::chrono::milliseconds(5));
                 }
                 return std::string("Required");
               });
  const auto deadline =
      std::chrono::steady_clock::now() + std::chrono::seconds(3);
  while (!asking && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  const auto before = std::chrono::steady_clock::now();
  update.Stop();
  EXPECT_LT(std::chrono::steady_clock::now() - before, std::chrono::seconds(1));
  EXPECT_FALSE(std::filesystem::exists(capture));
}

TEST(BackgroundPayloadUpdateTest, ARequiredRobloxUpdateGoesBeforeNightcaps) {
  TemporaryDirectory temporary;
  WriteActivePayload(temporary.root(), "2.742.1059");
  const auto order = temporary.root() / "order";
  ScopedVariable order_capture("MOCKTAIL_TEST_UPDATE_ORDER_CAPTURE",
                               order.string());
  const auto environment =
      NativeEnvironment({{"XDG_DATA_HOME", temporary.root().string()}});
  BackgroundPayloadUpdate update;
  update.Start(environment, RuntimePaths::FromEnvironment(environment),
               std::chrono::minutes(30),
               [](const std::string&, const std::atomic<bool>*) {
                 return std::string("Required");
               });
  const auto deadline =
      std::chrono::steady_clock::now() + std::chrono::seconds(3);
  while (ReadLines(order).size() < 2 &&
         std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  std::this_thread::sleep_for(std::chrono::milliseconds(200));
  update.Stop();
  EXPECT_EQ(ReadLines(order), (std::vector<std::string>{"update", "nightcap"}));
}

TEST(BackgroundPayloadUpdateTest, CancelsTheScheduledCheckImmediately) {
  const auto environment = NativeEnvironment();
  BackgroundPayloadUpdate update;
  const auto before = std::chrono::steady_clock::now();
  update.Start(environment, RuntimePaths::FromEnvironment(environment));
  update.Stop();
  EXPECT_LT(std::chrono::steady_clock::now() - before, std::chrono::seconds(1));
}

TEST(BackgroundPayloadUpdateTest, SkipsExplicitPayloadsAndIsolatedCanaries) {
  TemporaryDirectory temporary;
  const auto capture = temporary.root() / "argument";
  ScopedVariable captured("MOCKTAIL_TEST_UPDATE_ARGUMENT_CAPTURE",
                          capture.string());
  for (const char* name : {"ROBLOX_LIB_PATH", "MOCKTAIL_SKIP_UPDATE_CHECK",
                           "MOCKTAIL_ISOLATED_CANARY"}) {
    const auto environment = NativeEnvironment({{name, "1"}});
    BackgroundPayloadUpdate update;
    update.Start(environment, RuntimePaths::FromEnvironment(environment),
                 std::chrono::milliseconds(1));
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    update.Stop();
  }
  EXPECT_FALSE(std::filesystem::exists(capture));
}

TEST(PayloadUpdatePreflightTest, SaysWhenRobloxUpdateChecksAreOff) {
  EXPECT_FALSE(RobloxUpdateChecksOff(NativeEnvironment()));
  EXPECT_TRUE(RobloxUpdateChecksOff(
      NativeEnvironment({{"MOCKTAIL_SKIP_UPDATE_CHECK", "1"}})));
  EXPECT_TRUE(RobloxUpdateChecksOff(
      NativeEnvironment({{"ROBLOX_LIB_PATH", "/x/libroblox.so"}})));
}

TEST(PayloadUpdatePreflightTest, RunsNativeUpdater) {
  TemporaryDirectory temporary;
  const MapEnvironment environment = NativeEnvironment();
  const RuntimePaths paths = RuntimePaths::FromEnvironment(environment);
  const auto result = RunPayloadUpdatePreflight(environment, paths);
  ASSERT_TRUE(result) << result.error;
  EXPECT_TRUE(result.attempted);
}

TEST(PayloadUpdatePreflightTest, AsksStartupToInstallTheWaitingBuild) {
  TemporaryDirectory temporary;
  const std::filesystem::path capture = temporary.root() / "argument";
  ScopedVariable capture_variable("MOCKTAIL_TEST_UPDATE_ARGUMENT_CAPTURE",
                                  capture.string());
  const MapEnvironment environment = NativeEnvironment();
  const RuntimePaths paths = RuntimePaths::FromEnvironment(environment);
  ASSERT_TRUE(RunPayloadUpdatePreflight(environment, paths));
  EXPECT_EQ(ReadLines(capture),
            std::vector<std::string>({"--startup-preflight"}));
  ASSERT_TRUE(RunPayloadUpdatePreflight(environment, paths, false, true));
  EXPECT_EQ(ReadLines(capture),
            std::vector<std::string>({"--startup-preflight", "--install-waiting"}));
}

TEST(PayloadUpdatePreflightTest, HomesUpdateRunsAFullUpdate) {
  TemporaryDirectory temporary;
  const std::filesystem::path capture = temporary.root() / "argument";
  ScopedVariable capture_variable("MOCKTAIL_TEST_UPDATE_ARGUMENT_CAPTURE",
                                  capture.string());
  const MapEnvironment environment = NativeEnvironment();
  const RuntimePaths paths = RuntimePaths::FromEnvironment(environment);
  const auto result = RunRobloxUpdate(environment, paths);
  ASSERT_TRUE(result) << result.error;
  EXPECT_TRUE(result.attempted);
  EXPECT_TRUE(std::filesystem::exists(capture));
  EXPECT_TRUE(ReadLines(capture).empty());
}

// The window is opened before the game exports its backend, so the test
// launch must take it from the config.
TEST(PayloadUpdatePreflightTest, HomesUpdateTestsWithTheConfiguredBackend) {
  TemporaryDirectory temporary;
  const std::filesystem::path capture = temporary.root() / "backend";
  ScopedVariable capture_variable("MOCKTAIL_TEST_UPDATE_BACKEND_CAPTURE",
                                  capture.string());
  std::ofstream(temporary.root() / "config.yaml")
      << "version: 1\ngraphics:\n  backend: gles\n";
  const MapEnvironment environment =
      NativeEnvironment({{"MOCKTAIL_CONFIG_ROOT", temporary.root().string()}});
  const RuntimePaths paths = RuntimePaths::FromEnvironment(environment);
  ASSERT_TRUE(RunRobloxUpdate(environment, paths));
  EXPECT_EQ(ReadLines(capture), std::vector<std::string>({"gles"}));
}

TEST(PayloadUpdatePreflightTest, RunsForceLatestThroughNativeUpdater) {
  TemporaryDirectory temporary;
  const std::filesystem::path capture = temporary.root() / "argument";
  ScopedVariable capture_variable("MOCKTAIL_TEST_UPDATE_ARGUMENT_CAPTURE",
                                  capture.string());
  const MapEnvironment environment = NativeEnvironment();
  const RuntimePaths paths = RuntimePaths::FromEnvironment(environment);

  const auto result = RunPayloadUpdatePreflight(environment, paths, true);

  ASSERT_TRUE(result) << result.error;
  EXPECT_TRUE(result.attempted);
  EXPECT_EQ(ReadLines(capture),
            std::vector<std::string>({"--force-run-latest"}));
}

TEST(PayloadUpdatePreflightTest, RunsPackagedUpdaterFromProjectBin) {
  TemporaryDirectory temporary;
  const std::filesystem::path project_root = temporary.root() / "portable";
  const std::filesystem::path helper = project_root / "bin/mocktail_updater";
  ASSERT_TRUE(std::filesystem::create_directories(helper.parent_path()));
  ASSERT_TRUE(std::filesystem::copy_file(MOCKTAIL_TEST_UPDATE_HELPER, helper));
  std::filesystem::permissions(
      helper,
      std::filesystem::perms::owner_exec | std::filesystem::perms::group_exec |
          std::filesystem::perms::others_exec,
      std::filesystem::perm_options::add);
  const MapEnvironment environment(
      {{"MOCKTAIL_PROJECT_ROOT", project_root.string()}});
  const RuntimePaths paths = RuntimePaths::FromEnvironment(environment);

  const auto result = RunPayloadUpdatePreflight(environment, paths);

  ASSERT_TRUE(result) << result.error;
  EXPECT_TRUE(result.attempted);
}

TEST(PayloadUpdatePreflightTest, StreamsUpdaterStagesToNativeDialog) {
  TemporaryDirectory temporary;
  const std::filesystem::path capture = temporary.root() / "progress";
  ScopedVariable capture_variable("MOCKTAIL_TEST_PROGRESS_CAPTURE",
                                  capture.string());
  const MapEnvironment environment = NativeEnvironment({
      {"MOCKTAIL_UPDATE_PROGRESS_HELPER", MOCKTAIL_TEST_PROGRESS_HELPER},
      {"DISPLAY", ":test"},
  });
  const RuntimePaths paths = RuntimePaths::FromEnvironment(environment);
  const auto result = RunPayloadUpdatePreflight(environment, paths);
  ASSERT_TRUE(result) << result.error;
  EXPECT_EQ(ReadLines(capture),
            std::vector<std::string>({"PDownloading Roblox...", "S"}));
}

class PayloadUpdateDescriptorTest : public testing::TestWithParam<int> {};

TEST_P(PayloadUpdateDescriptorTest, KeepsErrorsSeparateFromProgress) {
  TemporaryDirectory temporary;
  const auto capture = temporary.root() / "progress";
  ScopedVariable capture_variable("MOCKTAIL_TEST_PROGRESS_CAPTURE",
                                  capture.string());
  ScopedVariable exit_variable("MOCKTAIL_TEST_UPDATE_EXIT", "1");
  ScopedVariable stderr_variable("MOCKTAIL_TEST_UPDATE_STDERR",
                                  "[native-updater] cannot verify Roblox");
  const auto environment = NativeEnvironment({
      {"MOCKTAIL_UPDATE_PROGRESS_HELPER", MOCKTAIL_TEST_PROGRESS_HELPER},
      {"DISPLAY", ":test"},
  });
  const auto paths = RuntimePaths::FromEnvironment(environment);
  ReservedDescriptors reserved(GetParam());
  for (int descriptor = GetParam(); descriptor < GetParam() + 3; ++descriptor) {
    ASSERT_EQ(fcntl(descriptor, F_GETFD), -1)
        << "unexpected open descriptor " << descriptor;
  }

  const auto result = RunPayloadUpdatePreflight(environment, paths);

  EXPECT_FALSE(result);
  EXPECT_EQ(result.details, "cannot verify Roblox");
  EXPECT_EQ(ReadLines(capture),
            std::vector<std::string>({"PDownloading Roblox...", "S"}));
}

INSTANTIATE_TEST_SUITE_P(ProgressChannel, PayloadUpdateDescriptorTest,
                         testing::Values(7, 8, 9, 10, 11));

TEST(PayloadUpdatePreflightTest, KeepsProgressWorkingWhenStderrWasClosed) {
  TemporaryDirectory temporary;
  const auto capture = temporary.root() / "progress";
  ScopedVariable capture_variable("MOCKTAIL_TEST_PROGRESS_CAPTURE",
                                  capture.string());
  ScopedVariable exit_variable("MOCKTAIL_TEST_UPDATE_EXIT", "1");
  ScopedVariable stderr_variable("MOCKTAIL_TEST_UPDATE_STDERR",
                                  "[native-updater] cannot verify Roblox");
  const auto environment = NativeEnvironment({
      {"MOCKTAIL_UPDATE_PROGRESS_HELPER", MOCKTAIL_TEST_PROGRESS_HELPER},
      {"DISPLAY", ":test"},
  });
  const auto paths = RuntimePaths::FromEnvironment(environment);
  const int saved_stderr = fcntl(STDERR_FILENO, F_DUPFD_CLOEXEC, 3);
  ASSERT_GE(saved_stderr, 0);
  close(STDERR_FILENO);

  const auto result = RunPayloadUpdatePreflight(environment, paths);

  const int restored = dup2(saved_stderr, STDERR_FILENO);
  close(saved_stderr);
  ASSERT_EQ(restored, STDERR_FILENO);
  EXPECT_FALSE(result);
  EXPECT_EQ(result.details, "cannot verify Roblox");
  EXPECT_EQ(ReadLines(capture),
            std::vector<std::string>({"PDownloading Roblox...", "S"}));
}

TEST(PayloadUpdatePreflightTest, PassesExactResolvedXdgPathsToUpdater) {
  TemporaryDirectory temporary;
  const std::filesystem::path home = temporary.root() / "home";
  const std::filesystem::path capture = temporary.root() / "paths";
  ScopedVariable capture_variable("MOCKTAIL_TEST_UPDATE_CAPTURE",
                                  capture.string());
  const MapEnvironment environment =
      NativeEnvironment({{"HOME", home.string()}});
  const RuntimePaths paths = RuntimePaths::FromEnvironment(environment);
  const auto result = RunPayloadUpdatePreflight(environment, paths);
  ASSERT_TRUE(result) << result.error;
  EXPECT_EQ(ReadLines(capture),
            std::vector<std::string>({
                (home / ".config/mocktail/config.yaml").string(),
                (home / ".local/share/mocktail").string(),
                (home / ".cache/mocktail").string(),
                (home / ".local/state/mocktail").string(),
            }));
}

TEST(PayloadUpdatePreflightTest, ExplicitLibrarySkipsUpdater) {
  ScopedVariable exit_variable("MOCKTAIL_TEST_UPDATE_EXIT", "7");
  const MapEnvironment environment =
      NativeEnvironment({{"ROBLOX_LIB_PATH", "/tmp/fixture.so"}});
  const RuntimePaths paths = RuntimePaths::FromEnvironment(environment);
  const auto result = RunPayloadUpdatePreflight(environment, paths);
  ASSERT_TRUE(result) << result.error;
  EXPECT_FALSE(result.attempted);
}

TEST(PayloadUpdatePreflightTest, RunnableManagedPayloadChecksForLatest) {
  TemporaryDirectory temporary;
  const std::filesystem::path data_root = temporary.root() / "data";
  constexpr std::string_view kBuildId =
      "1686400865ae0e408cd7bd67de7a439625c6fd13";
  const std::string payload_id = "2628-" + std::string(kBuildId);
  const std::filesystem::path payload_root =
      data_root / "payloads" / payload_id;
  ASSERT_TRUE(
      std::filesystem::create_directories(payload_root / "assets/content"));
  std::ofstream(payload_root / "libroblox.so") << "fixture";
  std::ofstream(data_root / "current.json")
      << "{\"schema_version\":1,\"payload_id\":\"" << payload_id
      << "\",\"payload_path\":\"payloads/" << payload_id
      << "\",\"version_name\":\"2.727.1199\",\"version_code\":2628,"
         "\"elf_build_id\":\""
      << kBuildId << "\"}\n";
  const MapEnvironment environment =
      NativeEnvironment({{"MOCKTAIL_DATA_ROOT", data_root.string()}});
  const RuntimePaths paths = RuntimePaths::FromEnvironment(environment);
  const auto result = RunPayloadUpdatePreflight(environment, paths);
  ASSERT_TRUE(result) << result.error;
  EXPECT_TRUE(result.attempted);
}

TEST(PayloadUpdatePreflightTest, LegacyProbationPayloadCrossesNativeUpdater) {
  TemporaryDirectory temporary;
  const std::filesystem::path data_root = temporary.root() / "data";
  constexpr std::string_view kBuildId =
      "48fc8ee1fb36fc39072fd8619154ce90eea4b316";
  constexpr std::string_view kGeneration =
      "0123456789abcdef0123456789abcdef01234567";
  const std::string payload_id = "2718-" + std::string(kBuildId);
  const std::filesystem::path payload_root =
      data_root / "payloads" / payload_id;
  ASSERT_TRUE(
      std::filesystem::create_directories(payload_root / "assets/content"));
  std::ofstream(payload_root / "libroblox.so") << "fixture";
  const std::string artifact =
      payload_id + "-" + std::string(kGeneration) + ".json";
  for (const std::string_view directory :
       {"approvals", "host_abi_profiles", "compatibility_profiles"}) {
    ASSERT_TRUE(std::filesystem::create_directories(data_root / directory));
    std::ofstream(data_root / directory / artifact) << "{}\n";
  }
  std::ofstream(data_root / "current.json")
      << "{\"schema_version\":1,\"payload_id\":\"" << payload_id
      << "\",\"payload_path\":\"payloads/" << payload_id
      << "\",\"version_name\":\"2.730.790\",\"version_code\":2718,"
         "\"elf_build_id\":\""
      << kBuildId << "\",\"approval_path\":\"approvals/" << artifact
      << "\",\"host_abi_profile_path\":\"host_abi_profiles/" << artifact
      << "\",\"compatibility_manifest_path\":\"compatibility_profiles/"
      << artifact << "\"}\n";
  const MapEnvironment environment =
      NativeEnvironment({{"MOCKTAIL_DATA_ROOT", data_root.string()}});
  const RuntimePaths paths = RuntimePaths::FromEnvironment(environment);
  const auto result = RunPayloadUpdatePreflight(environment, paths);
  ASSERT_TRUE(result) << result.error;
  EXPECT_TRUE(result.attempted);
}

TEST(PayloadUpdatePreflightTest, RejectsRelativeUpdaterOverride) {
  const MapEnvironment environment(
      {{"MOCKTAIL_UPDATE_HELPER", "build/mocktail_updater"}});
  const RuntimePaths paths = RuntimePaths::FromEnvironment(environment);
  const auto result = RunPayloadUpdatePreflight(environment, paths);
  ASSERT_TRUE(result) << result.error;
  EXPECT_FALSE(result.attempted);
}

TEST(PayloadUpdatePreflightTest, PropagatesUpdaterFailure) {
  ScopedVariable exit_variable("MOCKTAIL_TEST_UPDATE_EXIT", "7");
  const MapEnvironment environment = NativeEnvironment();
  const RuntimePaths paths = RuntimePaths::FromEnvironment(environment);
  const auto result = RunPayloadUpdatePreflight(environment, paths);
  EXPECT_FALSE(result);
  EXPECT_TRUE(result.attempted);
  EXPECT_EQ(result.error, "Roblox update preflight failed");
  EXPECT_EQ(result.details,
            "the updater exited with status 7 without reporting a reason");
}

TEST(PayloadUpdatePreflightTest, ReportsSignalWhenUpdaterCrashesSilently) {
  ScopedVariable signal_variable("MOCKTAIL_TEST_UPDATE_SIGNAL",
                                  std::to_string(SIGTERM));
  const auto environment = NativeEnvironment();
  const auto result = RunPayloadUpdatePreflight(
      environment, RuntimePaths::FromEnvironment(environment));

  EXPECT_FALSE(result);
  EXPECT_TRUE(result.attempted);
  EXPECT_NE(result.details.find("killed by signal " +
                                std::to_string(SIGTERM)), std::string::npos);
}

TEST(PayloadUpdatePreflightTest, ReportsSilentForcedLatestFailure) {
  ScopedVariable exit_variable("MOCKTAIL_TEST_UPDATE_EXIT", "127");
  const auto environment = NativeEnvironment();
  const auto result = RunPayloadUpdatePreflight(
      environment, RuntimePaths::FromEnvironment(environment), true);

  EXPECT_FALSE(result);
  EXPECT_EQ(result.error, "forced latest Roblox run failed");
  EXPECT_EQ(result.details,
            "the updater exited with status 127 without reporting a reason");
}

TEST(PayloadUpdatePreflightTest, ReportsSignalAlongsideLastUpdaterMessage) {
  ScopedVariable signal_variable("MOCKTAIL_TEST_UPDATE_SIGNAL",
                                  std::to_string(SIGTERM));
  ScopedVariable stderr_variable("MOCKTAIL_TEST_UPDATE_STDERR",
                                  "[native-updater] checking Roblox");
  const auto environment = NativeEnvironment();
  const auto result = RunPayloadUpdatePreflight(
      environment, RuntimePaths::FromEnvironment(environment));

  EXPECT_FALSE(result);
  EXPECT_EQ(result.details, "checking Roblox; then the updater was killed by "
                            "signal " + std::to_string(SIGTERM) + " (" +
                            strsignal(SIGTERM) + ")");
}

TEST(PayloadUpdatePreflightTest, ReportsUpdaterFailureDetails) {
  ScopedVariable exit_variable("MOCKTAIL_TEST_UPDATE_EXIT", "1");
  ScopedVariable stderr_variable(
      "MOCKTAIL_TEST_UPDATE_STDERR",
      "[native-updater] latest Roblox failed probation (api.pureapk.com "
      "request returned status 503)");
  const MapEnvironment environment = NativeEnvironment();
  const RuntimePaths paths = RuntimePaths::FromEnvironment(environment);
  const auto result = RunPayloadUpdatePreflight(environment, paths);
  EXPECT_FALSE(result);
  EXPECT_EQ(result.error, "Roblox update preflight failed");
  EXPECT_EQ(result.details,
            "latest Roblox failed probation (api.pureapk.com request returned "
            "status 503)");
}

// The launcher leaves descriptors 8 to 10 free, as this test lays them out.
// Neither the progress channel nor the relay may close the other's end.
TEST(PayloadUpdatePreflightTest, ReportsUpdaterFailureDetailsWhileProgressIsShown) {
  TemporaryDirectory temporary;
  ScopedVariable capture_variable("MOCKTAIL_TEST_PROGRESS_CAPTURE",
                                  (temporary.root() / "progress").string());
  ScopedVariable exit_variable("MOCKTAIL_TEST_UPDATE_EXIT", "1");
  ScopedVariable stderr_variable(
      "MOCKTAIL_TEST_UPDATE_STDERR",
      "[native-updater] Failed to connect to api.pureapk.com");
  const MapEnvironment environment = NativeEnvironment({
      {"MOCKTAIL_UPDATE_PROGRESS_HELPER", MOCKTAIL_TEST_PROGRESS_HELPER},
      {"DISPLAY", ":test"},
  });
  const RuntimePaths paths = RuntimePaths::FromEnvironment(environment);

  std::vector<int> fillers;
  int next = -1;
  while ((next = open("/dev/null", O_RDONLY | O_CLOEXEC)) >= 0 && next < 8) {
    fillers.push_back(next);
  }
  if (next >= 0) close(next);
  const bool laid_out = next == 8 && fcntl(9, F_GETFD) < 0 &&
                        fcntl(10, F_GETFD) < 0;
  std::optional<mocktail::runtime::PayloadUpdatePreflightResult> result;
  if (laid_out) result = RunPayloadUpdatePreflight(environment, paths);
  for (const int filler : fillers) close(filler);
  if (!laid_out) GTEST_SKIP() << "descriptors 8 to 10 are not free";

  EXPECT_FALSE(*result);
  EXPECT_EQ(result->details, "Failed to connect to api.pureapk.com");
}

TEST(PayloadUpdatePreflightTest, DescribesAFailureWithItsFaqHintFirst) {
  EXPECT_EQ(
      DescribeUpdateFailure(
          "no Roblox payload could be installed; Roblox 2.736.1408 (2998) "
          "could not be prepared: apk-pure: Failed to connect to "
          "api.pureapk.com:443 after 5001 ms: Could not connect to server; "
          "your internet provider or network may be blocking the Roblox APK "
          "download, see \"The update cannot reach the download server\" in "
          "the FAQ"),
      "Your internet provider or network may be blocking the Roblox APK "
      "download, see \"The update cannot reach the download server\" in the "
      "FAQ.\n\nDetails: Failed to connect to api.pureapk.com:443 after 5001 "
      "ms: Could not connect to server");
}

TEST(PayloadUpdatePreflightTest, DescribesAFailureWithoutAHintAsIs) {
  EXPECT_EQ(DescribeUpdateFailure("apk-pure: APKPure returned no versions"),
            "APKPure returned no versions");
  EXPECT_EQ(DescribeUpdateFailure("latest Roblox failed probation"),
            "Latest Roblox failed probation");
  EXPECT_EQ(DescribeUpdateFailure(""), "");
}

TEST(PayloadUpdatePreflightTest, ReportsSignalWhenUpdaterIsKilled) {
  ScopedVariable signal_variable("MOCKTAIL_TEST_UPDATE_SIGNAL", "9");
  const MapEnvironment environment = NativeEnvironment();
  const RuntimePaths paths = RuntimePaths::FromEnvironment(environment);
  const auto result = RunPayloadUpdatePreflight(environment, paths);
  EXPECT_FALSE(result);
  EXPECT_EQ(result.error, "Roblox update preflight failed");
  EXPECT_EQ(result.details,
            "the updater was killed by signal 9 (Killed) before it reported "
            "a reason");
}

TEST(PayloadUpdatePreflightTest, ReportsExitStatusWhenUpdaterGivesNoReason) {
  ScopedVariable exit_variable("MOCKTAIL_TEST_UPDATE_EXIT", "7");
  const MapEnvironment environment = NativeEnvironment();
  const RuntimePaths paths = RuntimePaths::FromEnvironment(environment);
  const auto result = RunPayloadUpdatePreflight(environment, paths);
  EXPECT_FALSE(result);
  EXPECT_EQ(result.details,
            "the updater exited with status 7 without reporting a reason");
}

TEST(PayloadUpdatePreflightTest, KeepsLastUpdaterFailureOverWarnings) {
  ScopedVariable exit_variable("MOCKTAIL_TEST_UPDATE_EXIT", "1");
  ScopedVariable stderr_variable(
      "MOCKTAIL_TEST_UPDATE_STDERR",
      "[native-updater] warning: configuration key is unknown\n"
      "unrelated diagnostic line\n"
      "[native-updater] supported fallback also failed");
  const MapEnvironment environment = NativeEnvironment();
  const RuntimePaths paths = RuntimePaths::FromEnvironment(environment);
  const auto result = RunPayloadUpdatePreflight(environment, paths);
  EXPECT_FALSE(result);
  EXPECT_EQ(result.details, "supported fallback also failed");
}

TEST(PayloadUpdatePreflightTest, LeavesDetailsEmptyWhenUpdaterSucceeds) {
  ScopedVariable stderr_variable(
      "MOCKTAIL_TEST_UPDATE_STDERR",
      "[native-updater] installed exact-supported Roblox 2.727.1199 (2628)");
  const MapEnvironment environment = NativeEnvironment();
  const RuntimePaths paths = RuntimePaths::FromEnvironment(environment);
  const auto result = RunPayloadUpdatePreflight(environment, paths);
  ASSERT_TRUE(result) << result.error;
  EXPECT_TRUE(result.details.empty());
}

}  // namespace
}  // namespace mocktail::runtime
