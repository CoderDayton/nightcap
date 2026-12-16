#include "runtime/roblox_share_link.h"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <utility>

#include "runtime/roblox_presence_resolver.h"

namespace nightcap::share_links {
namespace {

using mocktail::Status;
using mocktail::StatusCode;
using mocktail::runtime::HttpsReply;

constexpr std::string_view kSharePath = "roblox://navigation/share_links?";
constexpr char kResolveUrl[] = "https://apis.roblox.com/sharelinks/v1/resolve-link";
constexpr char kUnreadable[] = "Roblox's answer for the share link wasn't understood.";

std::string Lower(std::string_view text) {
  std::string lowered(text);
  for (char& c : lowered) {
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  }
  return lowered;
}

bool LinkSafe(std::string_view code) {
  return !code.empty() && code.size() <= 128 &&
         std::all_of(code.begin(), code.end(), [](unsigned char c) {
           return std::isalnum(c) != 0 || c == '-' || c == '_';
         });
}

std::optional<std::string_view> Parameter(std::string_view query,
                                          std::string_view name) {
  while (!query.empty()) {
    const std::size_t end = query.find('&');
    const std::string_view pair = query.substr(0, end);
    const std::size_t equals = pair.find('=');
    if (equals != std::string_view::npos && Lower(pair.substr(0, equals)) == name) {
      return pair.substr(equals + 1);
    }
    query.remove_prefix(end == std::string_view::npos ? query.size() : end + 1);
  }
  return std::nullopt;
}

// Empty when `key` is missing or not a string; json::value would throw.
std::string StringField(const nlohmann::json& object, const char* key) {
  const auto found = object.find(key);
  return found != object.end() && found->is_string() ? found->get<std::string>()
                                                     : std::string();
}

Status Fail(std::string message) {
  return Status::Error(StatusCode::kUnavailable, std::move(message));
}

}  // namespace

std::optional<std::string> ServerShareLinkCode(std::string_view uri) {
  if (uri.size() <= kSharePath.size() ||
      Lower(uri.substr(0, kSharePath.size())) != kSharePath) {
    return std::nullopt;
  }
  const std::string_view query = uri.substr(kSharePath.size());
  const std::string_view code = Parameter(query, "code").value_or("");
  if (Lower(Parameter(query, "type").value_or("")) != "server" || !LinkSafe(code)) {
    return std::nullopt;
  }
  return std::string(code);
}

Status ResolveServerShareLink(std::string_view code, const PostSignedIn& post,
                              const FetchJson& fetch, std::string* link) {
  const std::string body =
      nlohmann::json{{"linkId", std::string(code)}, {"linkType", "Server"}}.dump();
  std::optional<HttpsReply> reply = post(kResolveUrl, body, "");
  // Roblox answers a POST without a CSRF token with 403 and the token to use.
  if (reply && reply->status == 403 && !reply->csrf_token.empty()) {
    reply = post(kResolveUrl, body, reply->csrf_token);
  }
  if (!reply) return Fail("Nightcap couldn't reach Roblox to open the share link.");
  if (reply->status == 401) {
    return Fail("Sign in to Roblox in Nightcap to join from a share link.");
  }
  if (reply->status != 200) {
    return Fail("Roblox didn't open the share link (HTTP " +
                std::to_string(reply->status) + ").");
  }

  const nlohmann::json answer = nlohmann::json::parse(reply->body, nullptr, false);
  const nlohmann::json invite =
      answer.is_object() ? answer.value("privateServerInviteData", nlohmann::json())
                         : nlohmann::json();
  if (!invite.is_object()) return Fail(kUnreadable);
  const std::string status = StringField(invite, "status");
  if (status != "Valid" && status != "Expired") {
    return Fail("That private server link is no longer valid.");
  }
  const nlohmann::json universe = invite.value("universeId", nlohmann::json());
  const std::string link_code = StringField(invite, "linkCode");
  if (!universe.is_number_integer() || universe.get<std::int64_t>() <= 0 ||
      !LinkSafe(link_code)) {
    return Fail(kUnreadable);
  }

  const std::optional<nlohmann::json> games = fetch(
      "https://games.roblox.com/v1/games?universeIds=" +
      std::to_string(universe.get<std::int64_t>()));
  const nlohmann::json listed =
      games && games->is_object() ? games->value("data", nlohmann::json())
                                  : nlohmann::json();
  const nlohmann::json place =
      listed.is_array() && !listed.empty() && listed[0].is_object()
          ? listed[0].value("rootPlaceId", nlohmann::json())
          : nlohmann::json();
  if (!place.is_number_integer() || place.get<std::int64_t>() <= 0) {
    return Fail("Roblox didn't say which game the private server is in.");
  }
  *link = "roblox://experiences/start?placeId=" +
          std::to_string(place.get<std::int64_t>()) + "&linkCode=" + link_code;
  return Status::Ok();
}

Status ResolveServerShareLink(std::string_view code, std::string* link) {
  std::string cookie = mocktail::runtime::ReadStoredRoblosecurityCookie();
  if (cookie.empty()) {
    return Fail("Sign in to Roblox in Nightcap to join from a share link.");
  }
  const Status status = ResolveServerShareLink(
      code,
      [&cookie](const std::string& url, const std::string& body,
                const std::string& csrf_token) {
        return mocktail::runtime::PostHttpsJson(url, body, cookie, csrf_token);
      },
      [](const std::string& url) { return mocktail::runtime::GetHttpsJson(url); },
      link);
  volatile char* bytes = cookie.data();
  for (std::size_t i = 0; i < cookie.size(); ++i) bytes[i] = '\0';
  return status;
}

}  // namespace nightcap::share_links
