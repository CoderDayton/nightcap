#include "runtime/server_history.h"
#include "runtime/launcher.h"
#include "runtime/server_history_recorder.h"

#include <gtest/gtest.h>
#include <fcntl.h>
#include <stdlib.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <string>
#include <vector>

namespace nightcap::session {
namespace {

namespace fs = std::filesystem;
using mocktail::runtime::RobloxExperienceLaunchRequest;
using mocktail::runtime::RobloxExperiencePresencePhase;

constexpr char kJob[] = "6f1d6a0e-5c1b-4d0e-9a51-1b2c3d4e5f60";
constexpr char kOtherJob[] = "0a1b2c3d-4e5f-4a6b-8c7d-9e0f1a2b3c4d";

PastServer Server(std::int64_t place, std::string job, std::int64_t played = 1,
                  bool is_public = true) {
  PastServer server;
  server.place_id = place;
  server.job_id = std::move(job);
  server.public_server = is_public;
  server.last_played = played;
  return server;
}

std::string JoinLine(const std::string& job, std::int64_t place) {
  return "2026-11-16T17:25:18.681Z,858.681030,2840d6c0,6 [FLog::Output] ! "
         "Joining game '" +
         job + "' place " + std::to_string(place) + " at 128.116.2.33";
}

std::string Contents(const fs::path& file) {
  std::ifstream in(file);
  return {std::istreambuf_iterator<char>(in), {}};
}

class ServerHistoryTest : public ::testing::Test {
 protected:
  void SetUp() override {
    std::string pattern =
        (fs::temp_directory_path() / "nightcap-servers-XXXXXX").string();
    ASSERT_NE(::mkdtemp(pattern.data()), nullptr);
    root_ = pattern;
    file_ = ServerHistoryFile(root_ / "state");
  }
  void TearDown() override { fs::remove_all(root_); }
  void Write(const std::string& text) {
    fs::create_directories(file_.parent_path());
    std::ofstream(file_) << text;
  }
  bool Update(const std::function<void(ServerList&)>& change) {
    std::string error;
    const bool ok = UpdateServerHistory(file_, change, &error);
    if (!ok) last_error_ = error;
    return ok;
  }

