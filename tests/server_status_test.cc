#include "runtime/server_status.h"

#include <gtest/gtest.h>

#include <nlohmann/json.hpp>

namespace {

using mocktail::runtime::HttpsReply;
using nightcap::session::CheckedRejoinLink;
using nightcap::session::NeedsServerCheck;
using nightcap::session::PastServer;
using nightcap::session::PostJoin;

PastServer Public() {
  PastServer server;
  server.place_id = 42;
  server.job_id = "job-1";
  server.public_server = true;
  return server;
}

constexpr char kSame[] =
    "roblox://experiences/start?placeId=42&gameInstanceId=job-1";
constexpr char kAnother[] = "roblox://experiences/start?placeId=42";

PostJoin Answering(std::optional<HttpsReply> reply) {
  return [reply](const std::string&, const std::string&,
                 const std::vector<std::string>&,
                 const std::string&) { return reply; };
}

std::string Link(std::optional<HttpsReply> reply) {
  std::string answer;
  return CheckedRejoinLink(Public(), Answering(std::move(reply)), &answer);
}

TEST(ServerStatusTest, KeepsAServerThatCanBeJoinedOrQueuedFor) {
  EXPECT_EQ(Link(HttpsReply{200, R"({"status":2})", ""}), kSame);
  EXPECT_EQ(Link(HttpsReply{200, R"({"status":6})", ""}), kSame);
  EXPECT_EQ(Link(HttpsReply{200, R"({"status":22})", ""}), kSame);
}

TEST(ServerStatusTest, JoinsAnotherServerOnAnyOtherAnswer) {
  EXPECT_EQ(Link(HttpsReply{200, R"({"status":5})", ""}), kAnother);
  EXPECT_EQ(Link(HttpsReply{200, R"({"status":"2"})", ""}), kAnother);
  EXPECT_EQ(Link(HttpsReply{401, R"({"errors":[]})", ""}), kAnother);
  EXPECT_EQ(Link(HttpsReply{200, "[2]", ""}), kAnother);
  EXPECT_EQ(Link(HttpsReply{500, "not json", ""}), kAnother);
  EXPECT_EQ(Link(std::nullopt), kAnother);
}

TEST(ServerStatusTest, AsksAsTheClientAndRetriesOnceWithTheToken) {
  std::vector<std::string> tokens;
  std::string url;
  std::string body;
  std::vector<std::string> headers;
  const PostJoin post = [&](const std::string& to, const std::string& sent,
                            const std::vector<std::string>& with,
                            const std::string& token) {
    url = to;
    body = sent;
    headers = with;
    tokens.push_back(token);
    return std::optional<HttpsReply>(HttpsReply{403, "{}", "token"});
  };
  std::string answer;
  EXPECT_EQ(CheckedRejoinLink(Public(), post, &answer), kAnother);
  EXPECT_EQ(tokens, (std::vector<std::string>{"", "token"}));
  EXPECT_EQ(url, "https://gamejoin.roblox.com/v1/join-game-instance");
  EXPECT_EQ(nlohmann::json::parse(body),
            (nlohmann::json{{"placeId", 42},
                            {"gameId", "job-1"},
                            {"gameJoinAttemptId", "job-1"},
                            {"isTeleport", false}}));
  EXPECT_EQ(headers, (std::vector<std::string>{
                         "User-Agent: Roblox/WinInet",
                         "Origin: https://roblox.com",
                         "Referer: https://www.roblox.com/games/42/"}));
  EXPECT_EQ(answer, "HTTP 403");
}

TEST(ServerStatusTest, ChecksOnlyServersReachedByTheirJobId) {
  EXPECT_TRUE(NeedsServerCheck(Public()));
  PastServer with_link_code = Public();
  with_link_code.link_code = "code";
  PastServer with_access_code = Public();
  with_access_code.access_code = "code";
  PastServer private_server = Public();
  private_server.public_server = false;
  PastServer no_job = Public();
  no_job.job_id.clear();
  for (const PastServer& server :
       {with_link_code, with_access_code, private_server, no_job}) {
    EXPECT_FALSE(NeedsServerCheck(server));
  }
  std::string answer;
  EXPECT_EQ(CheckedRejoinLink(with_link_code, PostJoin(), &answer),
            "roblox://experiences/start?placeId=42&linkCode=code");
}

}  // namespace
