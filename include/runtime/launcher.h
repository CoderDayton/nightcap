// The launcher is the settings window opened on Home before the game. It runs
// as its own program and tells Nightcap what to do through a pipe.
#ifndef NIGHTCAP_RUNTIME_LAUNCHER_H_
#define NIGHTCAP_RUNTIME_LAUNCHER_H_

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace nightcap::launcher {

// Set on a restart so the game comes back without the launcher.
inline constexpr char kSkipLauncherVariable[] = "NIGHTCAP_SKIP_LAUNCHER";
inline constexpr char kLauncherArgument[] = "--launcher";
// The window writes its reply to this descriptor, not stdout, so a library's
// stray output cannot change it.
inline constexpr int kLauncherReplyFd = 3;
// Set only by mocktail, so the launcher trusts fd 3 only when it was handed one.
inline constexpr char kLauncherReplyVariable[] = "NIGHTCAP_LAUNCHER_REPLY_FD";

enum class LauncherAction { kQuit, kPlay, kJoin };

struct LauncherChoice {
  LauncherAction action = LauncherAction::kQuit;
  std::string link;
};

// "play\n", "join <link>\n", or nothing for kQuit.
std::string FormatLauncherReply(const LauncherChoice& choice);
// Nothing at all means the window was closed. Anything it does not know,
// including a join link that does not parse, is nullopt.
std::optional<LauncherChoice> ParseLauncherReply(std::string_view reply);

// A place ID, a roblox.com game page (a private server's link code kept), or
// a roblox:// link, as a link Nightcap can launch. Otherwise nullopt, with
// `error` saying what to paste.
std::optional<std::string> JoinLinkFromInput(std::string_view input,
                                             std::string* error);

struct LauncherGate {
  bool run_mode = true;
  bool has_link = false;
  bool headless = false;
  bool force_run_latest = false;
  bool isolated_canary = false;
  bool skip_requested = false;
  bool open_game_directly = false;
};
bool ShouldShowLauncher(const LauncherGate& gate);

// Sets NIGHTCAP_SKIP_LAUNCHER=1 in a restart's environment. An empty list
// means the restart inherits `inherited`, so that is copied in first.
void AddSkipLauncher(std::vector<std::string>* environment,
                     char* const* inherited);

}

#endif
