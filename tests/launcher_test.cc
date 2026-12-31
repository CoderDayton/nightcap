#include "runtime/launcher.h"
#include "runtime/command_line.h"

#include <gtest/gtest.h>

#include <cstdlib>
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
  EXPECT_EQ(JoinError("99999999999999999999"),
            "Paste a place ID or a roblox.com game link.");
  for (const char* link : {"https://www.roblox.com/share?code=abc&type=ExperienceInvite",
                           "https://www.roblox.com/share?code=a%20b&type=Server",
                           "https://www.roblox.com/share?type=Server",
                           "https://www.roblox.com/share"}) {
    EXPECT_EQ(JoinError(link),
              "Only private server share links open here. Open this one in your "
              "browser instead.");
  }
  EXPECT_EQ(JoinError("https://www.roblox.com/games/920587237?"
                      "privateServerLinkCode=bad%20code"),
            "That private server link is not valid.");
}

TEST(LauncherTest, PrivateServerShareLinksGoToTheGameToLookUp) {
  for (const char* link : {"https://www.roblox.com/share?code=4f0c&type=Server",
                           "roblox.com/share-links?code=4f0c&type=Server"}) {
    const std::string launch = Join(link);
    EXPECT_EQ(launch, "roblox://navigation/share_links?code=4f0c&type=Server");
    EXPECT_TRUE(Launchable(launch));
    EXPECT_EQ(Join(launch), launch);
    const char* arguments[] = {"mocktail", launch.c_str()};
    std::string looked_up;
    const auto parsed = mocktail::runtime::ParseCommandLine(
        2, arguments, [&](std::string_view code, std::string* resolved) {
          looked_up = code;
          *resolved = "roblox://experiences/start?placeId=42&linkCode=0123";
          return mocktail::Status::Ok();
        });
    EXPECT_EQ(looked_up, "4f0c");
    EXPECT_EQ(parsed.error, "");
    EXPECT_FALSE(parsed.options.launch_request_json.empty());
  }
}

TEST(LauncherTest, ShowsOnlyForAPlainStart) {
  LauncherGate plain;
  EXPECT_TRUE(ShouldShowLauncher(plain));
  for (bool LauncherGate::*flag :
       {&LauncherGate::has_link, &LauncherGate::headless,
        &LauncherGate::force_run_latest, &LauncherGate::isolated_canary,
        &LauncherGate::skip_requested, &LauncherGate::open_game_directly,
        &LauncherGate::play}) {
    LauncherGate gate;
    gate.*flag = true;
    EXPECT_FALSE(ShouldShowLauncher(gate));
  }
  LauncherGate settings;
  settings.run_mode = false;
  EXPECT_FALSE(ShouldShowLauncher(settings));
}

