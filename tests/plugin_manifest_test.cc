#include "plugins/manifest.h"

#include <stdlib.h>
#include <unistd.h>

#include <fstream>
#include <string>

#include <gtest/gtest.h>

namespace nightcap::plugins {
namespace {

ManifestResult Parse(const std::string& text,
                     const std::string& folder = "server-region") {
  return ParseManifest(text, folder);
}

void ExpectRefused(const std::string& text, const std::string& mentions,
                   const std::string& folder = "server-region") {
  const ManifestResult result = Parse(text, folder);
  EXPECT_FALSE(result.manifest.has_value()) << text;
  EXPECT_NE(result.error.find(mentions), std::string::npos)
      << "error: " << result.error << "\nmanifest: " << text;
}

TEST(PluginManifestTest, AcceptsADataPlugin) {
  const ManifestResult result =
      Parse(R"({"id":"server-region","name":"Server region"})");
  ASSERT_TRUE(result.manifest.has_value()) << result.error;
  EXPECT_FALSE(result.manifest->has_code());
  EXPECT_TRUE(result.manifest->capabilities.empty());
}

TEST(PluginManifestTest, AcceptsACodePlugin) {
  const ManifestResult result = Parse(R"({
    "id": "server-region", "name": "Server region", "version": "1.2.3-beta.1",
    "author": "someone", "description": "Shows the region.",
    "entry": "src/main.js",
    "capabilities": ["panels", "game.read", "panels"],
    "requires": ["other-plugin"],
    "preferences": [], "panel": {"title": "Region", "hotkey": "F9"}
  })");
  ASSERT_TRUE(result.manifest.has_value()) << result.error;
  const Manifest& manifest = *result.manifest;
  EXPECT_TRUE(manifest.has_code());
  EXPECT_EQ(manifest.entry, "src/main.js");
  EXPECT_EQ(manifest.capabilities,
            (std::vector<Capability>{Capability::kGameRead, Capability::kPanels}));
  EXPECT_EQ(manifest.requires_plugins, std::vector<std::string>{"other-plugin"});
  ASSERT_TRUE(manifest.panel.has_value());
  EXPECT_EQ(manifest.panel->title, "Region");
}

TEST(PluginManifestTest, ReadsThePanelDeclaration) {
  const ManifestResult result = Parse(R"({
    "id": "server-region", "name": "Server region", "version": "1.0.0",
    "entry": "main.js", "capabilities": ["panels"],
    "panel": {"title": "Server tools", "hotkey": "Shift+Ctrl+F9", "keys": true,
              "dock": "right"}
  })");
  ASSERT_TRUE(result.manifest.has_value()) << result.error;
  const PanelDeclaration& panel = *result.manifest->panel;
  EXPECT_EQ(panel.title, "Server tools");
  EXPECT_EQ(panel.hotkey.function_key, 9);
  EXPECT_TRUE(panel.hotkey.ctrl);
  EXPECT_FALSE(panel.hotkey.alt);
  EXPECT_TRUE(panel.hotkey.shift);
  EXPECT_EQ(panel.hotkey.text, "Ctrl+Shift+F9");
  EXPECT_TRUE(panel.keys);
  EXPECT_EQ(panel.dock, PanelDock::kRight);

  const ManifestResult plain = Parse(R"({
    "id": "server-region", "name": "Server region", "version": "1.0.0",
    "entry": "main.js", "capabilities": ["panels"], "panel": {"hotkey": "F2"}
  })");
  ASSERT_TRUE(plain.manifest.has_value()) << plain.error;
  EXPECT_EQ(plain.manifest->panel->title, "Server region");
  EXPECT_FALSE(plain.manifest->panel->keys);
  EXPECT_EQ(plain.manifest->panel->dock, PanelDock::kCenter);
  EXPECT_FALSE(plain.manifest->panel->hotkey.ctrl);
}

TEST(PluginManifestTest, RefusesABadPanelDeclaration) {
  const std::string head = R"({"id":"server-region","name":"x","version":"1.0.0",)"
                           R"("entry":"main.js","capabilities":["panels"],"panel":)";
  ExpectRefused(head + R"({"title":"x"}})", "hotkey");
  ExpectRefused(head + R"({"hotkey":"F11"}})", "F11");
  ExpectRefused(head + R"({"hotkey":"Ctrl+F11"}})", "F11");
  ExpectRefused(head + R"({"hotkey":"F13"}})", "F1 to F12");
  ExpectRefused(head + R"({"hotkey":"Ctrl+A"}})", "F1 to F12");
  ExpectRefused(head + R"({"hotkey":"Ctrl+Ctrl+F9"}})", "hotkey");
  ExpectRefused(head + R"({"hotkey":"Meta+F9"}})", "hotkey");
  ExpectRefused(head + R"({"hotkey":9}})", "hotkey");
  ExpectRefused(head + R"({"hotkey":"F9","dock":"top"}})", "dock");
  ExpectRefused(head + R"({"hotkey":"F9","keys":"yes"}})", "keys");
  ExpectRefused(head + R"({"hotkey":"F9","title":""}})", "title");
  ExpectRefused(head + R"({"hotkey":"F9","title":"a\nb"}})", "title");
  ExpectRefused(head + R"({"hotkey":"F9","size":1}})", "\"size\"");
  ExpectRefused(R"({"id":"server-region","name":"x","version":"1.0.0",)"
                R"("entry":"main.js","panel":{"hotkey":"F9"}})",
                "panels");
  ExpectRefused(R"({"id":"server-region","name":"x","panel":{"hotkey":"F9"}})",
                "panels");
}

