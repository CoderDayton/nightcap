#include "ui/launcher_model.h"

#include <gtest/gtest.h>
#include <stdlib.h>
#include <time.h>

#include <filesystem>
#include <string>
#include <vector>

namespace nightcap::ui {

using namespace mocktail::ui;
namespace {

using nightcap::session::PastServer;

std::vector<std::string> Keys(const std::vector<const Setting*>& settings) {
  std::vector<std::string> keys;
  for (const Setting* setting : settings) keys.emplace_back(setting->key);
  return keys;
}

// Local noon on 2026-12-10, so day labels don't depend on the machine's zone.
std::time_t Noon() {
  std::tm day{};
  day.tm_year = 2026 - 1900;
  day.tm_mon = 11;
  day.tm_mday = 10;
  day.tm_hour = 12;
  day.tm_isdst = -1;
  return std::mktime(&day);
}

PastServer Played(std::int64_t place, std::time_t when, std::string join = "") {
  PastServer server;
  server.place_id = place;
  server.job_id = "6f1d6a0e-5c1b-4d0e-9a51-1b2c3d4e5f60";
  server.public_server = join.empty();
  server.join_type = join;
  if (join == "private") server.link_code = "abc";
  if (join == "reserved") server.access_code = "def";
  server.last_played = when;
  return server;
}

TEST(LauncherModelTest, DefaultsToFourUsefulSettings) {
  EXPECT_EQ(Keys(ChosenQuickSettings("")),
            (std::vector<std::string>{"graphics.frame_rate_limit",
                                      "overlay.fps",
                                      "integrations.discord_rpc.enabled",
                                      "input.raw_mouse"}));
}

TEST(LauncherModelTest, DropsTheRetiredFleasionTile) {
  EXPECT_EQ(Keys(ChosenQuickSettings("overlay.fps,integrations.fleasion.enabled")),
            (std::vector<std::string>{"overlay.fps"}));
}

TEST(LauncherModelTest, KeepsTheSavedOrderAndDropsWhatItCannotShow) {
  EXPECT_EQ(Keys(ChosenQuickSettings(
                "overlay.ping,nope,overlay.ping,window.width,overlay.fps")),
            (std::vector<std::string>{"overlay.ping", "overlay.fps"}));
}

TEST(LauncherModelTest, ShowsAtMostFour) {
  EXPECT_EQ(ChosenQuickSettings("overlay.fps,overlay.ping,"
                                "input.raw_mouse,"
                                "integrations.discord_rpc.enabled,"
                                "graphics.frame_rate_limit")
                .size(),
            kQuickSettingsMax);
}

TEST(LauncherModelTest, TheVariableOverridesTheSavedChoiceForOneRun) {
  EXPECT_EQ(std::string(kQuickSettingsVariable), "NIGHTCAP_QUICK_SETTINGS");
  EXPECT_EQ(QuickSettingsInUse("overlay.fps", nullptr), "overlay.fps");
  EXPECT_EQ(QuickSettingsInUse("overlay.fps", "overlay.ping"), "overlay.ping");
  // Set but empty means the defaults, as for an unset key.
  EXPECT_EQ(QuickSettingsInUse("overlay.fps", ""), "");
}

TEST(LauncherModelTest, HomeBackgroundDefaultsToTheNightcapScene) {
  EXPECT_EQ(HomeBackgroundInUse("", nullptr, "", nullptr).kind,
            HomeBackground::kNightcap);
  EXPECT_EQ(HomeBackgroundInUse("nightcap", nullptr, "", nullptr).kind,
            HomeBackground::kNightcap);
  // A value from a newer release shows the scene rather than nothing.
  EXPECT_EQ(HomeBackgroundInUse("aurora", nullptr, "", nullptr).kind,
            HomeBackground::kNightcap);
  EXPECT_EQ(HomeBackgroundInUse("off", nullptr, "", nullptr).kind,
            HomeBackground::kOff);
}

TEST(LauncherModelTest, CustomHomeBackgroundNeedsAnAbsolutePicture) {
  const HomeBackgroundChoice custom =
      HomeBackgroundInUse("custom", nullptr, "/home/a/dusk.jpg", nullptr);
  EXPECT_EQ(custom.kind, HomeBackground::kCustom);
  EXPECT_EQ(custom.image, "/home/a/dusk.jpg");
  EXPECT_EQ(HomeBackgroundInUse("custom", nullptr, "", nullptr).kind,
            HomeBackground::kOff);
  EXPECT_EQ(HomeBackgroundInUse("custom", nullptr, "dusk.jpg", nullptr).kind,
            HomeBackground::kOff);
  // The picture is kept but unused while another background is chosen.
  EXPECT_EQ(HomeBackgroundInUse("off", nullptr, "/home/a/dusk.jpg", nullptr).image,
            "");
}

TEST(LauncherModelTest, HomeBackgroundVariablesOverrideForOneRun) {
  EXPECT_EQ(std::string(kHomeBackgroundVariable), "NIGHTCAP_HOME_BACKGROUND");
  EXPECT_EQ(std::string(kHomeBackgroundImageVariable),
            "NIGHTCAP_HOME_BACKGROUND_IMAGE");
  EXPECT_EQ(HomeBackgroundInUse("nightcap", "off", "", nullptr).kind,
            HomeBackground::kOff);
  const HomeBackgroundChoice custom =
      HomeBackgroundInUse("custom", nullptr, "/a.png", "/b.png");
  EXPECT_EQ(custom.image, "/b.png");
}

TEST(LauncherModelTest, WindowOpacityIsAPercentFromFiftyToAHundred) {
  EXPECT_EQ(std::string(kWindowOpacityVariable), "NIGHTCAP_WINDOW_OPACITY");
  EXPECT_EQ(WindowOpacityInUse("", nullptr), 100);
  EXPECT_EQ(WindowOpacityInUse("80", nullptr), 80);
  EXPECT_EQ(WindowOpacityInUse("80", "60"), 60);
  // Anything out of range or not a number keeps the window solid.
  EXPECT_EQ(WindowOpacityInUse("20", nullptr), 100);
  EXPECT_EQ(WindowOpacityInUse("101", nullptr), 100);
  EXPECT_EQ(WindowOpacityInUse("80%", nullptr), 100);
}

TEST(LauncherModelTest, StaysOpenAfterPlayUnlessToldOtherwise) {
  EXPECT_EQ(AfterPlayInUse("", nullptr), AfterPlay::kKeep);
  EXPECT_EQ(AfterPlayInUse("minimize", nullptr), AfterPlay::kMinimize);
  EXPECT_EQ(AfterPlayInUse("minimize", "close"), AfterPlay::kClose);
  EXPECT_EQ(AfterPlayInUse("close", "nope"), AfterPlay::kKeep);
  EXPECT_TRUE(ReopensAfterGame(AfterPlay::kClose, "true", nullptr));
  EXPECT_FALSE(ReopensAfterGame(AfterPlay::kClose, "", nullptr));
  EXPECT_FALSE(ReopensAfterGame(AfterPlay::kClose, "true", "false"));
  EXPECT_FALSE(ReopensAfterGame(AfterPlay::kKeep, "true", nullptr));
}

class GameWatchTest : public testing::Test {
 protected:
  using Event = GameWatch::Event;
  Event At(int seconds, bool held, std::string_view state) {
    return watch_.Update(held, state, start_ + std::chrono::seconds(seconds));
  }
  GameWatch watch_;
  GameWatch::Time start_ = GameWatch::Time() + std::chrono::hours(1);
};

TEST_F(GameWatchTest, StartingLastsUntilTheWindowShows) {
  watch_.Launched(start_);
  EXPECT_EQ(At(0, false, "closed"), Event::kNone);
  EXPECT_TRUE(watch_.starting());
  // A first start downloads Roblox before its window shows.
  EXPECT_EQ(At(300, true, ""), Event::kNone);
  EXPECT_TRUE(watch_.starting());
  EXPECT_EQ(At(301, true, "shown"), Event::kShown);
  EXPECT_FALSE(watch_.starting());
  EXPECT_EQ(At(302, true, "shown"), Event::kNone);
}

TEST_F(GameWatchTest, TellsAQuitFromACrash) {
  EXPECT_EQ(At(0, true, "shown"), Event::kNone);
  EXPECT_EQ(At(1, false, "closed"), Event::kNone);
  EXPECT_TRUE(watch_.running());
  EXPECT_EQ(At(2, false, "closed"), Event::kClosed);
  EXPECT_FALSE(watch_.running());
  EXPECT_EQ(At(3, false, "closed"), Event::kNone);

  EXPECT_EQ(At(4, true, "shown"), Event::kNone);
  EXPECT_EQ(At(6, false, "shown"), Event::kCrashed);
}

TEST_F(GameWatchTest, ARestartIsNotAnEnd) {
  EXPECT_EQ(At(0, true, "shown"), Event::kNone);
  EXPECT_EQ(At(1, false, "closed"), Event::kNone);
  EXPECT_EQ(At(2, true, ""), Event::kNone);
  EXPECT_EQ(At(3, true, "shown"), Event::kNone);
  EXPECT_TRUE(watch_.running());
}

TEST_F(GameWatchTest, ARestartMayTakeAsLongAsAStart) {
  EXPECT_EQ(At(0, true, "shown"), Event::kNone);
  EXPECT_EQ(At(20, false, "restarting"), Event::kNone);
  EXPECT_TRUE(watch_.running());
  EXPECT_EQ(At(21, true, ""), Event::kNone);
  EXPECT_EQ(At(51, false, "restarting"), Event::kNotStarted);
  EXPECT_FALSE(watch_.running());
}

TEST_F(GameWatchTest, AStartThatRefusedItsLinkIsNotAFailure) {
  watch_.Launched(start_);
  EXPECT_EQ(At(1, true, "closed"), Event::kNone);
  EXPECT_TRUE(watch_.starting());
  EXPECT_EQ(At(3, false, "closed"), Event::kClosed);
  EXPECT_FALSE(watch_.starting());
}

TEST_F(GameWatchTest, AStartThatNeverShowsFailed) {
  watch_.Launched(start_);
  EXPECT_EQ(At(29, false, ""), Event::kNone);
  EXPECT_EQ(At(30, false, ""), Event::kNotStarted);
  EXPECT_FALSE(watch_.starting());

  watch_.Launched(start_ + std::chrono::seconds(40));
  EXPECT_EQ(At(41, true, ""), Event::kNone);
  EXPECT_EQ(At(43, false, ""), Event::kNotStarted);
  EXPECT_FALSE(watch_.starting());
}

TEST(LauncherModelTest, NothingValidFallsBackToTheDefaults) {
  EXPECT_EQ(ChosenQuickSettings("nope,window.width").size(), 4u);
}

TEST(LauncherModelTest, OffersOnlySwitchesAndChoices) {
  const std::vector<QuickSettingCandidate> candidates = QuickSettingCandidates();
  ASSERT_FALSE(candidates.empty());
  for (const QuickSettingCandidate& candidate : candidates) {
    const SettingKind kind = candidate.setting->kind;
    EXPECT_TRUE(kind == SettingKind::kToggle || kind == SettingKind::kChoice ||
                kind == SettingKind::kFrameRate)
        << candidate.setting->key;
    // A tile has no room for the question these ask before turning off.
    EXPECT_TRUE(candidate.setting->confirm_off_body.empty())
        << candidate.setting->key;
    EXPECT_FALSE(candidate.page_title.empty());
    // Home could not turn these back off.
    EXPECT_NE(candidate.setting->key, "runtime.headless");
    EXPECT_NE(candidate.setting->key, "launcher.open_game_directly");
  }
  for (const Setting* chosen : ChosenQuickSettings("")) {
    bool offered = false;
    for (const QuickSettingCandidate& candidate : candidates) {
      offered = offered || candidate.setting == chosen;
    }
    EXPECT_TRUE(offered) << chosen->key;
  }
}

TEST(LauncherModelTest, GivesEachSettingItsGroupForContext) {
  for (const QuickSettingCandidate& candidate : QuickSettingCandidates()) {
    if (candidate.setting->key == "overlay.fps") {
      EXPECT_EQ(candidate.context, "Performance overlay");
    }
    EXPECT_FALSE(candidate.context.empty()) << candidate.setting->key;
  }
  EXPECT_EQ(QuickSettingContext("overlay.fps"), "Performance overlay");
  EXPECT_EQ(QuickSettingContext("nope"), "");
}

TEST(LauncherModelTest, FormatsWhatItParses) {
  const std::string saved = FormatQuickSettings(ChosenQuickSettings(""));
  EXPECT_EQ(saved,
            "graphics.frame_rate_limit,overlay.fps,"
            "integrations.discord_rpc.enabled,input.raw_mouse");
  EXPECT_EQ(Keys(ChosenQuickSettings(saved)),
            Keys(ChosenQuickSettings("")));
}

TEST(LauncherModelTest, GroupsRejoinableServersByDayWithoutTeleports) {
  const std::time_t now = Noon();
  const std::vector<PastServer> servers = {
      Played(1, now - 600), Played(2, now - 3600, "teleport"),
      Played(3, now - 7200, "private"), Played(4, now - 86400, "reserved"),
      Played(5, now - 3 * 86400)};
  const std::vector<ServerDay> days = GroupServersByDay(servers, now);
  ASSERT_EQ(days.size(), 3u);
  EXPECT_EQ(days[0].label, "Today");
  ASSERT_EQ(days[0].servers.size(), 2u);
  EXPECT_EQ(days[0].servers[0].place_id, 1);
  EXPECT_EQ(days[0].servers[1].place_id, 3);
  EXPECT_EQ(days[1].label, "Yesterday");
  EXPECT_EQ(days[2].label, "Monday");
}

TEST(LauncherModelTest, RecentServersSkipTeleportsAndRepeats) {
  const std::time_t now = Noon();
  PastServer again = Played(1, now - 900);
  again.job_id = "0a1b2c3d-4e5f-4a6b-8c7d-9e0f1a2b3c4d";
  const std::vector<PastServer> recent = RecentServers(
      {Played(1, now - 60), Played(2, now - 120, "teleport"), again,
       Played(3, now - 300), Played(4, now - 400), Played(5, now - 500)},
      4);
  ASSERT_EQ(recent.size(), 4u);
  EXPECT_EQ(recent[0].place_id, 1);
  EXPECT_EQ(recent[1].place_id, 3);
  EXPECT_EQ(recent[3].place_id, 5);
}

TEST(LauncherModelTest, TheLastServersLinkIsNeverAnOlderServers) {
  const std::time_t now = Noon();
  EXPECT_EQ(NewestInviteLink({}), "");
  EXPECT_EQ(NewestInviteLink({Played(1, now - 300), Played(2, now - 60)}),
            nightcap::session::InviteLink(Played(2, now - 60)));
  EXPECT_NE(NewestInviteLink({Played(2, now - 60)}), "");
  EXPECT_EQ(NewestInviteLink({Played(2, now - 60, "teleport"), Played(1, now - 300)}), "");
}

TEST(LauncherModelTest, NamesAndLabels) {
  const std::time_t now = Noon();
  PastServer named = Played(920587237, now - 120);
  EXPECT_EQ(ServerName(named), "Place 920587237");
  named.place_name = "Tower Climb";
  EXPECT_EQ(ServerName(named), "Tower Climb");
  EXPECT_EQ(ServerKind(named), "Public");
  EXPECT_EQ(ServerKind(Played(1, now, "private")), "Private");
  EXPECT_EQ(ServerKind(Played(1, now, "reserved")), "Reserved");
  EXPECT_EQ(PlayedAgo(now - 30, now), "Just now");
  EXPECT_EQ(PlayedAgo(now - 120, now), "2 minutes ago");
  EXPECT_EQ(PlayedAgo(now - 3600, now), "1 hour ago");
  EXPECT_EQ(PlayedAgo(now - 86400, now), "Yesterday");
  EXPECT_EQ(PlayedAgo(now - 3 * 86400, now), "Monday");
  EXPECT_EQ(PlayedAgo(now - 30 * 86400, now), "Nov 10");
  EXPECT_EQ(PlayedAgo(now - 366 * 86400, now), "Dec 9, 2025");
}

UpdateStripFacts Behind() {
  UpdateStripFacts facts;
  facts.roblox_installed = "2.749.1427";
  facts.roblox_newer = "2.750.100";
  facts.nightcap_version = "0.6.1";
  return facts;
}

TEST(UpdateStripTest, RobloxBehindOffersUpdate) {
  const UpdateStrip strip = DescribeUpdateStrip(Behind());
  EXPECT_EQ(strip.title, "Roblox 2.750.100 is out. You have 2.749.1427.");
  EXPECT_FALSE(strip.urgent);
  EXPECT_EQ(strip.button, "Update");
  EXPECT_TRUE(strip.button_enabled);
  EXPECT_EQ(strip.action, UpdateStripAction::kRoblox);
}

TEST(UpdateStripTest, ARefusedRobloxIsUrgent) {
  UpdateStripFacts facts = Behind();
  facts.roblox_refused = true;
  const UpdateStrip strip = DescribeUpdateStrip(facts);
  EXPECT_EQ(strip.title,
            "Roblox 2.749.1427 is too old to join games. Roblox 2.750.100 is out.");
  EXPECT_TRUE(strip.urgent);
  EXPECT_EQ(strip.action, UpdateStripAction::kRoblox);
}

TEST(UpdateStripTest, AnUpdateWaitsForTheGameToClose) {
  UpdateStripFacts facts = Behind();
  facts.game_running = true;
  UpdateStrip strip = DescribeUpdateStrip(facts);
  EXPECT_EQ(strip.title, "Roblox 2.750.100 is out. Update once the game closes.");
  EXPECT_FALSE(strip.button_enabled);

  facts.roblox_newer.clear();
  facts.nightcap_latest = "0.6.2";
  facts.nightcap_can_install = true;
  strip = DescribeUpdateStrip(facts);
  EXPECT_EQ(strip.title, "Nightcap 0.6.2 is out. Update once the game closes.");
  EXPECT_FALSE(strip.button_enabled);
}

TEST(UpdateStripTest, AutomaticInstallsANewerRobloxOnce) {
  UpdateStripFacts facts = Behind();
  EXPECT_FALSE(InstallsRobloxNow(facts, ""));
  facts.roblox_automatic = true;
  EXPECT_TRUE(InstallsRobloxNow(facts, ""));
  EXPECT_TRUE(InstallsRobloxNow(facts, "2.749.9"));
  // A failed install is not retried in a loop.
  EXPECT_FALSE(InstallsRobloxNow(facts, "2.750.100"));
}

TEST(UpdateStripTest, AutomaticInstallWaitsItsTurn) {
  UpdateStripFacts ready = Behind();
  ready.roblox_automatic = true;
  UpdateStripFacts facts = ready;
  facts.game_running = true;
  EXPECT_FALSE(InstallsRobloxNow(facts, ""));
  facts = ready;
  facts.roblox_updating = true;
  EXPECT_FALSE(InstallsRobloxNow(facts, ""));
  facts = ready;
  facts.nightcap_installing = true;
  EXPECT_FALSE(InstallsRobloxNow(facts, ""));
  // The first install waits for the user.
  facts = ready;
  facts.roblox_installed.clear();
  EXPECT_FALSE(InstallsRobloxNow(facts, ""));
  facts = ready;
  facts.roblox_newer.clear();
  EXPECT_FALSE(InstallsRobloxNow(facts, ""));
}

TEST(UpdateStripTest, TheAutomaticallyTriedReleaseOutlivesTheWindow) {
  std::string root =
      (std::filesystem::temp_directory_path() / "nightcap-tried-XXXXXX").string();
  ASSERT_NE(mkdtemp(root.data()), nullptr);
  const auto marker = std::filesystem::path(root) / "state" / "tried";
  EXPECT_EQ(ReadAutoInstallTried(marker), "");
  ASSERT_TRUE(RememberAutoInstallTried(marker, "2.750.100"));
  EXPECT_EQ(ReadAutoInstallTried(marker), "2.750.100");
  std::filesystem::remove_all(root);
}

TEST(UpdateStripTest, RobloxComesBeforeNightcap) {
  UpdateStripFacts facts = Behind();
  facts.nightcap_latest = "0.6.2";
  EXPECT_EQ(DescribeUpdateStrip(facts).action, UpdateStripAction::kRoblox);
  facts.roblox_newer.clear();
  const UpdateStrip strip = DescribeUpdateStrip(facts);
  EXPECT_EQ(strip.title, "Nightcap 0.6.2 is out. You have 0.6.1.");
  EXPECT_EQ(strip.button, "How to update");
  EXPECT_EQ(strip.action, UpdateStripAction::kNightcapHowTo);
  facts.nightcap_can_install = true;
  EXPECT_EQ(DescribeUpdateStrip(facts).action, UpdateStripAction::kNightcap);
}

TEST(UpdateStripTest, ShowsProgressAndHidesWhenCurrent) {
  UpdateStripFacts facts = Behind();
  facts.roblox_updating = true;
  UpdateStrip strip = DescribeUpdateStrip(facts);
  EXPECT_EQ(strip.title, "Updating Roblox…");
  EXPECT_TRUE(strip.button.empty());
  facts = UpdateStripFacts{};
  facts.nightcap_installing = true;
  EXPECT_EQ(DescribeUpdateStrip(facts).title, "Updating Nightcap…");
  EXPECT_TRUE(DescribeUpdateStrip(UpdateStripFacts{}).title.empty());
}

TEST(UpdateStripTest, NamesTheDownloadWhileRobloxIsMissing) {
  EXPECT_EQ(DownloadSizeText(162667656), "163 MB");
  EXPECT_EQ(DownloadSizeText(1250000000), "1.3 GB");
  EXPECT_EQ(DownloadSizeText(800), "1 MB");
  EXPECT_EQ(HomeStatusText(false, false, "", 162667656),
            "Roblox downloads when you play · 163 MB");
  EXPECT_EQ(HomeStatusText(false, false, "", 0), "Roblox downloads when you play");
  EXPECT_EQ(HomeStatusText(false, false, "2.749.1427", 0), "Ready · Roblox 2.749.1427");
  EXPECT_EQ(HomeStatusText(false, true, "2.749.1427", 0), "Nightcap is running");
  EXPECT_EQ(HomeStatusText(true, true, "2.749.1427", 0), "Starting Roblox…");
}

}  // namespace
}  // namespace nightcap::ui
