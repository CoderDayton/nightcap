#include "ui/plugins_page_model.h"
#include "ui/plugin_starter.h"

#include <minizip/zip.h>
#include <stdlib.h>

#include <fstream>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

namespace mocktail::ui {
namespace {

namespace fs = std::filesystem;
constexpr std::size_t kHugeCode = nightcap::plugins::kMaxCodeBytes + 1;
using nightcap::plugins::Capability;
using nlohmann::json;

std::string Read(const fs::path& path) {
  std::ifstream in(path, std::ios::binary);
  std::stringstream text;
  text << in.rdbuf();
  return text.str();
}

void Write(const fs::path& path, const std::string& text) {
  fs::create_directories(path.parent_path());
  std::ofstream(path, std::ios::binary) << text;
}

json Manifest(const std::string& id, json extra = json::object()) {
  json manifest = {{"id", id}, {"name", "Plugin " + id}, {"version", "1.0.0"},
                   {"author", "someone"}, {"entry", "main.js"}};
  manifest.update(extra);
  return manifest;
}

void Zip(const fs::path& path,
         const std::vector<std::pair<std::string, std::string>>& entries) {
  zipFile archive = zipOpen64(path.c_str(), APPEND_STATUS_CREATE);
  ASSERT_NE(archive, nullptr);
  for (const auto& [name, contents] : entries) {
    ASSERT_EQ(zipOpenNewFileInZip64(archive, name.c_str(), nullptr, nullptr, 0, nullptr, 0,
                                    nullptr, Z_DEFLATED, Z_DEFAULT_COMPRESSION, 0),
              ZIP_OK);
    ASSERT_EQ(zipWriteInFileInZip(archive, contents.data(),
                                  static_cast<unsigned>(contents.size())),
              ZIP_OK);
    ASSERT_EQ(zipCloseFileInZip(archive), ZIP_OK);
  }
  ASSERT_EQ(zipClose(archive, nullptr), ZIP_OK);
}

class PluginsPageModelTest : public testing::Test {
 protected:
  void SetUp() override {
    std::string pattern = (fs::temp_directory_path() / "plugins_page_XXXXXX").string();
    ASSERT_NE(mkdtemp(pattern.data()), nullptr);
    root_ = pattern;
    plugins_ = root_ / "plugins";
    storage_ = root_ / "storage";
    fs::create_directories(plugins_);
  }
  void TearDown() override {
    std::error_code error;
    fs::remove_all(root_, error);
  }

  void Install(const std::string& id, json extra = json::object()) {
    Write(plugins_ / id / "plugin.json", Manifest(id, std::move(extra)).dump());
    Write(plugins_ / id / "main.js", "// " + id + "\n");
  }
  void State(const json& plugins) {
    Write(plugins_ / "state.json", json({{"version", 1}, {"plugins", plugins}}).dump());
  }
  PluginsDocument Loaded() {
    PluginsDocument document(plugins_, storage_);
    std::string error;
    EXPECT_TRUE(document.Load(&error)) << error;
    return document;
  }