  fs::path root_;
  fs::path file_;
  std::string last_error_;
};

TEST(ServerListTest, ARepeatVisitMovesToTheFrontAndKeepsItsName) {
  ServerList list;
  PastServer first = Server(1, kJob, 10);
  first.place_name = "Obby";
  AddServer(list, first, 20);
  AddServer(list, Server(2, "", 11), 20);
  AddServer(list, Server(1, kJob, 12), 20);
  ASSERT_EQ(list.size(), 2u);
  EXPECT_EQ(list[0].place_id, 1);
  EXPECT_EQ(list[0].last_played, 12);
  EXPECT_EQ(list[0].place_name, "Obby");
  EXPECT_EQ(list[1].place_id, 2);
}

TEST(ServerListTest, ARepeatVisitKeepsTheRegionUntilANewOneIsFound) {
  ServerList list;
  PastServer first = Server(1, kJob, 10);
  first.region = "Frankfurt, Germany";
  AddServer(list, first, 20);
  AddServer(list, Server(1, kJob, 12), 20);
  EXPECT_EQ(list[0].region, "Frankfurt, Germany");
  PastServer moved = Server(1, kJob, 13);
  moved.region = "Paris, France";
  AddServer(list, moved, 20);
  EXPECT_EQ(list[0].region, "Paris, France");
  AddServer(list, Server(1, "aa-bb", 14), 20);
  EXPECT_EQ(list[0].region, "") << "another server of the place may be elsewhere";
}

TEST(ServerListTest, AnotherServerOfAKnownPlaceTakesItsName) {
  ServerList list;
  PastServer known = Server(1, kJob);
  known.place_name = "Obby";
  known.icon_url = "https://tr.rbxcdn.com/icon";
  AddServer(list, known, 20);
  AddServer(list, Server(1, "aa-bb"), 20);
  ASSERT_EQ(list.size(), 2u);
  EXPECT_EQ(list[0].job_id, "aa-bb");
  EXPECT_EQ(list[0].place_name, "Obby");
  EXPECT_EQ(list[0].icon_url, "https://tr.rbxcdn.com/icon");
}

TEST(ServerListTest, ARejoinOfTheSameServerWithoutARequestKeepsItsCode) {
  ServerList list;
  PastServer joined = Server(42, kJob, 10, false);
  joined.join_type = "private";
  joined.access_code = "9a1f";
  AddServer(list, joined, 20);
  PastServer again = Server(42, kJob, 11, false);
  again.join_type = "teleport";
  AddServer(list, again, 20);
  ASSERT_EQ(list.size(), 1u);
  EXPECT_EQ(list[0].last_played, 11);
  EXPECT_EQ(list[0].join_type, "private");
  EXPECT_EQ(list[0].access_code, "9a1f");
  EXPECT_TRUE(CanRejoin(list[0]));
}

TEST(ServerListTest, TheOldestFallOffPastTheLimit) {
  ServerList list;
  for (int place = 1; place <= 7; ++place) AddServer(list, Server(place, ""), 5);
  ASSERT_EQ(list.size(), 5u);
  EXPECT_EQ(list.front().place_id, 7);
  EXPECT_EQ(list.back().place_id, 3);
}

TEST(ServerListTest, TeleportsFallOffBeforeServersThatCanBeRejoined) {
  ServerList list;
  AddServer(list, Server(1, kJob, 10), 2);
  PastServer teleport = Server(2, kOtherJob, 11, false);
  teleport.join_type = "teleport";
  AddServer(list, teleport, 2);
  teleport.job_id = "aa-bb";
  teleport.last_played = 12;
  AddServer(list, teleport, 2);
  ASSERT_EQ(list.size(), 2u);
  EXPECT_EQ(list[0].job_id, "aa-bb");
  EXPECT_EQ(list[1].place_id, 1);
  EXPECT_TRUE(CanRejoin(list[1]));
}

TEST(ServerListTest, RejoinLinksRepeatWhatTheJoinUsed) {
  EXPECT_EQ(RejoinLink(Server(42, kJob)),
            std::string("roblox://experiences/start?placeId=42&gameInstanceId=") +
                kJob);
  EXPECT_EQ(RejoinLink(Server(42, "")), "roblox://experiences/start?placeId=42");

  PastServer link = Server(42, kJob, 1, false);
  link.join_type = "private";
  link.access_code = "9a1f";
  link.link_code = "0123";
  EXPECT_EQ(RejoinLink(link),
            "roblox://experiences/start?placeId=42&linkCode=0123");
  link.link_code.clear();
  EXPECT_EQ(RejoinLink(link),
            "roblox://experiences/start?placeId=42&accessCode=9a1f");
  link.join_type = "reserved";
  EXPECT_EQ(RejoinLink(link),
            "roblox://experiences/start?placeId=42&reservedServerAccessCode=9a1f");
  EXPECT_TRUE(CanRejoin(link));

  PastServer teleport = Server(42, kJob, 1, false);
  teleport.join_type = "teleport";
  EXPECT_EQ(RejoinLink(teleport), "roblox://experiences/start?placeId=42")
      << "nothing to repeat: the place";
  EXPECT_FALSE(CanRejoin(teleport));
  EXPECT_TRUE(CanRejoin(Server(42, kJob)));
}

TEST(ServerListTest, InviteLinksNeverCarryAnAccessCode) {
  EXPECT_EQ(InviteLink(Server(42, kJob)),
            std::string("https://coderdayton.github.io/nightcap/join.html"
                        "#placeId=42&gameInstanceId=") +
                kJob);
  EXPECT_EQ(InviteLink(Server(42, "")), "");

  PastServer hidden = Server(42, kJob, 1, false);
  hidden.join_type = "private";
  hidden.access_code = "9a1f";
  hidden.link_code = "0123";
  EXPECT_EQ(InviteLink(hidden),
            "https://www.roblox.com/games/42?privateServerLinkCode=0123");
  hidden.link_code.clear();
  EXPECT_EQ(InviteLink(hidden), "");
  hidden.join_type = "reserved";
  EXPECT_EQ(InviteLink(hidden), "");
}

TEST(ServerListTest, TheLauncherJoinsTheServerAnInviteLinkNames) {
  PastServer with_link_code = Server(42, kJob, 1, false);
  with_link_code.link_code = "0123";
  for (const PastServer& server : {Server(42, kJob), with_link_code}) {
    std::string error;
    EXPECT_EQ(nightcap::launcher::JoinLinkFromInput(InviteLink(server), &error),
              RejoinLink(server))
        << error;
  }
}

TEST(ServerJoinLineTest, ReadsTheServerAndPlaceFromRobloxsJoinLine) {
  const std::optional<GameJoinLine> line =
      ParseGameJoinLog(JoinLine(kJob, 100860415498291));
  ASSERT_TRUE(line.has_value());
  EXPECT_EQ(line->job_id, kJob);
  EXPECT_EQ(line->place_id, 100860415498291);
}

TEST(ServerJoinLineTest, IgnoresOtherLinesAndMalformedJoins) {
  EXPECT_FALSE(ParseGameJoinLog("[FLog::Output] AnalyticsSessionId is 1234."));
  EXPECT_FALSE(ParseGameJoinLog("! Joining game '' place 42 at 1.2.3.4"));
  EXPECT_FALSE(ParseGameJoinLog("! Joining game 'ab-12' place 0 at 1.2.3.4"));
  EXPECT_FALSE(ParseGameJoinLog("! Joining game 'ab-12' place x at 1.2.3.4"));
  EXPECT_FALSE(ParseGameJoinLog("! Joining game '../etc' place 42 at 1.2.3.4"));
  EXPECT_FALSE(ParseGameJoinLog("! Joining game 'ab-12"));
}

TEST_F(ServerHistoryTest, TheJoinsCodesRoundTrip) {
  PastServer server = Server(99, kJob, 1700000000, false);
  server.region = "Ashburn, United States";
  server.join_type = "private";
  server.access_code = "9a1f-77";
  server.link_code = "0123";
  ASSERT_TRUE(Update([&](ServerList& list) { AddServer(list, server, 20); }))
      << last_error_;
  const ServerList read = ReadServerHistory(file_);
  ASSERT_EQ(read.size(), 1u);
  EXPECT_EQ(read[0], server);
}

TEST_F(ServerHistoryTest, AMissingFileIsAnEmptyList) {
  EXPECT_TRUE(ReadServerHistory(file_).empty());
}

TEST_F(ServerHistoryTest, UpdatesRoundTripThroughAPrivateFile) {
  PastServer server = Server(99, kJob, 1700000000);
  server.place_name = "Brookhaven";
  ASSERT_TRUE(Update([&](ServerList& list) { AddServer(list, server, 20); }))
      << last_error_;
  EXPECT_EQ(ReadServerHistory(file_), ServerList{server});
  struct stat info{};
  ASSERT_EQ(::stat(file_.c_str(), &info), 0);
  EXPECT_EQ(info.st_mode & 0777, 0600u);

  ASSERT_TRUE(Update([](ServerList& list) { list.clear(); })) << last_error_;
  EXPECT_TRUE(ReadServerHistory(file_).empty());
}

TEST_F(ServerHistoryTest, EntriesThatDoNotParseAreSkipped) {
  Write(R"({"servers": [
    {"place_id": 5, "job_id": "ab-12", "public": true, "last_played": 3, "name": "Kept"},
    {"place_id": "5"},
    {"place_id": -1, "job_id": ""},
    {"place_id": 6, "job_id": "../../etc"},
    {"place_id": 5, "job_id": "ab-12"},
    7
  ]})");
  const ServerList list = ReadServerHistory(file_);
  ASSERT_EQ(list.size(), 1u);
  EXPECT_EQ(list[0].place_name, "Kept");
  EXPECT_TRUE(list[0].public_server);
}

