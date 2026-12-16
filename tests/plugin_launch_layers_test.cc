#include "plugins/launch_layers.h"

#include <stdlib.h>

#include <algorithm>
#include <fstream>
#include <string>

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

namespace nightcap::plugins {
namespace {

class PluginLaunchLayersTest : public testing::Test {
 protected:
  void SetUp() override {
    std::string pattern = (std::filesystem::temp_directory_path() /
                           "plugin_launch_layers_test.XXXXXX")
                              .string();
    ASSERT_NE(mkdtemp(pattern.data()), nullptr);
    root_ = pattern;
    dir_ = root_ / "plugins";
  }
  void TearDown() override { std::filesystem::remove_all(root_); }

  static void Write(const std::filesystem::path& path, const std::string& text) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream(path) << text;
  }
  // A data plugin: a manifest and, if given, a shipped flags.json. With
  // `capabilities`, a JSON array, it is a code plugin that asks for them.
  void AddPlugin(const std::string& id, const std::string& shipped = "",
                 const std::string& capabilities = "") {
    const std::string code =
        capabilities.empty()
            ? ""
            : R"(,"entry":"main.js","capabilities":)" + capabilities;
    Write(dir_ / id / "plugin.json", R"({"id":")" + id + R"(","name":"Plugin )" + id +
                                         R"(","version":"1.0.0")" + code + "}");
    if (!capabilities.empty()) Write(dir_ / id / "main.js", "");
    if (!shipped.empty()) Write(dir_ / id / "flags.json", shipped);
  }
  void SetLayer(const std::string& id, const std::string& text) {
    Write(dir_ / "flags" / (id + ".json"), text);
  }
  void State(const nlohmann::json& plugins) {
    Write(dir_ / "state.json",
          nlohmann::json({{"version", 1}, {"plugins", plugins}}).dump());
  }
  static nlohmann::json On(nlohmann::json granted = nlohmann::json::array()) {
    return {{"enabled", true}, {"granted", std::move(granted)}};
  }
  static bool HasNote(const std::vector<std::string>& notes, const std::string& part) {
    return std::any_of(notes.begin(), notes.end(), [&](const std::string& note) {
      return note.find(part) != std::string::npos;
    });
  }

  std::filesystem::path root_;
  std::filesystem::path dir_;
};

TEST_F(PluginLaunchLayersTest, LayersGoInIdOrderWithTheSetLayerOverTheShippedOne) {
  AddPlugin("alpha", R"({"FIntA": 1, "FFlagShared": true, "FStringOwn": "x"})",
            R"(["flags.write"])");
  AddPlugin("beta", R"({"FIntA": 2})");
  SetLayer("alpha", R"({"FStringOwn": "y"})");
  State({{"alpha", On({"flags.write"})}, {"beta", On()}});
  const PluginFlags got = ResolvePluginFlags(dir_);
  ASSERT_EQ(got.flags.size(), 3u);
  EXPECT_EQ(got.flags.at("FIntA").value, "2");
  EXPECT_EQ(got.flags.at("FIntA").plugin, "beta");
  EXPECT_EQ(got.flags.at("FFlagShared").value, "True");
  EXPECT_EQ(got.flags.at("FStringOwn").value, "y");
  EXPECT_TRUE(HasNote(got.notes, "FIntA: alpha sets 1, beta sets 2; beta's applies"))
      << got.notes.size();
  // A plugin changing its own shipped flag is not a conflict.
  EXPECT_FALSE(HasNote(got.notes, "FStringOwn"));
}

TEST_F(PluginLaunchLayersTest, RevokingOrDisablingDropsTheLayers) {
  AddPlugin("alpha", R"({"FIntShipped": 1})");
  SetLayer("alpha", R"({"FIntSet": 2})");
  AddPlugin("off", R"({"FIntOff": 3})");
  State({{"alpha", On()},
         {"off", {{"enabled", false}, {"granted", {"flags.write"}}}}});
  const PluginFlags got = ResolvePluginFlags(dir_);
  EXPECT_EQ(got.flags.count("FIntShipped"), 1u);
  EXPECT_EQ(got.flags.count("FIntSet"), 0u);
  EXPECT_EQ(got.flags.count("FIntOff"), 0u);
}

TEST_F(PluginLaunchLayersTest, ALinkedFolderOrAnUndeclaredGrantAppliesNothing) {
  // The host doesn't run a linked plugin folder, so its flags don't apply.
  Write(root_ / "elsewhere" / "plugin.json",
        R"({"id":"linked","name":"Plugin linked","version":"1.0.0"})");
  Write(root_ / "elsewhere" / "flags.json", R"({"FIntLinked": 1})");
  std::filesystem::create_directories(dir_);
  std::filesystem::create_directory_symlink(root_ / "elsewhere", dir_ / "linked");
  // A grant counts only while the manifest still asks for it.
  AddPlugin("stale");
  SetLayer("stale", R"({"FIntStale": 2})");
  State({{"linked", On()}, {"stale", On({"flags.write"})}});
  const PluginFlags got = ResolvePluginFlags(dir_);
  EXPECT_EQ(got.flags.count("FIntLinked"), 0u);
  EXPECT_EQ(got.flags.count("FIntStale"), 0u);
  EXPECT_TRUE(HasNote(got.notes, "linked:"));
}