TEST(PluginManifestTest, KeepsUnknownKeysAsIgnored) {
  const ManifestResult result =
      Parse(R"({"id":"server-region","name":"x","homepage":"y","zz":1})");
  ASSERT_TRUE(result.manifest.has_value()) << result.error;
  EXPECT_EQ(result.manifest->ignored_keys,
            (std::vector<std::string>{"homepage", "zz"}));
}

TEST(PluginManifestTest, IdRules) {
  EXPECT_TRUE(IsValidPluginId("ab"));
  EXPECT_TRUE(IsValidPluginId("server-region-2"));
  EXPECT_FALSE(IsValidPluginId("a"));
  EXPECT_FALSE(IsValidPluginId(std::string(49, 'a')));
  EXPECT_TRUE(IsValidPluginId(std::string(48, 'a')));
  // Folders beside the plugins that hold every plugin's files.
  for (const char* shared : {"data", "flags", "prefs"}) {
    EXPECT_FALSE(IsValidPluginId(shared)) << shared;
  }
  EXPECT_TRUE(IsValidPluginId("data-sync"));
  EXPECT_FALSE(IsValidPluginId("Server"));
  EXPECT_FALSE(IsValidPluginId("a_b"));
  EXPECT_FALSE(IsValidPluginId("-ab"));
  EXPECT_FALSE(IsValidPluginId("ab-"));
  EXPECT_FALSE(IsValidPluginId("a--b"));
  EXPECT_FALSE(IsValidPluginId("nightcap"));
  EXPECT_FALSE(IsValidPluginId("nightcap-tools"));
  EXPECT_FALSE(IsValidPluginId("a/b"));
}

TEST(PluginManifestTest, RefusesAnIdThatDiffersFromTheFolder) {
  ExpectRefused(R"({"id":"other","name":"x"})", "folder");
}

TEST(PluginManifestTest, RefusesBadIdsAndNames) {
  ExpectRefused(R"({"id":"nightcap-x","name":"x"})", "\"id\"", "nightcap-x");
  ExpectRefused(R"({"id":7,"name":"x"})", "\"id\"");
  ExpectRefused(R"({"name":"x"})", "\"id\"");
  ExpectRefused(R"({"id":"server-region"})", "\"name\"");
  ExpectRefused(R"({"id":"server-region","name":""})", "\"name\"");
  ExpectRefused("{\"id\":\"server-region\",\"name\":\"a\\u0007b\"}", "\"name\"");
  ExpectRefused(R"({"id":"server-region","name":["x"]})", "\"name\"");
}

TEST(PluginManifestTest, RefusesBadEntries) {
  const std::string head = R"({"id":"server-region","name":"x","version":"1.0.0",)";
  ExpectRefused(head + R"("entry":"/abs/main.js"})", "\"entry\"");
  ExpectRefused(head + R"("entry":"../main.js"})", "\"entry\"");
  ExpectRefused(head + R"("entry":"src/../../main.js"})", "\"entry\"");
  ExpectRefused(head + R"("entry":"main.ts"})", "\"entry\"");
  ExpectRefused(head + R"("entry":""})", "\"entry\"");
  ExpectRefused(head + R"("entry":5})", "\"entry\"");
}

// The helper keys modules by their plain path, so "./" must not reach it.
TEST(PluginManifestTest, AnEntryWithDotSegmentsIsStoredPlain) {
  const std::string head = R"({"id":"server-region","name":"x","version":"1.0.0",)";
  const ManifestResult result = Parse(head + R"("entry":"./src/./main.js"})");
  ASSERT_TRUE(result.manifest.has_value()) << result.error;
  EXPECT_EQ(result.manifest->entry, "src/main.js");
}

TEST(PluginManifestTest, RefusesBadVersions) {
  const std::string head = R"({"id":"server-region","name":"x","entry":"main.js",)";
  ExpectRefused(R"({"id":"server-region","name":"x","entry":"main.js"})",
                "\"version\"");
  for (const char* version : {"1.0", "01.0.0", "1.0.0-", "v1.0.0", "1.0.0.0", "1..0"}) {
    ExpectRefused(head + "\"version\":\"" + version + "\"}", "\"version\"");
  }
}