TEST(LauncherTest, GameStartedAroundTheLauncherGetsATrayIcon) {
  LauncherGate link;
  link.has_link = true;
  EXPECT_FALSE(ShouldStartInTray(link));
  link.minimizes_after_play = true;
  EXPECT_TRUE(ShouldStartInTray(link));
  link.from_launcher = true;
  EXPECT_FALSE(ShouldStartInTray(link));

  LauncherGate plain;
  plain.minimizes_after_play = true;
  EXPECT_FALSE(ShouldStartInTray(plain));
  plain.play = true;
  EXPECT_TRUE(ShouldStartInTray(plain));
  plain.headless = true;
  EXPECT_FALSE(ShouldStartInTray(plain));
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

TEST(LauncherTest, PlayStartsNightcapWithoutTheLauncher) {
  char home[] = "HOME=/home/c";
  char play[] = "NIGHTCAP_PLAY_PROGRAM=/usr/bin/mocktail";
  char restart[] = "MOCKTAIL_RESTART_PROGRAM=/usr/bin/mocktail";
  char lock[] = "MOCKTAIL_INSTANCE_LOCK=/run/user/1/mocktail.lock";
  char skip[] = "NIGHTCAP_SKIP_LAUNCHER=0";
  char token[] = "XDG_ACTIVATION_TOKEN=used";
  char startup[] = "DESKTOP_STARTUP_ID=used";
  char* inherited[] = {home, play, restart, lock, skip, token, startup, nullptr};
  const PlayCommand plain =
      BuildPlayCommand("/usr/bin/mocktail", {}, "", inherited);
  EXPECT_EQ(plain.arguments,
            (std::vector<std::string>{"/usr/bin/mocktail", "--play"}));
  // The window's own variables stay with it; the rest goes to the game.
  EXPECT_EQ(plain.environment,
            (std::vector<std::string>{"HOME=/home/c", "NIGHTCAP_SKIP_LAUNCHER=0",
                                      "NIGHTCAP_FROM_LAUNCHER=1"}));
  const PlayCommand join = BuildPlayCommand(
      "/usr/bin/mocktail", {}, "roblox://experiences/start?placeId=1818", inherited);
  EXPECT_EQ(join.arguments,
            (std::vector<std::string>{"/usr/bin/mocktail",
                                      "roblox://experiences/start?placeId=1818"}));
}

TEST(LauncherTest, PlayKeepsTheOptionsNightcapWasStartedWith) {
  char* inherited[] = {nullptr};
  const std::vector<std::string> options = {"--windowed", "--graphics", "opengl"};
  EXPECT_EQ(BuildPlayCommand("/usr/bin/mocktail", options, "", inherited).arguments,
            (std::vector<std::string>{"/usr/bin/mocktail", "--windowed", "--graphics",
                                      "opengl", "--play"}));
  EXPECT_EQ(BuildPlayCommand("/usr/bin/mocktail", options,
                             "roblox://experiences/start?placeId=1818", inherited)
                .arguments,
            (std::vector<std::string>{"/usr/bin/mocktail", "--windowed", "--graphics",
                                      "opengl",
                                      "roblox://experiences/start?placeId=1818"}));
}

TEST(LauncherTest, LauncherKeepsGtkOffTheGpu) {
  for (const char* unset : {static_cast<const char*>(nullptr), ""}) {
    unsetenv("GDK_DISABLE");
    unset == nullptr ? unsetenv("GSK_RENDERER") : setenv("GSK_RENDERER", unset, 1);
    const SoftwareRendering rendering = UseSoftwareRendering();
    EXPECT_TRUE(rendering.applied);
    EXPECT_EQ(rendering.user_gdk_disable, "");
    EXPECT_STREQ(std::getenv("GSK_RENDERER"), "cairo");
    EXPECT_STREQ(std::getenv("GDK_DISABLE"), "gl,vulkan");
  }
  unsetenv("GSK_RENDERER");
  setenv("GDK_DISABLE", "dmabuf", 1);
  EXPECT_EQ(UseSoftwareRendering().user_gdk_disable, "dmabuf");
  EXPECT_STREQ(std::getenv("GDK_DISABLE"), "dmabuf,gl,vulkan");
  unsetenv("GSK_RENDERER");
  unsetenv("GDK_DISABLE");
}

TEST(LauncherTest, LauncherKeepsTheRendererTheUserChose) {
  unsetenv("GDK_DISABLE");
  setenv("GSK_RENDERER", "gl", 1);
  EXPECT_FALSE(UseSoftwareRendering().applied);
  EXPECT_STREQ(std::getenv("GSK_RENDERER"), "gl");
  EXPECT_EQ(std::getenv("GDK_DISABLE"), nullptr);
  unsetenv("GSK_RENDERER");
}

TEST(LauncherTest, PlayUndoesOnlyTheRenderingTheLauncherChose) {
  char home[] = "HOME=/home/d";
  char renderer[] = "GSK_RENDERER=cairo";
  char disable[] = "GDK_DISABLE=dmabuf,gl,vulkan";
  char* inherited[] = {home, renderer, disable, nullptr};
  EXPECT_EQ(BuildPlayCommand("/usr/bin/mocktail", {}, "", inherited, {true, ""}).environment,
            (std::vector<std::string>{"HOME=/home/d", "NIGHTCAP_FROM_LAUNCHER=1"}));
  EXPECT_EQ(
      BuildPlayCommand("/usr/bin/mocktail", {}, "", inherited, {true, "dmabuf"}).environment,
      (std::vector<std::string>{"HOME=/home/d", "GDK_DISABLE=dmabuf",
                                "NIGHTCAP_FROM_LAUNCHER=1"}));
  EXPECT_EQ(BuildPlayCommand("/usr/bin/mocktail", {}, "", inherited).environment,
            (std::vector<std::string>{"HOME=/home/d", "GSK_RENDERER=cairo",
                                      "GDK_DISABLE=dmabuf,gl,vulkan",
                                      "NIGHTCAP_FROM_LAUNCHER=1"}));
}

}  // namespace
}  // namespace nightcap::launcher
