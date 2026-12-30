#ifndef NIGHTCAP_RUNTIME_LAUNCH_OPTIONS_H_
#define NIGHTCAP_RUNTIME_LAUNCH_OPTIONS_H_

#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace nightcap::launch {

inline constexpr char kWrapperVariable[] = "NIGHTCAP_LAUNCH_WRAPPER";
inline constexpr char kEnvironmentVariable[] = "NIGHTCAP_LAUNCH_ENVIRONMENT";
// Set for a game already started with the options, so it is not wrapped again.
inline constexpr char kWrappedVariable[] = "NIGHTCAP_LAUNCH_WRAPPED";
// The environment from before the options, for a restart or Play.
inline constexpr char kRestoreVariable[] = "NIGHTCAP_LAUNCH_RESTORE";
// A join link travels here: a wrapper's command line is readable by every user
// for as long as the game runs.
inline constexpr char kLinkVariable[] = "NIGHTCAP_LAUNCH_LINK";
inline constexpr char kNoteVariable[] = "NIGHTCAP_LAUNCH_NOTE";
inline constexpr std::string_view kCommandPlaceholder = "%command%";
inline constexpr const char* kOfferedWrappers[] = {"gamescope", "gamemoderun",
                                                   "prime-run",
                                                   "obs-gamecapture"};

struct Variable {
  std::string name;
  std::string value;
  bool enabled = true;
};

bool SplitCommandLine(std::string_view text, std::vector<std::string>* words,
                      std::string* error);
std::string JoinCommandLine(const std::vector<std::string>& words);
// Removes the NAME=value words in front of the wrapper's program.
std::vector<Variable> TakeAssignments(std::vector<std::string>* wrapper);
// `command` goes at %command%, or after the wrapper's last word.
std::vector<std::string> WrapCommand(const std::vector<std::string>& wrapper,
                                     const std::vector<std::string>& command);

// One NAME=value a line; a line starting with # is switched off.
std::vector<Variable> ParseVariables(std::string_view text,
                                     std::vector<std::string>* problems = nullptr);
// Rewrites only the index-th variable's line (index -1: the one with this name,
// else a new line at the end), so other lines stay as written. A null variable
// removes it.
std::string EditVariables(std::string_view text, int index,
                          const Variable* variable);
bool IsVariableName(std::string_view name);
bool IsManagedVariable(std::string_view name);

std::string FindProgram(std::string_view program, std::string_view search_path);
// The wrapper's first program, or an offered one in it, that is not installed.
std::string MissingProgram(const std::vector<std::string>& wrapper,
                           std::string_view search_path);

bool HasProgram(const std::vector<std::string>& wrapper,
                std::string_view program);
// Adds `program` before %command%, or at the end; or takes every word naming
// it out.
std::vector<std::string> WithProgram(const std::vector<std::string>& wrapper,
                                     std::string_view program, bool on);

struct Gamescope {
  int width = 0;
  int height = 0;
  int output_width = 0;
  int output_height = 0;
  std::string scaler;
  bool fullscreen = false;
};

std::optional<Gamescope> ReadGamescope(const std::vector<std::string>& wrapper);
// Rewrites gamescope's words, up to its --, keeping options this does not know;
// nullopt takes gamescope out.
std::vector<std::string> WithGamescope(const std::vector<std::string>& wrapper,
                                       const std::optional<Gamescope>& options);
std::string GamescopeProgram(const std::vector<std::string>& wrapper);
// 3.17.3 or newer, the first to show the cursor a Wayland client sets.
bool GamescopeShowsWaylandCursors(std::string_view version_output);
std::vector<std::string> WithGamescopeWaylandCursor(
    const std::vector<std::string>& wrapper);

struct Request {
  std::string wrapper;
  std::string variables;
  std::string self;
  std::vector<std::string> arguments;
  std::string link;
  std::vector<std::string> environment;
  std::function<std::string(const std::string&)> version;
};

struct Start {
  std::string program;
  std::vector<std::string> arguments;
  std::vector<std::string> environment;
  std::vector<std::string> problems;
};

Start PlanStart(const Request& request);

// Puts back the environment from before PlanStart.
void RestoreEnvironment(std::vector<std::string>* environment);

// Takes `name` out of `environment`, and out of what a restore brings back.
void ForgetVariable(std::vector<std::string>* environment,
                    std::string_view name);

// Replaces this process with `start`. Returns only on failure.
std::string Run(const Start& start);

std::string ProgramVersion(const std::string& program);

}

#endif
