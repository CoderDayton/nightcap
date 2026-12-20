#ifndef MOCKTAIL_RUNTIME_COMMAND_LINE_H_
#define MOCKTAIL_RUNTIME_COMMAND_LINE_H_

#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "mocktail/status.h"

namespace mocktail {
namespace runtime {

enum class CommandMode {
  kRun,
  kHelp,
  kVersion,
  // Open the settings window in place of the game.
  kSettings,
  // Ask the running game to show the server location again, then exit.
  kShowLocation,
};

enum class WindowMode {
  kUnspecified,
  kHeadless,
  kWindowed,
};

struct CommandLineOptions {
  CommandMode mode = CommandMode::kRun;
  WindowMode window_mode = WindowMode::kUnspecified;
  std::optional<bool> vr_enabled;
  std::string program_name = "mocktail";
  std::string roblox_library_path;
  std::string graphics_backend;
  // Raw browser/internal input exists only until the composition root creates
  // safe re-exec arguments, then it is overwritten in this string and argv.
  std::string raw_launch_argument;
  std::string launch_request_json;
  int launch_argument_index = -1;
  bool allow_unverified_build = false;
  // Requests one explicit launch of the provider latest without promoting it
  // into the managed payload state.
  bool force_run_latest = false;
  // Starts the game without the launcher, as the launcher's Play does.
  bool play = false;
  // Chrome trace file the Vulkan adapter writes; empty when not profiling.
  std::string profile_trace_path;
};

struct CommandLineParseResult {
  CommandLineOptions options;
  std::string error;
  // The error is a Roblox link that cannot be opened, which a browser start
  // shows no terminal for.
  bool launch_link_rejected = false;

  explicit operator bool() const { return error.empty(); }
};

// Sets `link` to the roblox:// link a private server share code names.
using ShareLinkResolver =
    std::function<Status(std::string_view code, std::string* link)>;

// Share links are resolved over the network with the stored Roblox cookie.
CommandLineParseResult ParseCommandLine(int argc, const char* const argv[]);
CommandLineParseResult ParseCommandLine(
    int argc, const char* const argv[],
    const ShareLinkResolver& resolve_share_link);
// Overwrites the original raw launch argument and both owned launch strings
// after the launch request has been created.
void ScrubCommandLineLaunchArguments(CommandLineOptions* options, int argc,
                                     char* argv[]);
bool ApplyCommandLineEnvironment(const CommandLineOptions& options,
                                 std::string* error);
std::string CommandLineUsage(const std::string& program_name);

}  // namespace runtime
}  // namespace mocktail

#endif  // MOCKTAIL_RUNTIME_COMMAND_LINE_H_
