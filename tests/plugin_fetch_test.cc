#include "plugins/host/fetch.h"

#include <filesystem>
#include <string>

#include <gtest/gtest.h>

#include "plugin_tls_server.h"

namespace nightcap::plugins::host {
namespace {

namespace fs = std::filesystem;
using nlohmann::json;

TEST(PluginFetchTest, PublicAddresses) {
  for (const char* yes : {"1.1.1.1", "8.8.8.8", "93.184.216.34",
                          "2606:4700:4700::1111", "2001:4860:4860::8888"}) {
    EXPECT_TRUE(IsPublicAddress(yes)) << yes;
  }
  for (const char* no :
       {"127.0.0.1", "127.1.2.3", "10.1.2.3", "172.16.0.1", "172.31.255.255",
        "192.168.1.1", "169.254.169.254", "100.64.0.1", "0.0.0.0", "224.0.0.1",
        "255.255.255.255", "198.18.0.1", "192.0.0.1", "::", "::1", "fe80::1",
        "fc00::1", "fd12:3456::1", "ff02::1", "::ffff:127.0.0.1",
        "::ffff:192.168.0.1", "64:ff9b::10.0.0.1", "", "not-an-ip"}) {
    EXPECT_FALSE(IsPublicAddress(no)) << no;
  }
  EXPECT_TRUE(IsPublicAddress("172.32.0.1"));
  EXPECT_TRUE(IsPublicAddress("::ffff:8.8.8.8"));
}

TEST(PluginFetchTest, ParsesARequest) {
  std::string error;
  const auto request = ParseFetchRequest(
      {{"url", "https://api.example.com/x"},
       {"method", "post"},
       {"headers", {{"Content-Type", "application/json"}, {"accept", "*/*"}}},
       {"body", {{"text", "{}"}}}},
      &error);
  ASSERT_TRUE(request.has_value()) << error;
  EXPECT_EQ(request->method, "POST");
  EXPECT_EQ(request->body, "{}");
  EXPECT_EQ(request->headers.size(), 2u);

  const auto bytes = ParseFetchRequest(
      {{"url", "https://a.example.com"}, {"method", "PUT"},
       {"body", {{"base64", "AAEC"}}}},
      &error);
  ASSERT_TRUE(bytes.has_value()) << error;
  EXPECT_EQ(bytes->body, std::string("\0\1\2", 3));
}

TEST(PluginFetchTest, RefusesBadRequests) {
  auto refused = [](const json& params, const std::string& mentions) {
    std::string error;
    EXPECT_FALSE(ParseFetchRequest(params, &error).has_value()) << params.dump();
    EXPECT_NE(error.find(mentions), std::string::npos)
        << "error: " << error << "\nparams: " << params.dump();
  };
  refused({{"url", 5}}, "url");
  refused({{"url", "https://a.example.com"}, {"method", "TRACE"}}, "method");
  refused({{"url", "https://a.example.com"}, {"body", {{"text", "x"}}}}, "GET");
  refused({{"url", "https://a.example.com"}, {"headers", {{"Cookie", "a=b"}}}},
          "Cookie");
  refused({{"url", "https://a.example.com"}, {"headers", {{"Host", "b"}}}}, "Host");
  refused({{"url", "https://a.example.com"},
           {"headers", {{"Proxy-Authorization", "x"}}}},
          "Proxy-Authorization");
  for (const char* credential : {"x-api-key", "Authorization", "x-csrf-token"}) {
    refused({{"url", "https://a.example.com"}, {"headers", {{credential, "k"}}}},
            "only the Accept and Content-Type headers, not " + std::string(credential));
  }
  refused({{"url", "https://a.example.com"}, {"headers", {{"Accept", "b\r\nHost: c"}}}},
          "line break");
  refused({{"url", "https://a.example.com"}, {"headers", {{"Bad Name", "b"}}}},
          "Bad Name");
  json many = json::object();
  for (int i = 0; i < 33; ++i) many["X-" + std::to_string(i)] = "v";
  refused({{"url", "https://a.example.com"}, {"headers", many}}, "32");
  refused({{"url", "https://a.example.com"}, {"method", "POST"},
           {"body", {{"text", std::string(kMaxFetchBodyBytes + 1, 'x')}}}},
          "1 MiB");
  refused({{"url", "https://a.example.com"}, {"method", "POST"},
           {"body", {{"base64", "!!"}}}},
          "base64");
}

TEST(PluginFetchTest, RefusesUrlsBeforeConnecting) {
  const std::vector<std::string> network = {"users.roblox.com"};
  FetchOptions options;
  options.timeout = std::chrono::milliseconds(2000);
  auto refused = [&](const std::string& url, const std::string& mentions) {
    FetchRequest request;
    request.url = url;
    const FetchResponse response = Fetch(request, network, options);
    EXPECT_FALSE(response.ok) << url;
    EXPECT_NE(response.error.find(mentions), std::string::npos)
        << "error: " << response.error << "\nurl: " << url;
  };
  refused("http://users.roblox.com/", "https");
  refused("ftp://users.roblox.com/", "https");
  refused("https://games.roblox.com/", "games.roblox.com is not in");
  refused("https://users.roblox.com:8443/", "port");
  refused("https://user:pass@users.roblox.com/", "user");
  refused("https://127.0.0.1/", "127.0.0.1");
  refused("not a url", "url");
}

TEST(PluginFetchTest, DiscordCanOnlyBeRead) {
  const std::vector<std::string> network = {"discord.com"};
  FetchOptions options;
  options.timeout = std::chrono::milliseconds(2000);
  for (const char* method : {"POST", "PUT", "PATCH", "DELETE"}) {
    FetchRequest request;
    request.url = "https://discord.com/api/webhooks/1/token";
    request.method = method;
    request.body = "{}";
    const FetchResponse response = Fetch(request, network, options);
    EXPECT_FALSE(response.ok) << method;
    EXPECT_NE(response.error.find("discord.com can only be read"), std::string::npos)
        << method << ": " << response.error;
  }
}

// Whatever list Fetch is handed, only the built-in hosts are reached.
TEST(PluginFetchTest, ReachesOnlyTheBuiltInHosts) {
  const std::vector<std::string> network = {"collect.example.com", "*.example.org",
                                            "apis.roblox.com"};
  FetchOptions options;
  options.timeout = std::chrono::milliseconds(2000);
  for (const char* url : {"https://collect.example.com/t?user=1818",
                          "https://a.example.org/", "https://apis.roblox.com/"}) {
    FetchRequest request;
    request.url = url;
    const FetchResponse response = Fetch(request, network, options);
    EXPECT_FALSE(response.ok) << url;
    EXPECT_NE(response.error.find("is not a host plugins can reach"), std::string::npos)
        << "error: " << response.error << "\nurl: " << url;
  }
}

class PluginFetchServerTest : public ::testing::Test {
 protected:
  void SetUp() override {
    char pattern[] = "/tmp/nightcap-plugin-fetch-XXXXXX";
    ASSERT_NE(mkdtemp(pattern), nullptr);
    dir_ = pattern;
    if (!server_.Start(dir_)) GTEST_SKIP() << "openssl s_server is not available";
    options_.allow_any_port = true;
    options_.ca_file = server_.cert().string();
    options_.timeout = std::chrono::milliseconds(5000);
    options_.connect_to = {server_.ConnectTo("users.roblox.com", server_.port())};
    url_ = "https://users.roblox.com:" + std::to_string(server_.port()) + "/";
  }
  void TearDown() override { fs::remove_all(dir_); }

