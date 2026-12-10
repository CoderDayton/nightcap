#include "runtime/launcher.h"

#include <gtest/gtest.h>

#include <string>
#include <vector>

#include "runtime/roblox_launch_uri.h"

namespace nightcap::launcher {
namespace {

std::string Join(std::string_view input) {
  std::string error;
  const std::optional<std::string> link = JoinLinkFromInput(input, &error);
  EXPECT_TRUE(link.has_value()) << input << ": " << error;
  return link.value_or("");
}

std::string JoinError(std::string_view input) {
  std::string error;
  EXPECT_FALSE(JoinLinkFromInput(input, &error).has_value()) << input;
  return error;
}

TEST(LauncherTest, ReplyRoundTrips) {
  EXPECT_EQ(FormatLauncherReply({LauncherAction::kPlay, ""}), "play\n");
  const std::string join = FormatLauncherReply(
      {LauncherAction::kJoin, "roblox://experiences/start?placeId=1"});
  EXPECT_EQ(join, "join roblox://experiences/start?placeId=1\n");
  const auto parsed = ParseLauncherReply(join);
  ASSERT_TRUE(parsed.has_value());
  EXPECT_EQ(parsed->action, LauncherAction::kJoin);
  EXPECT_EQ(parsed->link, "roblox://experiences/start?placeId=1");
  EXPECT_EQ(ParseLauncherReply("play\n")->action, LauncherAction::kPlay);
}

TEST(LauncherTest, ClosingTheWindowQuits) {
  const auto parsed = ParseLauncherReply("");
  ASSERT_TRUE(parsed.has_value());
  EXPECT_EQ(parsed->action, LauncherAction::kQuit);
}

TEST(LauncherTest, RejectsAReplyItDoesNotKnow) {
  EXPECT_FALSE(ParseLauncherReply("launch\n").has_value());
  EXPECT_FALSE(ParseLauncherReply("join \n").has_value());
  EXPECT_FALSE(ParseLauncherReply("join https://example.com\n").has_value());
  EXPECT_FALSE(ParseLauncherReply("play\nplay\n").has_value());
}

TEST(LauncherTest, PlaceIdBecomesALink) {
  EXPECT_EQ(Join(" 920587237 "),
            "roblox://experiences/start?placeId=920587237");
}

TEST(LauncherTest, GamePageBecomesALink) {
  EXPECT_EQ(Join("https://www.roblox.com/games/920587237/Adopt-Me"),
            "roblox://experiences/start?placeId=920587237");
  EXPECT_EQ(Join("roblox.com/games/920587237"),
            "roblox://experiences/start?placeId=920587237");
  EXPECT_EQ(Join("https://www.roblox.com/de/games/920587237/Adopt-Me"),
            "roblox://experiences/start?placeId=920587237");
  EXPECT_EQ(Join("HTTPS://WWW.Roblox.COM/games/920587237"),
            "roblox://experiences/start?placeId=920587237");
}

TEST(LauncherTest, StartLinkKeepsTheServer) {
  EXPECT_EQ(Join("https://www.roblox.com/games/start?placeId=1818"),
            "roblox://experiences/start?placeId=1818");
  EXPECT_EQ(Join("https://www.roblox.com/games/start?placeId=1818&"
                 "gameInstanceId=6f1d6a0e-5c1b-4d0e-9a51-1b2c3d4e5f60"),
            "roblox://experiences/start?placeId=1818&"
            "gameInstanceId=6f1d6a0e-5c1b-4d0e-9a51-1b2c3d4e5f60");
  EXPECT_EQ(JoinError("https://www.roblox.com/games/start?placeId=1818&"
                      "gameInstanceId=x'y"),
            "That server link is not valid.");
  EXPECT_EQ(JoinError("https://www.roblox.com/games/start?placeId=1818&"
                      "gameInstanceId=---"),
            "That server link is not valid.");
  EXPECT_EQ(JoinError("https://www.roblox.com/games/start"),
            "Paste a place ID or a roblox.com game link.");
}

TEST(LauncherTest, PrivateServerLinkKeepsItsCode) {
  EXPECT_EQ(Join("https://www.roblox.com/games/920587237/Adopt-Me?"
                 "privateServerLinkCode=58126383471046735936118541357125"),
            "roblox://experiences/start?placeId=920587237&linkCode="
            "58126383471046735936118541357125");
  EXPECT_EQ(Join("https://www.roblox.com/games/920587237/Adopt-Me?"
                 "privateServerLinkCode=abc#!/game-instances"),
            "roblox://experiences/start?placeId=920587237&linkCode=abc");
}

TEST(LauncherTest, RobloxLinkPassesThrough) {
  const std::string link =
      "roblox://experiences/start?placeId=920587237&gameInstanceId="
      "6f1d6a0e-5c1b-4d0e-9a51-1b2c3d4e5f60";
  EXPECT_EQ(Join(link), link);
}

TEST(LauncherTest, EveryLinkItMakesParses) {
  for (const char* input :
       {"920587237", "https://www.roblox.com/games/920587237/x",
        "https://www.roblox.com/games/920587237?privateServerLinkCode=abc"}) {
    mocktail::runtime::RobloxExperienceLaunchRequest request;
    EXPECT_TRUE(
        mocktail::runtime::ParseRobloxLaunchUri(Join(input), &request).ok())
        << input;
  }
}

TEST(LauncherTest, SaysWhyItCannotJoin) {
  EXPECT_EQ(JoinError(""), "Paste a place ID or a roblox.com game link.");
  EXPECT_EQ(JoinError("hello"), "Paste a place ID or a roblox.com game link.");
  EXPECT_EQ(JoinError("https://example.com/games/920587237"),
            "Paste a place ID or a roblox.com game link.");
  EXPECT_EQ(JoinError("0"), "Paste a place ID or a roblox.com game link.");
  EXPECT_EQ(
      JoinError("https://www.roblox.com/share?code=abc&type=Server"),
      "Share links aren't supported yet. Open it in your browser instead.");
  EXPECT_EQ(JoinError("https://www.roblox.com/games/920587237?"
                      "privateServerLinkCode=bad%20code"),
            "That private server link is not valid.");
}

TEST(LauncherTest, ShowsOnlyForAPlainStart) {
  LauncherGate plain;
  EXPECT_TRUE(ShouldShowLauncher(plain));
  for (bool LauncherGate::*flag :
       {&LauncherGate::has_link, &LauncherGate::headless,
        &LauncherGate::force_run_latest, &LauncherGate::isolated_canary,
        &LauncherGate::skip_requested, &LauncherGate::open_game_directly}) {
    LauncherGate gate;
    gate.*flag = true;
    EXPECT_FALSE(ShouldShowLauncher(gate));
  }
  LauncherGate settings;
  settings.run_mode = false;
  EXPECT_FALSE(ShouldShowLauncher(settings));
}

TEST(LauncherTest, RestartSkipsTheLauncherAndKeepsTheEnvironment) {
  std::vector<std::string> environment = {"HOME=/home/a",
                                          "NIGHTCAP_SKIP_LAUNCHER=0"};
  AddSkipLauncher(&environment, nullptr);
  EXPECT_EQ(environment, (std::vector<std::string>{
                             "HOME=/home/a", "NIGHTCAP_SKIP_LAUNCHER=1"}));
}

TEST(LauncherTest, RestartCopiesTheInheritedEnvironmentFirst) {
  // An empty list means "inherit", so the flag must not replace it.
  char home[] = "HOME=/home/b";
  char* inherited[] = {home, nullptr};
  std::vector<std::string> environment;
  AddSkipLauncher(&environment, inherited);
  EXPECT_EQ(environment, (std::vector<std::string>{
                             "HOME=/home/b", "NIGHTCAP_SKIP_LAUNCHER=1"}));
}

}  // namespace
}  // namespace nightcap::launcher