TEST_F(ServerHistoryTest, CodesThatAreNotLinkSafeAreDropped) {
  Write(R"({"servers": [
    {"place_id": 5, "job_id": "ab-12", "access_code": "a&b", "link_code": "x/y"}
  ]})");
  const ServerList list = ReadServerHistory(file_);
  ASSERT_EQ(list.size(), 1u);
  EXPECT_EQ(list[0].access_code, "");
  EXPECT_EQ(list[0].link_code, "");
}

TEST_F(ServerHistoryTest, AFileThatIsNotJsonIsAnEmptyList) {
  Write("not json");
  EXPECT_TRUE(ReadServerHistory(file_).empty());
}

TEST_F(ServerHistoryTest, AnUpdateSetsABrokenFileAsideInsteadOfErasingIt) {
  Write("{\"servers\": [ cut short");
  ASSERT_TRUE(Update([](ServerList& list) { AddServer(list, Server(1, kJob), 20); }))
      << last_error_;
  EXPECT_EQ(Contents(file_.string() + ".bad"), "{\"servers\": [ cut short");
  ASSERT_EQ(ReadServerHistory(file_).size(), 1u);
}

TEST_F(ServerHistoryTest, AnUpdateLeavesAFileItCannotReadAlone) {
  const fs::path real = root_ / "elsewhere.json";
  std::ofstream(real) << "kept";
  fs::create_directories(file_.parent_path());
  fs::create_symlink(real, file_);
  EXPECT_FALSE(Update([](ServerList& list) { AddServer(list, Server(1, kJob), 20); }));
  EXPECT_TRUE(fs::is_symlink(file_));
  EXPECT_EQ(Contents(real), "kept");
}