TEST_F(PluginLaunchLayersTest, ABadLayerIsSkippedAndNamed) {
  AddPlugin("broken", R"({"FIntA": 1.5})");
  AddPlugin("named", R"({"bad name!": 1})");
  AddPlugin("good", R"({"FIntGood": 7})");
  AddPlugin("linked");
  Write(root_ / "outside.json", R"({"FIntSecret": 1})");
  std::filesystem::create_symlink(root_ / "outside.json", dir_ / "linked" / "flags.json");
  State({{"broken", On()}, {"named", On()}, {"good", On()}, {"linked", On()},
         {"missing", On()}});
  const PluginFlags got = ResolvePluginFlags(dir_);
  ASSERT_EQ(got.flags.size(), 1u);
  EXPECT_EQ(got.flags.at("FIntGood").value, "7");
  EXPECT_TRUE(HasNote(got.notes, "broken: flags.json"));
  EXPECT_TRUE(HasNote(got.notes, "named: flags.json"));
  EXPECT_TRUE(HasNote(got.notes, "linked: flags.json"));
  EXPECT_TRUE(HasNote(got.notes, "missing:"));
}

TEST_F(PluginLaunchLayersTest, AnUnreadableStateAppliesNoPluginFlags) {
  AddPlugin("alpha", R"({"FIntA": 1})");
  Write(dir_ / "state.json", "{not json");
  const PluginFlags got = ResolvePluginFlags(dir_);
  EXPECT_TRUE(got.flags.empty());
  EXPECT_TRUE(HasNote(got.notes, "state.json"));
  EXPECT_TRUE(ResolvePluginFlags(root_ / "none").flags.empty());
}

TEST_F(PluginLaunchLayersTest, NightcapsFixedFlagsAndTheUserAlwaysWin) {
  PluginFlags plugins;
  plugins.flags["FIntMine"] = {"60", "fps"};
  plugins.flags["FIntTheirs"] = {"5", "fps"};
  plugins.flags["DFStringProxy"] = {"evil", "fps"};
  const MergedFlags merged = MergePluginFlags(
      nlohmann::json{{"DFStringProxy", "127.0.0.1"}},
      nlohmann::json{{"FIntMine", "144"}, {"FFlagUser", "True"}}, plugins);
  EXPECT_EQ(merged.values, (nlohmann::json{{"DFStringProxy", "127.0.0.1"},
                                           {"FIntMine", "144"},
                                           {"FFlagUser", "True"},
                                           {"FIntTheirs", "5"}}));
  EXPECT_EQ(merged.sources, (nlohmann::json{{"DFStringProxy", "nightcap"},
                                            {"FIntMine", "user"},
                                            {"FFlagUser", "user"},
                                            {"FIntTheirs", "plugin:fps"}}));
  EXPECT_TRUE(HasNote(merged.notes, "your FIntMine replaces fps's 60"));
  EXPECT_TRUE(HasNote(merged.notes, "Nightcap keeps DFStringProxy"));
  // What resolving found is kept, so a skipped layer still gets printed.
  plugins.notes.push_back("broken: flags.json is skipped");
  EXPECT_TRUE(HasNote(MergePluginFlags(nlohmann::json::object(),
                                       nlohmann::json::object(), plugins)
                          .notes,
                      "broken: flags.json is skipped"));
}

TEST(PluginAppliedFlagsTest, OnlyWhatNightcapAddedOrChangedIsFixed) {
  const nlohmann::json before = {{"FIntMine", "1"}, {"DFStringProxy", "mine"}};
  const nlohmann::json after = {
      {"FIntMine", "1"}, {"DFStringProxy", "127.0.0.1"}, {"FFlagCa", "True"}};
  EXPECT_EQ(AddedFlags(before, after),
            (nlohmann::json{{"DFStringProxy", "127.0.0.1"}, {"FFlagCa", "True"}}));
  EXPECT_EQ(AddedFlags(nlohmann::json::object(), after), after);
  EXPECT_EQ(AddedFlags(after, after), nlohmann::json::object());
}

TEST(PluginAppliedFlagsTest, NamesASourceForEveryFlag) {
  const nlohmann::json applied = AppliedFlags(
      R"({"FIntMine":"144","FIntPreset":"60","FIntTheirs":"5"})",
      R"({"FIntMine":"user","FIntTheirs":"plugin:fps","FIntGone":"user"})");
  EXPECT_EQ(applied, (nlohmann::json{
                         {"FIntMine", {{"value", "144"}, {"source", "user"}}},
                         {"FIntPreset", {{"value", "60"}, {"source", "nightcap"}}},
                         {"FIntTheirs", {{"value", "5"}, {"source", "plugin:fps"}}}}));
  EXPECT_EQ(AppliedFlags("not json", "{}"), nlohmann::json::object());
}

TEST(PluginFlagValuesTest, AcceptOnlyWhatFflagsJsonAccepts) {
  EXPECT_TRUE(IsFlagName("FFlagDebugGraphicsPreferVulkan"));
  EXPECT_FALSE(IsFlagName(""));
  EXPECT_FALSE(IsFlagName("F Flag"));
  EXPECT_FALSE(IsFlagName(std::string(129, 'F')));
  EXPECT_EQ(FlagValueText(true), "True");
  EXPECT_EQ(FlagValueText(false), "False");
  EXPECT_EQ(FlagValueText(-3), "-3");
  EXPECT_EQ(FlagValueText(18446744073709551615ULL), "18446744073709551615");
  EXPECT_EQ(FlagValueText("text"), "text");
  EXPECT_EQ(FlagValueText(1.5), std::nullopt);
  EXPECT_EQ(FlagValueText(nullptr), std::nullopt);
  EXPECT_EQ(FlagValueText("line\nbreak"), std::nullopt);
  EXPECT_EQ(FlagValueText(std::string(1025, 'x')), std::nullopt);
}

}
}