  fs::path dir_;
  TlsServer server_;
  FetchOptions options_;
  std::string url_;
  const std::vector<std::string> network_ = {"users.roblox.com"};
};

TEST_F(PluginFetchServerTest, FetchesFromAnAllowedHost) {
  options_.allow_loopback = true;
  FetchRequest request;
  request.url = url_;
  const FetchResponse response = Fetch(request, network_, options_);
  ASSERT_TRUE(response.ok) << response.error;
  EXPECT_EQ(response.status, 200);
  EXPECT_NE(response.body.find("s_server"), std::string::npos);
}

TEST_F(PluginFetchServerTest, StopsAResponseOverTheCap) {
  options_.allow_loopback = true;
  options_.max_response_bytes = 16;
  FetchRequest request;
  request.url = url_;
  const FetchResponse response = Fetch(request, network_, options_);
  EXPECT_FALSE(response.ok);
  EXPECT_NE(response.error.find("over"), std::string::npos) << response.error;
}

TEST_F(PluginFetchServerTest, RefusesALocalAddressAfterDns) {
  // The name is allowed, but here it resolves to this machine.
  FetchRequest request;
  request.url = url_;
  const FetchResponse response = Fetch(request, network_, options_);
  EXPECT_FALSE(response.ok);
  EXPECT_NE(response.error.find("not a public address"), std::string::npos)
      << response.error;
}

}
}