  fs::path root_;
  fs::path plugins_;
  fs::path storage_;
};

TEST_F(PluginsPageModelTest, ListsPluginsAsTheGameFindsThem) {
  Install("alpha");
  Install("beta");
  Write(plugins_ / "broken" / "plugin.json", "{ not json");
  fs::create_directories(plugins_ / "prefs");
  fs::create_directories(plugins_ / "Not_An_Id");
  fs::create_directory_symlink(plugins_ / "alpha", plugins_ / "linked");
  const PluginsDocument document = Loaded();
  std::vector<std::string> ids;
  for (const PluginEntry& entry : document.plugins()) ids.push_back(entry.id);
  EXPECT_EQ(ids, (std::vector<std::string>{"alpha", "beta", "broken"}));
  const PluginEntry* broken = document.Find("broken");
  ASSERT_NE(broken, nullptr);
  EXPECT_FALSE(broken->manifest.has_value());
  EXPECT_EQ(broken->status, PluginStatus::kFailed);
  EXPECT_FALSE(broken->error.empty());
  EXPECT_EQ(document.Find("alpha")->name(), "Plugin alpha");
  EXPECT_EQ(broken->name(), "broken");
}

TEST_F(PluginsPageModelTest, StatusComesFromTheGame) {
  Install("off");
  Install("on");
  Install("running");
  Install("failed");
  State({{"off", {{"enabled", false}}},
         {"on", {{"enabled", true}}},
         {"running", {{"enabled", true}}},
         {"failed", {{"enabled", true}}}});
  Write(plugins_ / "status.json",
        json({{"version", 1},
              {"plugins",
               {{"running", {{"state", "running"}, {"log", {"one", "two"}}}},
                {"failed", {{"state", "memory-limit"}, {"detail", "72 MiB"}}},
                {"on", {{"state", "disabled"}}}}}})
            .dump());
  const PluginsDocument document = Loaded();
  EXPECT_EQ(document.Find("off")->status, PluginStatus::kOff);
  // The game reports "disabled" until its next launch picks the switch up.
  EXPECT_EQ(document.Find("on")->status, PluginStatus::kOn);
  EXPECT_EQ(document.Find("running")->status, PluginStatus::kRunning);
  EXPECT_EQ(document.Find("running")->log, (std::vector<std::string>{"one", "two"}));
  EXPECT_EQ(document.Find("failed")->status, PluginStatus::kFailed);
  EXPECT_EQ(document.Find("failed")->status_detail, "Went over its memory limit: 72 MiB");
  EXPECT_EQ(PluginStatusLabel(PluginStatus::kNeedsApproval), "Needs approval");
}

TEST_F(PluginsPageModelTest, AnUndecidedPermissionNeedsApprovalUntilDecided) {
  Install("region", {{"capabilities", {"game.read", "net.fetch"}}});
  State({{"region", {{"enabled", true}, {"granted", {"game.read"}},
                     {"consented_version", "0.9.0"}}}});
  PluginsDocument document = Loaded();
  ASSERT_EQ(document.Find("region")->status, PluginStatus::kNeedsApproval);
  EXPECT_EQ(document.Find("region")->undecided(),
            std::vector<Capability>{Capability::kNetFetch});

  std::string error;
  ASSERT_TRUE(document.Decide("region", {Capability::kGameRead}, &error)) << error;
  const PluginEntry* region = document.Find("region");
  EXPECT_NE(region->status, PluginStatus::kNeedsApproval);
  EXPECT_TRUE(region->undecided().empty());
  EXPECT_EQ(region->state.granted, std::set<Capability>{Capability::kGameRead});
  EXPECT_EQ(region->state.consented_version, "1.0.0");
}

TEST_F(PluginsPageModelTest, SwitchesAreSavedToStateJson) {
  Install("alpha", {{"capabilities", {"panels", "data"}}});
  PluginsDocument document = Loaded();
  std::string error;
  ASSERT_TRUE(document.SetEnabled("alpha", true, &error)) << error;
  ASSERT_TRUE(document.SetHudHidden("alpha", true, &error)) << error;
  const nightcap::plugins::LoadedState saved =
      nightcap::plugins::LoadState(plugins_ / "state.json");
  ASSERT_EQ(saved.status, nightcap::plugins::StateStatus::kOk);
  const nightcap::plugins::PluginState& alpha = saved.plugins.at("alpha");
  EXPECT_TRUE(alpha.enabled);
  EXPECT_TRUE(alpha.hud_hidden);
  EXPECT_TRUE(document.Find("alpha")->state.hud_hidden);
  EXPECT_FALSE(document.SetEnabled("nobody", true, &error));
}

TEST_F(PluginsPageModelTest, AnUnreadableStateFileIsNeverOverwritten) {
  Install("alpha");
  Write(plugins_ / "state.json", "{ broken");
  PluginsDocument document(plugins_, storage_);
  std::string error;
  EXPECT_FALSE(document.Load(&error));
  EXPECT_NE(error.find("state.json"), std::string::npos) << error;
  EXPECT_FALSE(document.SetEnabled("alpha", true, &error));
  EXPECT_EQ(Read(plugins_ / "state.json"), "{ broken");
  ASSERT_TRUE(document.ResetState(&error)) << error;
  EXPECT_TRUE(document.SetEnabled("alpha", true, &error)) << error;
}

TEST_F(PluginsPageModelTest, PreferencesKeepTheirTypesAndDefaults) {
  Install("prefs-demo",
          {{"preferences",
            {{{"key", "corner"}, {"type", "choice"}, {"title", "Corner"},
              {"default", "left"},
              {"options", {{{"value", "left"}, {"label", "Left"}},
                           {{"value", "right"}, {"label", "Right"}}}}},
             {{"key", "size"}, {"type", "int"}, {"title", "Size"}, {"default", 4},
              {"minimum", 1}, {"maximum", 9}}}}});
  PluginsDocument document = Loaded();
  EXPECT_EQ(document.Preferences("prefs-demo"), json({{"corner", "left"}, {"size", 4}}));
  std::string error;
  ASSERT_TRUE(document.SetPreference("prefs-demo", "corner", "right", &error)) << error;
  EXPECT_FALSE(document.SetPreference("prefs-demo", "size", 12, &error));
  EXPECT_FALSE(document.SetPreference("prefs-demo", "nope", 1, &error));
  EXPECT_EQ(json::parse(Read(plugins_ / "prefs" / "prefs-demo.json")),
            json({{"corner", "right"}}));
  EXPECT_EQ(document.Preferences("prefs-demo"), json({{"corner", "right"}, {"size", 4}}));
}

TEST_F(PluginsPageModelTest, ListsTheFastFlagsAPluginSets) {
  Install("tuner", {{"capabilities", {"flags.write"}}});
  State({{"tuner", {{"enabled", true}, {"granted", {"flags.write"}}}}});
  Write(plugins_ / "tuner" / "flags.json",
        json({{"FIntShipped", 1}, {"FIntFrameCap", 60}}).dump());
  Write(plugins_ / "flags" / "tuner.json",
        json({{"FIntFrameCap", 144}, {"FFlagThing", true}, {"FStringName", "low"}}).dump());
  PluginsDocument document = Loaded();
  EXPECT_EQ(document.FlagsSetBy("tuner"),
            (std::vector<std::pair<std::string, std::string>>{{"FFlagThing", "true"},
                                                              {"FIntFrameCap", "144"},
                                                              {"FIntShipped", "1"},
                                                              {"FStringName", "low"}}));
  Install("quiet");
  Write(plugins_ / "flags" / "quiet.json", "[1, 2]");
  EXPECT_TRUE(document.FlagsSetBy("quiet").empty());
  std::string error;
  // Without flags.write, the game skips plugins/flags/<id>.json.
  Install("ungranted", {{"capabilities", {"flags.write"}}});
  Write(plugins_ / "flags" / "ungranted.json", json({{"FIntFrameCap", 30}}).dump());
  ASSERT_TRUE(document.Load(&error)) << error;
  EXPECT_TRUE(document.FlagsSetBy("ungranted").empty());
}

TEST_F(PluginsPageModelTest, ImportAndCreateDropAStaleStateEntry) {
  State({{"flat-zip",
          {{"enabled", true}, {"granted", {"panels"}}, {"consented_version", "0.1.0"}}},
         {"raid-timer", {{"enabled", true}}}});
  Zip(root_ / "flat.zip",
      {{"plugin.json", Manifest("flat-zip", {{"capabilities", {"game.read"}}}).dump()},
       {"main.js", "//\n"}});
  PluginsDocument document = Loaded();
  std::string error;
  const auto staged = document.Stage(root_ / "flat.zip", &error);
  ASSERT_TRUE(staged.has_value()) << error;
  ASSERT_TRUE(document.Install(*staged, &error)) << error;
  const PluginEntry* imported = document.Find("flat-zip");
  ASSERT_NE(imported, nullptr);
  EXPECT_TRUE(imported->state.enabled);
  EXPECT_EQ(imported->state.granted, std::set<Capability>{Capability::kGameRead});
  EXPECT_EQ(imported->state.consented_version, "1.0.0");
  ASSERT_TRUE(document.Create("Raid Timer", "raid-timer", &error)) << error;
  EXPECT_FALSE(document.Find("raid-timer")->state.enabled);
}

TEST_F(PluginsPageModelTest, AnUnreadablePreferencesFileIsNeverOverwritten) {
  Install("prefs-demo", {{"preferences",
                          {{{"key", "size"}, {"type", "int"}, {"title", "Size"},
                            {"default", 4}, {"minimum", 1}, {"maximum", 9}}}}});
  Write(plugins_ / "prefs" / "prefs-demo.json", "{ broken");
  PluginsDocument document = Loaded();
  std::string error;
  EXPECT_FALSE(document.SetPreference("prefs-demo", "size", 5, &error));
  EXPECT_EQ(Read(plugins_ / "prefs" / "prefs-demo.json"), "{ broken");
}

TEST_F(PluginsPageModelTest, RemoveDeletesEverythingThePluginOwns) {
  Install("gone");
  Install("kept");
  State({{"gone", {{"enabled", true}}}, {"kept", {{"enabled", true}}}});
  Write(plugins_ / "prefs" / "gone.json", "{}");
  Write(plugins_ / "data" / "gone.json", "{}");
  Write(plugins_ / "flags" / "gone.json", "{}");
  Write(storage_ / "gone" / "file.txt", "x");
  Write(plugins_ / "prefs" / "kept.json", "{}");
  PluginsDocument document = Loaded();
  EXPECT_EQ(document.RemovedFiles("gone").size(), 5u);
  std::string error;
  ASSERT_TRUE(document.Remove("gone", &error)) << error;
  EXPECT_FALSE(fs::exists(plugins_ / "gone"));
  EXPECT_FALSE(fs::exists(plugins_ / "prefs" / "gone.json"));
  EXPECT_FALSE(fs::exists(plugins_ / "data" / "gone.json"));
  EXPECT_FALSE(fs::exists(plugins_ / "flags" / "gone.json"));
  EXPECT_FALSE(fs::exists(storage_ / "gone"));
  EXPECT_TRUE(fs::exists(plugins_ / "kept" / "plugin.json"));
  EXPECT_TRUE(fs::exists(plugins_ / "prefs" / "kept.json"));
  const auto saved = nightcap::plugins::LoadState(plugins_ / "state.json");
  EXPECT_EQ(saved.plugins.count("gone"), 0u);
  EXPECT_EQ(saved.plugins.count("kept"), 1u);
  EXPECT_EQ(document.Find("gone"), nullptr);
}

TEST_F(PluginsPageModelTest, CreateWritesTheStarterSwitchedOff) {
  PluginsDocument document = Loaded();
  std::string error;
  const auto id = document.Create("Raid Timer", "raid-timer", &error);
  ASSERT_TRUE(id.has_value()) << error;
  EXPECT_EQ(*id, "raid-timer");
  const json manifest = json::parse(Read(plugins_ / "raid-timer" / "plugin.json"));
  EXPECT_EQ(manifest["id"], "raid-timer");
  EXPECT_EQ(manifest["name"], "Raid Timer");
  EXPECT_TRUE(fs::exists(plugins_ / "raid-timer" / "main.js"));
  EXPECT_TRUE(fs::exists(plugins_ / "raid-timer" / "main.ts"));
  EXPECT_TRUE(fs::exists(plugins_ / "raid-timer" / "nightcap-plugin.d.ts"));
  const PluginEntry* created = document.Find("raid-timer");
  ASSERT_NE(created, nullptr);
  ASSERT_TRUE(created->manifest.has_value()) << created->error;
  EXPECT_EQ(created->status, PluginStatus::kOff);

  EXPECT_FALSE(document.Create("Again", "raid-timer", &error));
  EXPECT_NE(error.find("already"), std::string::npos) << error;
  EXPECT_FALSE(document.Create("Bad", "Bad Id", &error));
  EXPECT_FALSE(document.Create("Reserved", "prefs", &error));
}

TEST_F(PluginsPageModelTest, ImportsAFolderOrAZipOfOne) {
  const fs::path outside = root_ / "downloads";
  Write(outside / "folder-plugin" / "plugin.json", Manifest("folder-plugin").dump());
  Write(outside / "folder-plugin" / "main.js", "//\n");
  Zip(outside / "flat.zip",
      {{"plugin.json", Manifest("flat-zip").dump()}, {"main.js", "//\n"}});
  Zip(outside / "wrapped.zip", {{"wrapped/plugin.json", Manifest("wrapped-zip").dump()},
                                {"wrapped/lib/util.js", "//\n"},
                                {"wrapped/main.js", "//\n"}});
  PluginsDocument document = Loaded();
  std::string error;
  for (const auto& [source, id] :
       std::vector<std::pair<fs::path, std::string>>{{outside / "folder-plugin", "folder-plugin"},
                                                     {outside / "flat.zip", "flat-zip"},
                                                     {outside / "wrapped.zip", "wrapped-zip"}}) {
    const auto staged = document.Stage(source, &error);
    ASSERT_TRUE(staged.has_value()) << source << ": " << error;
    EXPECT_EQ(staged->manifest.id, id);
    // Until it is installed, the game and the list can't see it.
    EXPECT_FALSE(fs::exists(plugins_ / id)) << id;
    EXPECT_EQ(document.Find(id), nullptr);
    ASSERT_TRUE(document.Install(*staged, &error)) << error;
    EXPECT_TRUE(fs::exists(plugins_ / id / "main.js")) << id;
    ASSERT_NE(document.Find(id), nullptr);
    EXPECT_TRUE(document.Find(id)->state.enabled);
    EXPECT_TRUE(document.Find(id)->undecided().empty());
  }
  EXPECT_TRUE(fs::exists(plugins_ / "wrapped-zip" / "lib" / "util.js"));
  EXPECT_FALSE(document.Stage(outside / "flat.zip", &error));
  EXPECT_NE(error.find("already"), std::string::npos) << error;
}

TEST_F(PluginsPageModelTest, ACancelledImportLeavesNothingBehind) {
  Zip(root_ / "kept-out.zip",
      {{"plugin.json", Manifest("kept-out", {{"capabilities", {"game.read"}}}).dump()},
       {"main.js", "//\n"}});
  PluginsDocument document = Loaded();
  std::string error;
  const auto staged = document.Stage(root_ / "kept-out.zip", &error);
  ASSERT_TRUE(staged.has_value()) << error;
  EXPECT_EQ(staged->manifest.capabilities, std::vector<Capability>{Capability::kGameRead});
  PluginsDocument::Discard(*staged);
  EXPECT_TRUE(fs::is_empty(plugins_));
  EXPECT_EQ(document.Find("kept-out"), nullptr);
}

TEST_F(PluginsPageModelTest, ABadZipLeavesNothingBehind) {
  Zip(root_ / "escape.zip",
      {{"plugin.json", Manifest("escape").dump()}, {"../outside.js", "//\n"}});
  Zip(root_ / "empty.zip", {{"readme.txt", "no plugin here"}});
  Zip(root_ / "lying.zip", {{"plugin.json", Manifest("Not An Id").dump()}});
  Zip(root_ / "numeric.zip", {{"plugin.json", json({{"id", 7}}).dump()}});
  PluginsDocument document = Loaded();
  std::string error;
  EXPECT_FALSE(document.Stage(root_ / "escape.zip", &error));
  EXPECT_FALSE(document.Stage(root_ / "empty.zip", &error));
  EXPECT_NE(error.find("plugin.json"), std::string::npos) << error;
  EXPECT_FALSE(document.Stage(root_ / "lying.zip", &error));
  EXPECT_FALSE(document.Stage(root_ / "numeric.zip", &error));
  EXPECT_FALSE(fs::exists(root_ / "outside.js"));
  std::vector<std::string> left;
  for (const auto& entry : fs::directory_iterator(plugins_)) {
    left.push_back(entry.path().filename().string());
  }
  EXPECT_TRUE(left.empty()) << left.front();
}

// Its folder was deleted by hand, but what it kept is still under its id.
TEST_F(PluginsPageModelTest, ANewPluginDoesNotInheritAnOldOnesData) {
  for (const fs::path& path : {plugins_ / "prefs" / "reused.json", plugins_ / "data" / "reused.json",
                               plugins_ / "flags" / "reused.json", storage_ / "reused" / "a.txt"}) {
    Write(path, "{}");
  }
  Zip(root_ / "reused.zip", {{"plugin.json", Manifest("reused").dump()}, {"main.js", "//\n"}});
  Zip(root_ / "fresh.zip", {{"plugin.json", Manifest("fresh").dump()}, {"main.js", "//\n"}});
  PluginsDocument document = Loaded();
  std::string error;
  const auto fresh = document.Stage(root_ / "fresh.zip", &error);
  ASSERT_TRUE(fresh.has_value()) << error;
  EXPECT_FALSE(fresh->leftovers);
  PluginsDocument::Discard(*fresh);

  const auto staged = document.Stage(root_ / "reused.zip", &error);
  ASSERT_TRUE(staged.has_value()) << error;
  EXPECT_TRUE(staged->leftovers);
  EXPECT_TRUE(fs::exists(plugins_ / "data" / "reused.json"));
  ASSERT_TRUE(document.Install(*staged, &error)) << error;
  EXPECT_EQ(document.RemovedFiles("reused"), std::vector<fs::path>{plugins_ / "reused"});

  Write(plugins_ / "data" / "made.json", "{}");
  Write(storage_ / "made" / "a.txt", "x");
  ASSERT_TRUE(document.Create("Made", "made", &error)) << error;
  EXPECT_EQ(document.RemovedFiles("made"), std::vector<fs::path>{plugins_ / "made"});
}

TEST_F(PluginsPageModelTest, ClearsStagingLeftByAKilledSettings) {
  Write(plugins_ / ".import-abc123" / "main.js", "//\n");
  fs::last_write_time(plugins_ / ".import-abc123",
                      fs::file_time_type::clock::now() - std::chrono::hours(25));
  // Another Settings window may have this one open in its install prompt.
  Write(plugins_ / ".import-open" / "main.js", "//\n");
  Write(plugins_ / ".keep" / "x", "x");
  Install("alpha");
  ClearStaleStaging(plugins_);
  EXPECT_FALSE(fs::exists(plugins_ / ".import-abc123"));
  EXPECT_TRUE(fs::exists(plugins_ / ".import-open" / "main.js"));
  EXPECT_TRUE(fs::exists(plugins_ / ".keep" / "x"));
  EXPECT_TRUE(fs::exists(plugins_ / "alpha" / "plugin.json"));
}

// A report written before this plugin arrived belongs to one removed earlier.
TEST_F(PluginsPageModelTest, IgnoresAGameReportOlderThanThePlugin) {
  Install("alpha");
  State({{"alpha", {{"enabled", true}}}});
  Write(plugins_ / "status.json",
        json({{"plugins", {{"alpha", {{"state", "memory-limit"}, {"log", {"old line"}}}}}}})
            .dump());
  ASSERT_EQ(Loaded().Find("alpha")->status, PluginStatus::kFailed);
  fs::last_write_time(plugins_ / "status.json",
                      fs::last_write_time(plugins_ / "alpha" / "plugin.json") -
                          std::chrono::hours(1));
  const PluginsDocument document = Loaded();
  EXPECT_EQ(document.Find("alpha")->status, PluginStatus::kOn);
  EXPECT_TRUE(document.Find("alpha")->log.empty());
}

TEST_F(PluginsPageModelTest, StageRefusesAPluginTheGameCouldNotRun) {
  Zip(root_ / "no-entry.zip", {{"plugin.json", Manifest("no-entry").dump()}});
  Zip(root_ / "huge.zip", {{"plugin.json", Manifest("huge").dump()},
                           {"main.js", std::string(kHugeCode, 'x')}});
  PluginsDocument document = Loaded();
  std::string error;
  EXPECT_FALSE(document.Stage(root_ / "no-entry.zip", &error));
  EXPECT_NE(error.find("main.js"), std::string::npos) << error;
  EXPECT_FALSE(document.Stage(root_ / "huge.zip", &error));
  EXPECT_NE(error.find("1 MiB"), std::string::npos) << error;
  EXPECT_TRUE(fs::is_empty(plugins_));
}

TEST_F(PluginsPageModelTest, StageReportsWhatTheScanFound) {
  Zip(root_ / "sneaky.zip", {{"plugin.json", Manifest("sneaky").dump()},
                             {"main.js", "const a = 1;\neval(atobish);\n"}});
  PluginsDocument document = Loaded();
  std::string error;
  const auto staged = document.Stage(root_ / "sneaky.zip", &error);
  ASSERT_TRUE(staged.has_value()) << error;
  ASSERT_EQ(staged->findings.size(), 1u);
  EXPECT_EQ(staged->findings[0].file, "main.js");
  EXPECT_EQ(staged->findings[0].line, 2u);
  PluginsDocument::Discard(*staged);
}

TEST_F(PluginsPageModelTest, StageListsTheFastFlagsItShips) {
  Zip(root_ / "flagged.zip", {{"plugin.json", Manifest("flagged").dump()},
                              {"main.js", "//\n"},
                              {"flags.json", R"({"FFlagOne":"True","FIntTwo":5})"}});
  PluginsDocument document = Loaded();
  std::string error;
  const auto staged = document.Stage(root_ / "flagged.zip", &error);
  ASSERT_TRUE(staged.has_value()) << error;
  EXPECT_EQ(staged->flags, (std::vector<std::pair<std::string, std::string>>{
                               {"FFlagOne", "True"}, {"FIntTwo", "5"}}));
  PluginsDocument::Discard(*staged);
}

TEST_F(PluginsPageModelTest, AFailedInstallLeavesNoGrantsBehind) {
  Zip(root_ / "vanished.zip",
      {{"plugin.json", Manifest("vanished", {{"capabilities", {"game.read"}}}).dump()},
       {"main.js", "//\n"}});
  PluginsDocument document = Loaded();
  std::string error;
  const auto staged = document.Stage(root_ / "vanished.zip", &error);
  ASSERT_TRUE(staged.has_value()) << error;
  PluginsDocument::Discard(*staged);
  EXPECT_FALSE(document.Install(*staged, &error));
  const auto saved = nightcap::plugins::LoadState(plugins_ / "state.json");
  EXPECT_EQ(saved.plugins.count("vanished"), 0u);
}

TEST(ScanPluginCodeTest, FlagsWhatAPayloadWouldTry) {
  const std::string blob(2100, 'A');
  for (const std::string& code : std::vector<std::string>{
           "const cp = require('child_process');",
           "import * as std from 'qjs:std';",
           "import * as os from \"os\";",
           "const m = await import('std');",
           "process.exit(1);",
           "Deno.readFile('x');",
           "new XMLHttpRequest();",
           "new WebSocket('wss://x');",
           "new SharedArrayBuffer(8);",
           "read('/etc/passwd');",
           "read('/proc/self/maps');",
           "read('~/.ssh/id_rsa');",
           "const c = '.ROBLOSECURITY';",
           "post('https://discord.com/api/webhooks/1/abc');",
           "post('https://discordapp.com/api/webhooks/1/abc');",
           "eval(code);",
           "const f = new Function('return 1');",
           "const s = atob(data);",
           "const s = String.fromCharCode(1,2) + String.fromCharCode(3) + "
           "String.fromCharCode(4) + String.fromCharCode(5) + String.fromCharCode(6);",
           "const x = \"" + blob + "\";",
           std::string(2100, ';'),
       }) {
    const auto found = ScanPluginCode({{"main.js", code}});
    EXPECT_EQ(found.size(), 1u) << code.substr(0, 80);
    if (!found.empty()) EXPECT_FALSE(found[0].what.empty());
  }
}

TEST(ScanPluginCodeTest, LeavesOrdinaryCodeAlone) {
  for (const StarterFile& file : PluginStarterFiles()) {
    if (file.name != "main.js") continue;
    EXPECT_TRUE(ScanPluginCode({{"main.js", std::string(file.contents)}}).empty());
  }
  for (const char* example : {"now-playing", "typescript-starter"}) {
    std::map<std::string, std::string> modules;
    std::string error;
    ASSERT_TRUE(nightcap::plugins::ReadModules(fs::path(NIGHTCAP_EXAMPLES_DIR) / example,
                                               &modules, &error))
        << error;
    ASSERT_FALSE(modules.empty()) << example;
    for (const CodeFinding& finding : ScanPluginCode(modules)) {
      ADD_FAILURE() << example << "/" << finding.file << ":" << finding.line << " "
                    << finding.what;
    }
  }
  for (const std::string& code : std::vector<std::string>{
           "evaluate(x); retrieval(y); myeval(z);",
           "// we process the event here",
           "data.process.next(); new FunctionThing();",
           "import { panel } from \"nightcap:plugin\";",
           "import { helper } from \"./lib/std.js\";",
           "const label = 'Show the os name';",
       }) {
    EXPECT_TRUE(ScanPluginCode({{"main.js", code}}).empty()) << code;
  }
}

TEST(SuggestPluginIdTest, TurnsANameIntoAnId) {
  EXPECT_EQ(SuggestPluginId("Raid Timer"), "raid-timer");
  EXPECT_EQ(SuggestPluginId("  Now   Playing!! "), "now-playing");
  EXPECT_EQ(SuggestPluginId("Nightcap Tools"), "my-nightcap-tools");
  EXPECT_EQ(SuggestPluginId("!!!"), "");
  EXPECT_EQ(SuggestPluginId("Data"), "my-data");
  const std::string long_id = SuggestPluginId("Nightcap " + std::string(60, 'a'));
  EXPECT_TRUE(nightcap::plugins::IsValidPluginId(long_id)) << long_id;
}

}  // namespace
}  // namespace mocktail::ui