TEST(PluginManifestTest, RefusesCapabilityProblems) {
  const std::string head =
      R"({"id":"server-region","name":"x","version":"1.0.0","entry":"main.js",)";
  ExpectRefused(head + R"("capabilities":["panels","fs.write"]})", "fs.write");
  ExpectRefused(head + R"("capabilities":"panels"})", "\"capabilities\"");
  ExpectRefused(head + R"("capabilities":[3]})", "\"capabilities\"");
  ExpectRefused(R"({"id":"server-region","name":"x","capabilities":["game.read"]})",
                "\"entry\"");
}

TEST(PluginManifestTest, NetworkListsHostsForNetFetch) {
  const ManifestResult result = Parse(R"({
    "id": "server-region", "name": "x", "version": "1.0.0", "entry": "main.js",
    "capabilities": ["net.fetch"],
    "network": ["Games.Roblox.com", "*.rbxcdn.com"]
  })");
  ASSERT_TRUE(result.manifest.has_value()) << result.error;
  EXPECT_EQ(result.manifest->network,
            (std::vector<std::string>{"games.roblox.com", "*.rbxcdn.com"}));
}

TEST(PluginManifestTest, NetworkIsLimitedToTheBuiltInHosts) {
  const std::string head =
      R"({"id":"server-region","name":"x","version":"1.0.0","entry":"main.js",)"
      R"("capabilities":["account.read","net.fetch","events.publish"],)";
  const ManifestResult ok = Parse(
      head + R"("network":["friends.roblox.com","*.rbxcdn.com","tr.rbxcdn.com"]})");
  ASSERT_TRUE(ok.manifest.has_value()) << ok.error;
  for (const char* outside :
       {"example.com", "api.example.com", "*.roblox.com", "roblox.com",
        "apis.roblox.com", "www.roblox.com", "friends.roblox.com.evil.com",
        "evilroblox.com", "rbxcdn.com", "rbxcdn.com.example.net",
        "notrbxcdn.com", "*.discord.com", "discord.com.evil.com"}) {
    ExpectRefused(head + R"("network":["friends.roblox.com",")" + outside +
                      "\"]}",
                  "can't reach");
  }
  EXPECT_TRUE(IsAllowedHost("t3.rbxcdn.com"));
  EXPECT_TRUE(IsAllowedHost("discord.com"));
  EXPECT_TRUE(Parse(head + R"("network":["discord.com"]})").manifest.has_value());
  EXPECT_FALSE(IsAllowedHost("*.example.com"));
}

TEST(PluginManifestTest, RefusesNetworkProblems) {
  const std::string head =
      R"({"id":"server-region","name":"x","version":"1.0.0","entry":"main.js",)";
  ExpectRefused(head + R"("capabilities":["net.fetch"]})", "\"network\"");
  ExpectRefused(head + R"("network":["games.roblox.com"]})", "net.fetch");
  for (const char* bad :
       {"localhost", "a.localhost", "printer.local", "intranet", "127.0.0.1",
        "10.0.0.1", "[::1]", "::1", "example.com:8080", "example.com/api",
        "https://example.com", "*", "*.com", "a.*.example.com", "example.com.",
        "", "exa mple.com", "-a.example.com", "a..example.com"}) {
    ExpectRefused(head + R"("capabilities":["net.fetch"],"network":[")" + bad +
                      "\"]}",
                  "\"network\"");
  }
  std::string many = "[";
  for (int i = 0; i < 33; ++i) {
    many += (i ? ",\"" : "\"") + std::string("h") + std::to_string(i) + ".example.com\"";
  }
  ExpectRefused(head + R"("capabilities":["net.fetch"],"network":)" + many + "]}",
                "32");
}

TEST(PluginManifestTest, NetworkMatching) {
  const std::vector<std::string> network = {"api.example.com", "*.example.org"};
  EXPECT_TRUE(NetworkAllows(network, "api.example.com"));
  EXPECT_TRUE(NetworkAllows(network, "API.EXAMPLE.COM"));
  EXPECT_FALSE(NetworkAllows(network, "example.com"));
  EXPECT_FALSE(NetworkAllows(network, "x.api.example.com"));
  EXPECT_TRUE(NetworkAllows(network, "a.example.org"));
  EXPECT_TRUE(NetworkAllows(network, "a.b.example.org"));
  EXPECT_FALSE(NetworkAllows(network, "example.org"));
  EXPECT_FALSE(NetworkAllows(network, "evil-example.org"));
  EXPECT_FALSE(NetworkAllows(network, "example.org.evil.com"));
  EXPECT_FALSE(NetworkAllows(network, ""));
  EXPECT_FALSE(NetworkAllows({}, "api.example.com"));
}

