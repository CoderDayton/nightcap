#include "plugins/nightcap/config_service.h"

#include <stdlib.h>

#include <filesystem>
#include <fstream>
#include <string>

#include <gtest/gtest.h>

namespace nightcap::plugins {
namespace {

class PluginConfigTest : public ::testing::Test {
 protected:
  void SetUp() override {
    char pattern[] = "/tmp/nightcap-plugin-config-XXXXXX";
    ASSERT_NE(mkdtemp(pattern), nullptr);
    root_ = pattern;
    file_ = root_ / "config.yaml";
    std::ofstream(file_) << "version: 1\n# keep me\n";
  }

  void TearDown() override {
    std::error_code ignored;
    std::filesystem::remove_all(root_, ignored);
  }

  ServiceReply Call(const std::string& method, nlohmann::json params) {
    return ServeConfig({"tuner", "Tuner", method, std::move(params)}, file_);
  }
  ServiceReply Get(const std::string& key) {
    return Call("config.get", {{"key", key}});
  }
  ServiceReply Set(const std::string& key, const nlohmann::json& value) {
    return Call("config.set", {{"key", key}, {"value", value}});
  }
  std::string File() {
    std::ifstream in(file_);
    return std::string(std::istreambuf_iterator<char>(in), {});
  }

  std::filesystem::path root_;
  std::filesystem::path file_;
};

TEST_F(PluginConfigTest, SetsAndGetsTypedValuesAndKeepsTheRestOfTheFile) {
  EXPECT_EQ(Get("overlay.fps").result, nlohmann::json(false));

  EXPECT_EQ(Set("overlay.fps", true).error, "");
  EXPECT_EQ(Set("overlay.location_offset", 40).error, "");
  EXPECT_EQ(Set("window.title", "Mine").error, "");

  EXPECT_EQ(Get("overlay.fps").result, nlohmann::json(true));
  EXPECT_EQ(Get("overlay.location_offset").result, nlohmann::json(40));
  EXPECT_EQ(Get("window.title").result, nlohmann::json("Mine"));
  EXPECT_NE(File().find("# keep me"), std::string::npos);

  EXPECT_EQ(Set("window.title", nullptr).error, "");
  EXPECT_EQ(Get("window.title").result, nlohmann::json("Roblox"));
}

TEST_F(PluginConfigTest, ListsOnlyLiveSettings) {
  const ServiceReply all = Call("config.all", nlohmann::json::object());

  ASSERT_EQ(all.error, "");
  EXPECT_TRUE(all.result.contains("overlay.fps"));
  EXPECT_TRUE(all.result.contains("performance.memory_limit_mb"));
  EXPECT_FALSE(all.result.contains("graphics.vsync"));
  EXPECT_FALSE(all.result.contains("network.proxy_password"));
}

TEST_F(PluginConfigTest, RefusesRestartOnlyAndReadOnlySettings) {
  const std::string before = File();

  EXPECT_NE(Get("network.proxy_password").error, "");
  EXPECT_NE(Set("graphics.vsync", "off").error, "");
  EXPECT_NE(Set("performance.memory_limit_mb", 64).error, "");
  EXPECT_NE(Set("integrations.discord_rpc.application_id",
                "123456789012345678")
                .error,
            "");
  EXPECT_NE(
      Set("integrations.discord_rpc.join.public_servers_only", false).error,
      "");
  EXPECT_EQ(File(), before);
}

TEST_F(PluginConfigTest, RefusesValuesTheSettingDoesNotTake) {
  const std::string before = File();

  EXPECT_NE(Set("overlay.fps", "yes").error, "");
  EXPECT_NE(Set("overlay.position", "middle").error, "");
  EXPECT_NE(Set("overlay.location_offset", 1.5).error, "");
  EXPECT_NE(Set("overlay.location_offset", -1).error, "");
  EXPECT_NE(Set("window.title", "two\nlines").error, "");
  EXPECT_NE(Set("window.title", std::string(600, 'a')).error, "");
  EXPECT_EQ(File(), before);
}

TEST_F(PluginConfigTest, WillNotOpenJoiningToPrivateServers) {
  std::ofstream(file_) << "version: 1\nintegrations:\n  discord_rpc:\n"
                          "    join:\n      enabled: false\n"
                          "      public_servers_only: false\n";

  EXPECT_NE(Set("integrations.discord_rpc.join.enabled", true).error, "");
}

}  // namespace
}  // namespace nightcap::plugins
