#include "runtime/server_status.h"

#include <chrono>
#include <iostream>

#include <nlohmann/json.hpp>

#include "runtime/roblox_presence_resolver.h"

namespace nightcap::session {
namespace {

using mocktail::runtime::HttpsReply;

constexpr char kJoinServerUrl[] =
    "https://gamejoin.roblox.com/v1/join-game-instance";

bool ServerIsUp(const PastServer& server, const PostJoin& post,
                std::string* answer) {
  const std::string body =
      nlohmann::json{{"placeId", server.place_id},
                     {"gameId", server.job_id},
                     {"gameJoinAttemptId", server.job_id},
                     {"isTeleport", false}}
          .dump();
  // The join service answers the client's user agent, from the game's page.
  const std::vector<std::string> headers = {
      "User-Agent: Roblox/WinInet", "Origin: https://roblox.com",
      "Referer: https://www.roblox.com/games/" +
          std::to_string(server.place_id) + "/"};
  std::optional<HttpsReply> reply = post(kJoinServerUrl, body, headers, "");
  if (reply && reply->status == 403 && !reply->csrf_token.empty()) {
    reply = post(kJoinServerUrl, body, headers, reply->csrf_token);
  }
  if (!reply) {
    *answer = "no answer";
    return false;
  }
  *answer = "HTTP " + std::to_string(reply->status);
  const nlohmann::json parsed =
      nlohmann::json::parse(reply->body, nullptr, false);
  if (!parsed.is_object()) return false;
  const auto status = parsed.find("status");
  if (status == parsed.end() || !status->is_number_integer()) return false;
  *answer += ", status " + status->dump();
  // 2 lets you in; 6 (full) and 22 (queued) are a running server you wait for.
  return *status == 2 || *status == 6 || *status == 22;
}

}  // namespace

bool NeedsServerCheck(const PastServer& server) {
  return server.public_server && !server.job_id.empty() &&
         server.link_code.empty() && server.access_code.empty();
}

std::string CheckedRejoinLink(PastServer server, const PostJoin& post,
                              std::string* answer) {
  if (NeedsServerCheck(server) && !ServerIsUp(server, post, answer)) {
    server.job_id.clear();
  }
  return RejoinLink(server);
}

std::string RejoinAfterCheck(const PastServer& server,
                             const std::atomic<bool>* cancel) {
  const auto started = std::chrono::steady_clock::now();
  std::string cookie = mocktail::runtime::ReadStoredRoblosecurityCookie();
  if (cookie.empty()) return RejoinLink(server);
  std::string answer;
  std::string link = CheckedRejoinLink(
      server,
      [&cookie, cancel](const std::string& url, const std::string& body,
                        const std::vector<std::string>& headers,
                        const std::string& csrf_token) {
        return mocktail::runtime::PostHttpsJson(url, body, cookie, csrf_token,
                                                headers, cancel);
      },
      &answer);
  volatile char* bytes = cookie.data();
  for (std::size_t i = 0; i < cookie.size(); ++i) bytes[i] = '\0';
  std::cerr << "  [launcher] server check: " << answer << ", "
            << (link == RejoinLink(server) ? "rejoining" : "joining another")
            << " after "
            << std::chrono::duration_cast<std::chrono::milliseconds>(
                   std::chrono::steady_clock::now() - started)
                   .count()
            << " ms\n";
  return link;
}

}  // namespace nightcap::session