TEST(PluginManifestTest, StartOrderPutsRequiredPluginsFirst) {
  EXPECT_EQ(StartOrder({{"a", {"c"}}, {"b", {}}, {"c", {"b"}}}),
            (std::vector<std::string>{"b", "c", "a"}));
  // A missing plugin is skipped, and a cycle still starts everyone once.
  EXPECT_EQ(StartOrder({{"a", {"gone"}}, {"x", {"y"}}, {"y", {"x"}}}),
            (std::vector<std::string>{"a", "y", "x"}));
}

TEST(PluginManifestTest, RefusesBadRequires) {
  const std::string head = R"({"id":"server-region","name":"x",)";
  ExpectRefused(head + R"("requires":["server-region"]})", "\"requires\"");
  ExpectRefused(head + R"("requires":["Bad Id"]})", "\"requires\"");
  ExpectRefused(head + R"("requires":"other"})", "\"requires\"");
}

TEST(PluginManifestTest, RefusesNonObjectsAndBadJson) {
  ExpectRefused("[]", "object");
  ExpectRefused("{", "JSON");
  ExpectRefused("", "JSON");
  ExpectRefused(R"({"id":"server-region","name":"x","preferences":{}})",
                "\"preferences\"");
  ExpectRefused(R"({"id":"server-region","name":"x","panel":[]})", "\"panel\"");
  ExpectRefused(std::string(kMaxManifestBytes + 1, ' '), "bytes");
}

class PluginManifestFolderTest : public testing::Test {
 protected:
  void SetUp() override {
    std::string pattern = (std::filesystem::temp_directory_path() /
                           "plugin_manifest_test.XXXXXX")
                              .string();
    ASSERT_NE(mkdtemp(pattern.data()), nullptr);
    root_ = pattern;
    folder_ = root_ / "server-region";
    std::filesystem::create_directories(folder_);
  }
  void TearDown() override { std::filesystem::remove_all(root_); }

  void Write(const std::filesystem::path& path, const std::string& text) {
    std::ofstream(path) << text;
  }

  std::filesystem::path root_;
  std::filesystem::path folder_;
};

constexpr const char* kCodeManifest =
    R"({"id":"server-region","name":"x","version":"1.0.0","entry":"main.js"})";

TEST_F(PluginManifestFolderTest, LoadsAPluginFolder) {
  Write(folder_ / "plugin.json", kCodeManifest);
  Write(folder_ / "main.js", "");
  const ManifestResult result = LoadManifest(folder_);
  ASSERT_TRUE(result.manifest.has_value()) << result.error;
  EXPECT_EQ(result.manifest->id, "server-region");
}

TEST_F(PluginManifestFolderTest, RefusesAMissingEntry) {
  Write(folder_ / "plugin.json", kCodeManifest);
  const ManifestResult result = LoadManifest(folder_);
  EXPECT_FALSE(result.manifest.has_value());
  EXPECT_NE(result.error.find("\"entry\""), std::string::npos) << result.error;
}

TEST_F(PluginManifestFolderTest, RefusesAnEntryLinkThatLeavesTheFolder) {
  Write(folder_ / "plugin.json", kCodeManifest);
  Write(root_ / "outside.js", "");
  std::filesystem::create_symlink(root_ / "outside.js", folder_ / "main.js");
  const ManifestResult result = LoadManifest(folder_);
  EXPECT_FALSE(result.manifest.has_value());
  EXPECT_NE(result.error.find("\"entry\""), std::string::npos) << result.error;
}

TEST_F(PluginManifestFolderTest, RefusesAnEntryThatIsADirectory) {
  Write(folder_ / "plugin.json", kCodeManifest);
  std::filesystem::create_directories(folder_ / "main.js");
  EXPECT_FALSE(LoadManifest(folder_).manifest.has_value());
}

TEST_F(PluginManifestFolderTest, RefusesALinkedManifest) {
  Write(root_ / "real.json", kCodeManifest);
  Write(folder_ / "main.js", "");
  std::filesystem::create_symlink(root_ / "real.json", folder_ / "plugin.json");
  const ManifestResult result = LoadManifest(folder_);
  EXPECT_FALSE(result.manifest.has_value());
  EXPECT_NE(result.error.find("plugin.json"), std::string::npos) << result.error;
}

TEST_F(PluginManifestFolderTest, RefusesAFolderWithoutAManifest) {
  const ManifestResult result = LoadManifest(folder_);
  EXPECT_FALSE(result.manifest.has_value());
  EXPECT_NE(result.error.find("plugin.json"), std::string::npos) << result.error;
}

}  // namespace
}  // namespace nightcap::plugins
