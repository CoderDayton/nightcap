#include "runtime/launch_options.h"

#include <gtest/gtest.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <fstream>

namespace {

using namespace nightcap::launch;
using Words = std::vector<std::string>;

Words Split(std::string_view text) {
  Words words;
  std::string error;
  EXPECT_TRUE(SplitCommandLine(text, &words, &error)) << error;
  return words;
}

TEST(LaunchOptionsTest, SplitsLikeAShellWithoutExpanding) {
  EXPECT_EQ(Split("  gamescope  -f -- "), (Words{"gamescope", "-f", "--"}));
  EXPECT_EQ(Split(R"(env 'A B'="c d" e\ f "x\"y" '$HOME')"),
            (Words{"env", "A B=c d", "e f", "x\"y", "$HOME"}));
  EXPECT_EQ(Split(R"(a "" b)"), (Words{"a", "", "b"}));
  EXPECT_TRUE(Split("").empty());
}

TEST(LaunchOptionsTest, RefusesUnclosedQuotesAndATrailingBackslash) {
  for (const char* text :
       {"gamescope 'oops", "gamescope \"oops", "gamescope \\"}) {
    Words words;
    std::string error;
    EXPECT_FALSE(SplitCommandLine(text, &words, &error)) << text;
    EXPECT_TRUE(words.empty());
    EXPECT_FALSE(error.empty());
  }
}

TEST(LaunchOptionsTest, JoinedWordsSplitBackToTheSameWords) {
  const Words words{"gamescope", "-W", "1920", "it's", "a b", "",
                    "%command%", "--x=1"};
  EXPECT_EQ(JoinCommandLine(words),
            "gamescope -W 1920 'it'\\''s' 'a b' '' %command% --x=1");
  EXPECT_EQ(Split(JoinCommandLine(words)), words);
}

TEST(LaunchOptionsTest, TheCommandGoesAtThePlaceholderOrLast) {
  const Words command{"nightcap", "--play"};
  EXPECT_EQ(WrapCommand({"gamemoderun"}, command),
            (Words{"gamemoderun", "nightcap", "--play"}));
  EXPECT_EQ(WrapCommand({"strace", "%command%", "-o", "log"}, command),
            (Words{"strace", "nightcap", "--play", "-o", "log"}));
  EXPECT_EQ(WrapCommand({"%command%"}, command), command);
}

TEST(LaunchOptionsTest, VariablesKeepSwitchedOffLinesAndReportBadOnes) {
  std::vector<std::string> problems;
  const auto variables = ParseVariables(
      "# a comment\nA=1 = 2\n#B=x y\nnot one\n1A=3\n\nC=\r\n", &problems);
  ASSERT_EQ(variables.size(), 3u);
  EXPECT_EQ(variables[0].name, "A");
  EXPECT_EQ(variables[0].value, "1 = 2");
  EXPECT_TRUE(variables[0].enabled);
  EXPECT_EQ(variables[1].name, "B");
  EXPECT_FALSE(variables[1].enabled);
  EXPECT_EQ(variables[2].value, "");
  EXPECT_EQ(problems,
            (Words{"line 4 is not NAME=value", "line 5 is not NAME=value"}));
}

TEST(LaunchOptionsTest, EditingOneVariableKeepsCommentsAndOtherLines) {
  const std::string text = "# AMD only\nRADV_PERFTEST=gpl\n\nMESA=1\n";
  const Variable off{"RADV_PERFTEST", "gpl", false};
  EXPECT_EQ(EditVariables(text, 0, &off),
            "# AMD only\n#RADV_PERFTEST=gpl\n\nMESA=1\n");
  EXPECT_EQ(EditVariables(text, 1, nullptr),
            "# AMD only\nRADV_PERFTEST=gpl\n\n");
  const Variable same{"MESA", "2"};
  EXPECT_EQ(EditVariables(text, -1, &same),
            "# AMD only\nRADV_PERFTEST=gpl\n\nMESA=2\n");
  const Variable added{"NEW", "x"};
  EXPECT_EQ(EditVariables(text, -1, &added),
            "# AMD only\nRADV_PERFTEST=gpl\n\nMESA=1\nNEW=x");
  EXPECT_EQ(EditVariables("", -1, &added), "NEW=x");
}

TEST(LaunchOptionsTest, NamesNightcapAndTheSessionSetAreManaged) {
  EXPECT_TRUE(IsManagedVariable("NIGHTCAP_QUICK_SETTINGS"));
  EXPECT_TRUE(IsManagedVariable("MOCKTAIL_MANGOHUD"));
  EXPECT_TRUE(IsManagedVariable("WAYLAND_DISPLAY"));
  EXPECT_FALSE(IsManagedVariable("MESA_SHADER_CACHE_MAX_SIZE"));
  EXPECT_TRUE(IsVariableName("_A1"));
  EXPECT_FALSE(IsVariableName("1A"));
  EXPECT_FALSE(IsVariableName("A-B"));
}

TEST(LaunchOptionsTest, FindsProgramsOnThePath) {
  EXPECT_EQ(FindProgram("sh", "/nonexistent::/bin"), "/bin/sh");
  EXPECT_EQ(FindProgram("/bin/sh", ""), "/bin/sh");
  EXPECT_EQ(FindProgram("no-such-program-here", "/bin:/usr/bin"), "");
  EXPECT_EQ(FindProgram("/etc/hostname", ""), "");
}

TEST(LaunchOptionsTest, ProgramsGoBeforeTheCommandAndComeOutAlone) {
  const Words wrapper{"gamescope", "-f", "--", "%command%", "--x"};
  EXPECT_FALSE(HasProgram(wrapper, "gamemoderun"));
  const Words added = WithProgram(wrapper, "gamemoderun", true);
  EXPECT_EQ(added, (Words{"gamescope", "-f", "--", "gamemoderun", "%command%",
                          "--x"}));
  EXPECT_TRUE(HasProgram(added, "gamemoderun"));
  EXPECT_EQ(WithProgram(added, "gamemoderun", false), wrapper);
  EXPECT_EQ(WithProgram({"/usr/bin/prime-run"}, "prime-run", false), Words{});
  EXPECT_FALSE(HasProgram({"gamescope", "-S", "prime-run", "--"}, "prime-run"));
}

TEST(LaunchOptionsTest, GamescopeOptionsReadAndRewriteKeepingTheRest) {
  const Words wrapper{"gamemoderun", "gamescope",      "-w",     "1280",
                      "--nested-height=960", "--adaptive-sync", "-f", "--",
                      "mangohud"};
  const auto read = ReadGamescope(wrapper);
  ASSERT_TRUE(read.has_value());
  EXPECT_EQ(read->width, 1280);
  EXPECT_EQ(read->height, 960);
  EXPECT_EQ(read->output_width, 0);
  EXPECT_TRUE(read->fullscreen);
  Gamescope stretched = *read;
  stretched.output_width = 1920;
  stretched.output_height = 1080;
  stretched.scaler = "stretch";
  EXPECT_EQ(WithGamescope(wrapper, stretched),
            (Words{"gamemoderun", "gamescope", "-w", "1280", "-h", "960", "-W",
                   "1920", "-H", "1080", "-S", "stretch", "-f",
                   "--adaptive-sync", "--", "mangohud"}));
  EXPECT_EQ(WithGamescope(wrapper, std::nullopt),
            (Words{"gamemoderun", "mangohud"}));
}

TEST(LaunchOptionsTest, NewGamescopeGoesBeforeTheCommand) {
  EXPECT_FALSE(ReadGamescope({"gamemoderun"}).has_value());
  Gamescope fullscreen;
  fullscreen.fullscreen = true;
  EXPECT_EQ(WithGamescope({"gamemoderun", "%command%"}, fullscreen),
            (Words{"gamemoderun", "gamescope", "-f", "--", "%command%"}));
}

TEST(LaunchOptionsTest, WaylandCursorsStartAtGamescope3173) {
  EXPECT_TRUE(GamescopeShowsWaylandCursors(
      "[gamescope] [Info]  console: gamescope version 3.17.3 (gcc 16)"));
  EXPECT_TRUE(GamescopeShowsWaylandCursors("gamescope version 3.18.0"));
  EXPECT_TRUE(GamescopeShowsWaylandCursors("gamescope version 4.0.0-1-gabc"));
  EXPECT_FALSE(GamescopeShowsWaylandCursors("gamescope version 3.17.1 (gcc)"));
  EXPECT_FALSE(GamescopeShowsWaylandCursors("gamescope version 3.16.20"));
  EXPECT_FALSE(GamescopeShowsWaylandCursors("gamescope version 3.17"));
  EXPECT_FALSE(GamescopeShowsWaylandCursors(""));
}

TEST(LaunchOptionsTest, WaylandCursorFlagsGoInGamescopesOptionsOnce) {
  const Words both{"gamescope", "--expose-wayland", "--force-grab-cursor", "-f",
                   "--", "%command%"};
  EXPECT_EQ(WithGamescopeWaylandCursor({"gamescope", "-f", "--", "%command%"}),
            both);
  EXPECT_EQ(WithGamescopeWaylandCursor(both), both);
  EXPECT_EQ(WithGamescopeWaylandCursor({"prime-run"}), (Words{"prime-run"}));
  EXPECT_EQ(GamescopeProgram({"gamemoderun", "/usr/bin/gamescope", "--"}),
            "/usr/bin/gamescope");
  EXPECT_EQ(GamescopeProgram({"prime-run"}), "");
}

Request BaseRequest() {
  Request request;
  request.self = "/opt/nightcap";
  request.arguments = {"--play"};
  request.environment = {"PATH=/bin:/usr/bin", "DISPLAY=:0"};
  return request;
}

bool Holds(const Words& environment, const std::string& entry) {
  return std::find(environment.begin(), environment.end(), entry) !=
         environment.end();
}

TEST(LaunchOptionsTest, NothingAskedStartsNothing) {
  Request request = BaseRequest();
  request.variables = "#A=1\n";
  EXPECT_TRUE(PlanStart(request).program.empty());
}

TEST(LaunchOptionsTest, VariablesAloneStartNightcapAgainWithThem) {
  Request request = BaseRequest();
  request.variables = "A=1\nDISPLAY=:1\n#B=2";
  const Start start = PlanStart(request);
  EXPECT_EQ(start.program, "/opt/nightcap");
  EXPECT_EQ(start.arguments, (Words{"/opt/nightcap", "--play"}));
  EXPECT_TRUE(Holds(start.environment, "A=1"));
  EXPECT_TRUE(Holds(start.environment, "DISPLAY=:1"));
  EXPECT_FALSE(Holds(start.environment, "DISPLAY=:0"));
  EXPECT_FALSE(Holds(start.environment, "B=2"));
  EXPECT_TRUE(Holds(start.environment, "NIGHTCAP_LAUNCH_WRAPPED=1"));
  EXPECT_TRUE(
      Holds(start.environment, "NIGHTCAP_LAUNCH_NOTE=with A, DISPLAY"));
}

TEST(LaunchOptionsTest, TheLinkStaysOffTheWrappersCommandLine) {
  Request request = BaseRequest();
  request.wrapper = "env %command%";
  request.link = "roblox://experiences/start?placeId=1&linkCode=2";
  const Start start = PlanStart(request);
  EXPECT_EQ(start.program, "/bin/env");
  // The marker is set behind the wrapper too, in case it clears the
  // environment, so the game never wraps itself again.
  EXPECT_EQ(start.arguments,
            (Words{"env", "/usr/bin/env", "NIGHTCAP_LAUNCH_WRAPPED=1",
                   "/opt/nightcap", "--play"}));
  EXPECT_TRUE(Holds(start.environment,
                    "NIGHTCAP_LAUNCH_LINK=" + request.link));
}

TEST(LaunchOptionsTest, AMissingWrapperIsLeftOutAndSaid) {
  Request request = BaseRequest();
  request.wrapper = "no-such-program-here";
  const Start alone = PlanStart(request);
  EXPECT_TRUE(alone.program.empty());
  ASSERT_EQ(alone.problems.size(), 1u);
  EXPECT_EQ(alone.problems[0],
            "launch.wrapper is left out: no-such-program-here is not installed");
  request.variables = "A=1";
  const Start start = PlanStart(request);
  EXPECT_EQ(start.program, "/opt/nightcap");
  EXPECT_TRUE(Holds(start.environment, "A=1"));
}

TEST(LaunchOptionsTest, RestoringGivesBackTheEnvironmentFromBefore) {
  Request request = BaseRequest();
  request.wrapper = "env";
  request.variables = "A=1\nDISPLAY=:1";
  Words environment = PlanStart(request).environment;
  // What a wrapper such as gamescope adds or changes.
  environment.push_back("GAMESCOPE_WAYLAND_DISPLAY=gamescope-0");
  RestoreEnvironment(&environment);
  EXPECT_EQ(environment, request.environment);
  RestoreEnvironment(&environment);
  EXPECT_EQ(environment, request.environment);
}

TEST(LaunchOptionsTest, ABundlesWrapperRunsWithTheHostsLibraries) {
  Request request = BaseRequest();
  request.environment = {"PATH=/app/bin:/bin", "LD_LIBRARY_PATH=/app/lib",
                         "MOCKTAIL_HOST_ENV=1", "MOCKTAIL_HOST_PATH=/bin",
                         "MOCKTAIL_HOST_LD_LIBRARY_PATH=/host/lib"};
  request.wrapper = "env";
  const Start start = PlanStart(request);
  EXPECT_EQ(start.arguments,
            (Words{"env", "/usr/bin/env", "NIGHTCAP_LAUNCH_WRAPPED=1",
                   "LD_LIBRARY_PATH=/app/lib", "PATH=/app/bin:/bin",
                   "/opt/nightcap", "--play"}));
  EXPECT_TRUE(Holds(start.environment, "LD_LIBRARY_PATH=/host/lib"));
  EXPECT_TRUE(Holds(start.environment, "PATH=/bin"));
}

TEST(LaunchOptionsTest, OnlyARecentGamescopeGetsTheCursorFlags) {
  Request request = BaseRequest();
  request.environment = {"PATH=/bin"};
  // Any executable named gamescope will do: only its version is asked.
  char directory[] = "/tmp/nightcap_launch_XXXXXX";
  ASSERT_NE(mkdtemp(directory), nullptr);
  const std::string gamescope = std::string(directory) + "/gamescope";
  ASSERT_EQ(symlink("/bin/sh", gamescope.c_str()), 0);
  request.wrapper = gamescope + " -f --";
  for (const bool recent : {true, false}) {
    request.version = [recent](const std::string&) {
      return std::string("gamescope version ") + (recent ? "3.17.3" : "3.16.0");
    };
    const Start start = PlanStart(request);
    EXPECT_EQ(Holds(start.arguments, "--expose-wayland"), recent);
    EXPECT_EQ(Holds(start.arguments, "--force-grab-cursor"), recent);
  }
  unlink(gamescope.c_str());
  rmdir(directory);
}

TEST(LaunchOptionsTest, GamescopeWithoutItsSeparatorStillTakesPrograms) {
  const Words added = WithProgram({"gamescope", "-f"}, "gamemoderun", true);
  EXPECT_EQ(added, (Words{"gamescope", "-f", "--", "gamemoderun"}));
  EXPECT_TRUE(HasProgram(added, "gamemoderun"));
  EXPECT_TRUE(HasProgram({"gamescope", "-f", "gamemoderun"}, "gamemoderun"));
  EXPECT_EQ(WithGamescope({"gamescope", "-f", "gamemoderun"}, std::nullopt),
            (Words{"gamemoderun"}));
}

TEST(LaunchOptionsTest, GamescopeAlwaysGetsItsSeparatorBeforeTheGame) {
  Request request = BaseRequest();
  char directory[] = "/tmp/nightcap_launch_XXXXXX";
  ASSERT_NE(mkdtemp(directory), nullptr);
  const std::string gamescope = std::string(directory) + "/gamescope";
  ASSERT_EQ(symlink("/bin/sh", gamescope.c_str()), 0);
  for (const char* options : {" -f", " -f %command%"}) {
    request.wrapper = gamescope + options;
    const Words arguments = PlanStart(request).arguments;
    ASSERT_GT(arguments.size(), 3u);
    EXPECT_EQ(arguments[2], "--") << options;
    EXPECT_EQ(arguments.back(), "--play") << options;
  }
  unlink(gamescope.c_str());
  rmdir(directory);
}

TEST(LaunchOptionsTest, AMissingSecondProgramLeavesTheWrapperOut) {
  Request request = BaseRequest();
  request.wrapper = "env /nonexistent/gamemoderun";
  const Start start = PlanStart(request);
  EXPECT_TRUE(start.program.empty());
  EXPECT_EQ(start.problems,
            (Words{"launch.wrapper is left out: /nonexistent/gamemoderun is "
                   "not installed"}));
}

TEST(LaunchOptionsTest, AForgottenVariableDoesNotComeBackOnRestore) {
  Request request = BaseRequest();
  request.environment.push_back("MOCKTAIL_COOKIE_FILE=/old");
  request.variables = "A=1";
  Words environment = PlanStart(request).environment;
  ForgetVariable(&environment, "MOCKTAIL_COOKIE_FILE");
  EXPECT_FALSE(Holds(environment, "MOCKTAIL_COOKIE_FILE=/old"));
  RestoreEnvironment(&environment);
  EXPECT_EQ(environment, BaseRequest().environment);
}

TEST(LaunchOptionsTest, ReadsGamescopesJoinedShortOptions) {
  const auto read = ReadGamescope({"gamescope", "-W1920", "-Sfit", "--"});
  ASSERT_TRUE(read.has_value());
  EXPECT_EQ(read->output_width, 1920);
  EXPECT_EQ(read->scaler, "fit");
}

TEST(LaunchOptionsTest, AddingANameAgainReplacesTheLineThatIsOn) {
  const Variable added{"A", "3"};
  EXPECT_EQ(EditVariables("#A=1\nA=2", -1, &added), "#A=1\nA=3");
}

TEST(LaunchOptionsTest, AssignmentsBeforeTheWrapperBecomeVariables) {
  Request request = BaseRequest();
  request.wrapper = "A=1 %command%";
  const Start start = PlanStart(request);
  EXPECT_TRUE(start.problems.empty());
  EXPECT_EQ(start.program, "/opt/nightcap");
  EXPECT_TRUE(Holds(start.environment, "A=1"));
}

TEST(LaunchOptionsTest, ABundleKeepsThePersonsOwnLibraryPath) {
  Request request = BaseRequest();
  request.environment = {"PATH=/bin", "LD_LIBRARY_PATH=/app/lib",
                         "MOCKTAIL_HOST_ENV=1", "MOCKTAIL_HOST_PATH=/bin"};
  request.wrapper = "env";
  request.variables = "LD_LIBRARY_PATH=/mine";
  EXPECT_TRUE(
      Holds(PlanStart(request).arguments, "LD_LIBRARY_PATH=/mine"));
}

TEST(LaunchOptionsTest, AHungVersionCheckIsGivenUpWithItsChildren) {
  char directory[] = "/tmp/nightcap_launch_XXXXXX";
  ASSERT_NE(mkdtemp(directory), nullptr);
  const std::string script = std::string(directory) + "/slow";
  std::ofstream(script) << "#!/bin/sh\necho started\nsleep 30\n";
  ASSERT_EQ(chmod(script.c_str(), 0700), 0);
  const auto before = std::chrono::steady_clock::now();
  EXPECT_EQ(ProgramVersion(script), "started\n");
  EXPECT_LT(std::chrono::steady_clock::now() - before,
            std::chrono::seconds(10));
  unlink(script.c_str());
  rmdir(directory);
}

TEST(LaunchOptionsTest, ReadsAProgramsVersionFromItsOutput) {
  EXPECT_NE(ProgramVersion("/bin/ls").find("ls"), std::string::npos);
}

}  // namespace
