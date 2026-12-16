#include "runtime/roblox_share_link.h"

#include <gtest/gtest.h>

#include <string>
#include <vector>

namespace nightcap::share_links {
namespace {

using mocktail::runtime::HttpsReply;

constexpr char kResolveUrl[] = "https://apis.roblox.com/sharelinks/v1/resolve-link";

TEST(RobloxShareLinkTest, ReadsTheCodeOfAServerShareLink) {
  EXPECT_EQ(ServerShareLinkCode(
                "roblox://navigation/share_links?code=4f2a9c0d1e&type=Server"),
            "4f2a9c0d1e");
  EXPECT_EQ(ServerShareLinkCode(
                "ROBLOX://Navigation/Share_Links?type=server&code=4f2a"),
            "4f2a");
}

TEST(RobloxShareLinkTest, LeavesOtherLinksAlone) {
  for (const char* link :
       {"roblox://experiences/start?placeId=1818",
        "roblox://navigation/share_links?code=4f2a&type=ExperienceInvite",
        "roblox://navigation/share_links?type=Server",
        "roblox://navigation/share_links?code=a%26b&type=Server",
        "roblox://navigation/share_links_extra?code=4f2a&type=Server",
        "https://www.roblox.com/share?code=4f2a&type=Server"}) {
    EXPECT_FALSE(ServerShareLinkCode(link)) << link;
  }
}

TEST(RobloxShareLinkTest, ResolvesThePrivateServerTheCodeNames) {
  std::vector<std::string> sent;
  const PostSignedIn post = [&](const std::string& url, const std::string& body,
                                const std::string& csrf_token)
      -> std::optional<HttpsReply> {
    EXPECT_EQ(url, kResolveUrl);
    sent.push_back(body + " token=" + csrf_token);
    if (csrf_token.empty()) return HttpsReply{403, "", "csrf-1"};
    return HttpsReply{200,
                      R"({"privateServerInviteData":{"status":"Valid",)"
                      R"("universeId":383310974,"linkCode":"abc_123"}})",
                      ""};
  };
  const FetchJson fetch = [](const std::string& url)
      -> std::optional<nlohmann::json> {
    EXPECT_EQ(url, "https://games.roblox.com/v1/games?universeIds=383310974");
    return nlohmann::json::parse(R"({"data":[{"rootPlaceId":920587237}]})");
  };
  std::string link;
  const mocktail::Status status =
      ResolveServerShareLink("4f2a", post, fetch, &link);
  ASSERT_TRUE(status.ok()) << status.message();
  EXPECT_EQ(link, "roblox://experiences/start?placeId=920587237&linkCode=abc_123");
  ASSERT_EQ(sent.size(), 2U);
  EXPECT_EQ(sent[0], R"({"linkId":"4f2a","linkType":"Server"} token=)");
  EXPECT_EQ(sent[1], R"({"linkId":"4f2a","linkType":"Server"} token=csrf-1)");
}

TEST(RobloxShareLinkTest, SaysWhyALinkCannotBeOpened) {
  const FetchJson no_fetch = [](const std::string&)
      -> std::optional<nlohmann::json> { return std::nullopt; };
  const auto reply = [](HttpsReply answer) {
    return [answer](const std::string&, const std::string&,
                    const std::string&) -> std::optional<HttpsReply> {
      return answer;
    };
  };
  const auto error = [&](const PostSignedIn& post, const FetchJson& fetch) {
    std::string link = "unchanged";
    const mocktail::Status status =
        ResolveServerShareLink("4f2a", post, fetch, &link);
    EXPECT_EQ(link, "unchanged");
    return status.ok() ? std::string() : status.message();
  };

  EXPECT_NE(error(reply({401, "", ""}), no_fetch).find("Sign in"),
            std::string::npos);
  EXPECT_NE(error(reply({200,
                         R"({"privateServerInviteData":{"status":"Invalid",)"
                         R"("universeId":1,"linkCode":"abc"}})",
                         ""}),
                  no_fetch)
                .find("no longer valid"),
            std::string::npos);
  EXPECT_FALSE(error(reply({500, "", ""}), no_fetch).empty());
  EXPECT_FALSE(error([](const std::string&, const std::string&,
                        const std::string&) -> std::optional<HttpsReply> {
                       return std::nullopt;
                     },
                     no_fetch)
                   .empty());
  // A link code that is not link-safe would change the launch link.
  EXPECT_FALSE(error(reply({200,
                            R"({"privateServerInviteData":{"status":"Valid",)"
                            R"("universeId":1,"linkCode":"a&placeId=2"}})",
                            ""}),
                     no_fetch)
                   .empty());
  EXPECT_FALSE(error(reply({200,
                            R"({"privateServerInviteData":{"status":"Valid",)"
                            R"("universeId":1,"linkCode":"abc"}})",
                            ""}),
                     no_fetch)
                   .empty());
  EXPECT_FALSE(error(reply({200, "", ""}), no_fetch).empty());
  // Fields of another type are refused, not thrown on.
  EXPECT_FALSE(error(reply({200,
                            R"({"privateServerInviteData":{"status":"Expired",)"
                            R"("universeId":1,"linkCode":null}})",
                            ""}),
                     no_fetch)
                   .empty());
  EXPECT_FALSE(error(reply({200, R"({"privateServerInviteData":{"status":7}})", ""}),
                     no_fetch)
                   .empty());
}

}  // namespace
}  // namespace nightcap::share_links
