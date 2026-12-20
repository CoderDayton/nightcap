// The launcher is the settings window opened on Home before the game. It runs
// as its own program, which Nightcap is replaced with, and its Play and joins
// start Nightcap again.
#ifndef NIGHTCAP_RUNTIME_LAUNCHER_H_
#define NIGHTCAP_RUNTIME_LAUNCHER_H_

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace nightcap::launcher {

// Set on a restart so the game comes back without the launcher.
inline constexpr char kSkipLauncherVariable[] = "NIGHTCAP_SKIP_LAUNCHER";
// The program the launcher's Play and joins start.
inline constexpr char kPlayProgramVariable[] = "NIGHTCAP_PLAY_PROGRAM";
// Marks a game the launcher started. Nightcap zeroes a link in argv after
// reading it, so restarts only get it back from what this marker saves.
inline constexpr char kFromLauncherVariable[] = "NIGHTCAP_FROM_LAUNCHER";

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
  bool play = false;
};
bool ShouldShowLauncher(const LauncherGate& gate);

// Sets NIGHTCAP_SKIP_LAUNCHER=1 in a restart's environment. An empty list
// means the restart inherits `inherited`, so that is copied in first.
void AddSkipLauncher(std::vector<std::string>* environment,
                     char* const* inherited);

// GTK's Vulkan renderer crashes the window on some Intel and wlroots setups,
// so the launcher uses GL unless GSK_RENDERER is set. True if it set it.
bool DefaultLauncherRendererToGl();

// What the launcher's Play or a join runs: `program <options> --play` or
// `program <options> <link>`, with `inherited` minus the window's own
// variables. `options` are those Nightcap was started with.
// `launcher_renderer` drops the GSK_RENDERER the launcher set for itself.
struct PlayCommand {
  std::vector<std::string> arguments;
  std::vector<std::string> environment;
};
PlayCommand BuildPlayCommand(const std::string& program,
                             const std::vector<std::string>& options,
                             const std::string& link, char* const* inherited,
                             bool launcher_renderer = false);

}  // namespace nightcap::launcher

#endif  // NIGHTCAP_RUNTIME_LAUNCHER_H_