TEST_F(ServerHistoryTest, AnUpdateLeavesAFileItHasNoPermissionToReadAlone) {
  Write(R"({"servers": []})");
  fs::permissions(file_, fs::perms::none);
  if (::access(file_.c_str(), R_OK) == 0) GTEST_SKIP() << "running as root";
  EXPECT_FALSE(Update([](ServerList& list) { AddServer(list, Server(1, kJob), 20); }));
  EXPECT_TRUE(fs::exists(file_));
  EXPECT_FALSE(fs::exists(file_.string() + ".bad"));
  fs::permissions(file_, fs::perms::owner_read | fs::perms::owner_write);
}

TEST_F(ServerHistoryTest, AnUpdateGivesUpWhileAnotherProcessHoldsTheLock) {
  fs::create_directories(file_.parent_path());
  const std::string lock = file_.string() + ".lock";
  const int held = ::open(lock.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
  ASSERT_GE(held, 0);
  ASSERT_EQ(::flock(held, LOCK_EX), 0);
  const auto started = std::chrono::steady_clock::now();
  EXPECT_FALSE(Update([](ServerList& list) { AddServer(list, Server(1, kJob), 20); }));
  EXPECT_LT(std::chrono::steady_clock::now() - started, std::chrono::seconds(5));
  ::close(held);
  EXPECT_TRUE(Update([](ServerList& list) { AddServer(list, Server(1, kJob), 20); }))
      << last_error_;
}

TEST_F(ServerHistoryTest, CodesThatAreNotLinkSafeAreNotWritten) {
  PastServer server = Server(5, kJob, 1, false);
  server.join_type = "private";
  server.access_code = "a&b";
  server.link_code = "x/y";
  ASSERT_TRUE(Update([&](ServerList& list) { AddServer(list, server, 20); }))
      << last_error_;
  const std::string saved = Contents(file_);
  EXPECT_EQ(saved.find("a&b"), std::string::npos);
  EXPECT_EQ(saved.find("x/y"), std::string::npos);
}

TEST_F(ServerHistoryTest, EmptyingAMissingListWritesNoFile) {
  ASSERT_TRUE(Update([](ServerList& list) { list.clear(); })) << last_error_;
  EXPECT_FALSE(fs::exists(file_));
}

class ServerHistoryRecorderTest : public ServerHistoryTest {
 protected:
  void Begin(std::size_t keep = 20) {
    ServerHistoryRecorder::Options options;
    options.file = file_;
    options.keep = keep;
    options.hook = false;
    options.now = [] { return std::int64_t{1700000000}; };
    recorder_.emplace(std::move(options));
    recorder_->Start();
    observer_ = recorder_->observer({});
  }
  void Phase(RobloxExperiencePresencePhase phase,
             const RobloxExperienceLaunchRequest* request) {
    observer_.notify(observer_.context, phase, request);
  }
  ServerList Saved() {
    recorder_->Flush();
    return ReadServerHistory(file_);
  }

  std::optional<ServerHistoryRecorder> recorder_;
  mocktail::runtime::RobloxExperiencePresenceObserver observer_;
};

TEST_F(ServerHistoryRecorderTest, APublicJoinIsSavedWithTheServerRobloxPicked) {
  Begin();
  RobloxExperienceLaunchRequest request;
  request.place_id = 42;
  Phase(RobloxExperiencePresencePhase::kJoining, &request);
  recorder_->NoteLog(JoinLine(kJob, 42));
  const ServerList saved = Saved();
  ASSERT_EQ(saved.size(), 1u);
  EXPECT_EQ(saved[0].place_id, 42);
  EXPECT_EQ(saved[0].job_id, kJob);
  EXPECT_TRUE(saved[0].public_server);
  EXPECT_EQ(saved[0].last_played, 1700000000);
  EXPECT_TRUE(CanRejoin(saved[0]));
}

TEST_F(ServerHistoryRecorderTest, APrivateJoinKeepsTheCodeItUsed) {
  Begin();
  RobloxExperienceLaunchRequest link;
  link.place_id = 42;
  link.link_code = "0123";
  Phase(RobloxExperiencePresencePhase::kJoining, &link);
  recorder_->NoteLog(JoinLine(kJob, 42));

  RobloxExperienceLaunchRequest reserved;
  reserved.place_id = 7;
  reserved.reserved_server_access_code = "9a1f-77";
  Phase(RobloxExperiencePresencePhase::kJoining, &reserved);
  recorder_->NoteLog(JoinLine(kOtherJob, 7));

  const ServerList saved = Saved();
  ASSERT_EQ(saved.size(), 2u);
  EXPECT_EQ(RejoinLink(saved[1]),
            "roblox://experiences/start?placeId=42&linkCode=0123");
  EXPECT_FALSE(saved[1].public_server);
  EXPECT_EQ(RejoinLink(saved[0]),
            "roblox://experiences/start?placeId=7&reservedServerAccessCode=9a1f-77");
}

TEST_F(ServerHistoryRecorderTest, ATeleportKeepsNoCodesFromTheJoinBeforeIt) {
  Begin();
  RobloxExperienceLaunchRequest request;
  request.place_id = 42;
  request.access_code = "9a1f";
  Phase(RobloxExperiencePresencePhase::kJoining, &request);
  recorder_->NoteLog(JoinLine(kJob, 42));
  recorder_->NoteLog(JoinLine(kOtherJob, 42));
  const ServerList saved = Saved();
  ASSERT_EQ(saved.size(), 2u);
  EXPECT_EQ(saved[0].job_id, kOtherJob);
  EXPECT_EQ(saved[0].join_type, "teleport");
  EXPECT_EQ(saved[0].access_code, "");
  EXPECT_FALSE(CanRejoin(saved[0]));
}

TEST_F(ServerHistoryRecorderTest, LeavingDropsTheRequestsCodes) {
  Begin();
  RobloxExperienceLaunchRequest request;
  request.place_id = 42;
  request.access_code = "9a1f";
  Phase(RobloxExperiencePresencePhase::kJoining, &request);
  Phase(RobloxExperiencePresencePhase::kBrowsing, nullptr);
  recorder_->NoteLog(JoinLine(kJob, 42));
  const ServerList saved = Saved();
  ASSERT_EQ(saved.size(), 1u);
  EXPECT_EQ(saved[0].access_code, "");
}

TEST_F(ServerHistoryRecorderTest, PassesPhasesOn) {
  int seen = 0;
  mocktail::runtime::RobloxExperiencePresenceObserver next{
      &seen, [](void* context, RobloxExperiencePresencePhase,
                const RobloxExperienceLaunchRequest*) {
        ++*static_cast<int*>(context);
      }};
  ServerHistoryRecorder::Options options;
  options.file = file_;
  options.hook = false;
  ServerHistoryRecorder recorder(std::move(options));
  const auto observer = recorder.observer(next);
  observer.notify(observer.context, RobloxExperiencePresencePhase::kBrowsing,
                  nullptr);
  EXPECT_EQ(seen, 1);
}

TEST_F(ServerHistoryRecorderTest, KeepingNoneSavesNothingAndEmptiesTheList) {
  ASSERT_TRUE(Update([](ServerList& list) { AddServer(list, Server(1, kJob), 20); }))
      << last_error_;
  Begin(0);
  RobloxExperienceLaunchRequest request;
  request.place_id = 42;
  Phase(RobloxExperiencePresencePhase::kJoining, &request);
  recorder_->NoteLog(JoinLine(kOtherJob, 42));
  EXPECT_TRUE(Saved().empty());
}

}  // namespace
}  // namespace nightcap::session
