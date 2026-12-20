#include "runtime/command_line.h"

#include <cstdlib>
#include <filesystem>
#include <sstream>
#include <string>
#include <string_view>

#include "compat/guest_abi.h"
#include "runtime/roblox_launch_uri.h"
#include "runtime/roblox_share_link.h"

namespace mocktail {
namespace runtime {
namespace {

bool ReadOptionValue(int argc, const char* const argv[], int* index,
                     const std::string& option, std::string* value,
                     std::string* error) {
  if (*index + 1 >= argc || argv[*index + 1] == nullptr ||
      argv[*index + 1][0] == '\0' ||
      std::string(argv[*index + 1]).rfind("--", 0) == 0) {
    *error = "missing value for " + option;
    return false;
  }
  *value = argv[++(*index)];
  return true;
}

bool SetEnvironment(const char* name, const std::string& value,
                    std::string* error) {
  if (setenv(name, value.c_str(), 1) == 0) {
    return true;
  }
  if (error != nullptr) {
    *error = std::string("could not apply command-line option: ") + name;
  }
  return false;
}

void SecureErase(char* data, std::size_t size) {
  volatile char* bytes = data;
  for (std::size_t index = 0; bytes != nullptr && index < size; ++index) {
    bytes[index] = '\0';
  }
}

bool HasRobloxScheme(std::string_view argument) {
  std::string scheme(argument.substr(0, argument.find(':')));
  if (scheme.size() == argument.size()) {
    return false;
  }
  for (char& character : scheme) {
    if (character >= 'A' && character <= 'Z') {
      character = static_cast<char>(character - 'A' + 'a');
    }
  }
  return scheme == "roblox" || scheme == "roblox-player";
}

bool ParseLaunchLink(const std::string& argument,
                     const ShareLinkResolver& resolve_share_link,
                     RobloxExperienceLaunchRequest* request,
                     std::string* error) {
  std::string resolved;
  std::string_view link = argument;
  if (const auto code = nightcap::share_links::ServerShareLinkCode(argument)) {
    const Status resolve_status = resolve_share_link(*code, &resolved);
    if (!resolve_status.ok()) {
      *error = "cannot open Roblox share link: " + resolve_status.message();
      return false;
    }
    link = resolved;
  }
  const Status status = ParseRobloxLaunchUri(link, request);
  // The resolved link carries the private server's code.
  SecureErase(resolved.data(), resolved.size());
  if (!status.ok()) {
    *error = "invalid Roblox launch URI: " + status.message();
    return false;
  }
  return true;
}

}  // namespace

CommandLineParseResult ParseCommandLine(int argc, const char* const argv[]) {
  return ParseCommandLine(
      argc, argv, [](std::string_view code, std::string* link) {
        return nightcap::share_links::ResolveServerShareLink(code, link);
      });
}

CommandLineParseResult ParseCommandLine(
    int argc, const char* const argv[],
    const ShareLinkResolver& resolve_share_link) {
  CommandLineParseResult result;
  if (argc > 0 && argv != nullptr && argv[0] != nullptr && argv[0][0] != '\0') {
    result.options.program_name = argv[0];
  }
  for (int index = 1; index < argc; ++index) {
    if (argv == nullptr || argv[index] == nullptr) {
      result.error = "invalid null command-line argument";
      return result;
    }
    const std::string argument = argv[index];
    if (argument == "--help" || argument == "-h") {
      result.options.mode = CommandMode::kHelp;
      return result;
    }
    if (argument == "--version") {
      result.options.mode = CommandMode::kVersion;
      return result;
    }
    if (argument == "--roblox-lib") {
      if (!ReadOptionValue(argc, argv, &index, argument,
                           &result.options.roblox_library_path,
                           &result.error)) {
        return result;
      }
    } else if (argument == "--settings") {
      result.options.mode = CommandMode::kSettings;
    } else if (argument == "--show-location") {
      result.options.mode = CommandMode::kShowLocation;
    } else if (argument == "--play") {
      result.options.play = true;
    } else if (argument == "--headless") {
      result.options.window_mode = WindowMode::kHeadless;
    } else if (argument == "--windowed") {
      result.options.window_mode = WindowMode::kWindowed;
    } else if (argument == "--graphics") {
      if (!ReadOptionValue(argc, argv, &index, argument,
                           &result.options.graphics_backend, &result.error)) {
        return result;
      }
    } else if (argument == "--vr" || argument == "-vr" || argument == "--no-vr") {
      result.options.vr_enabled = argument != "--no-vr";
    } else if (argument == "--allow-unverified-build") {
      result.options.allow_unverified_build = true;
    } else if (argument == "--force-run-latest") {
      result.options.force_run_latest = true;
    } else if (argument == "--profile") {
      if (!ReadOptionValue(argc, argv, &index, argument,
                           &result.options.profile_trace_path,
                           &result.error)) {
        return result;
      }
    } else if (argument == "--launch-uri") {
      if (!result.options.launch_request_json.empty()) {
        result.error = "duplicate option: --launch-uri";
        return result;
      }
      if (!ReadOptionValue(argc, argv, &index, argument,
                           &result.options.raw_launch_argument,
                           &result.error)) {
        return result;
      }
      RobloxExperienceLaunchRequest launch_request;
      if (!ParseLaunchLink(result.options.raw_launch_argument,
                           resolve_share_link, &launch_request,
                           &result.error)) {
        result.options.raw_launch_argument.clear();
        result.launch_link_rejected = true;
        return result;
      }
      result.options.launch_request_json = launch_request.canonical_json;
      result.options.launch_argument_index = index;
    } else if (argument == "--launch-request-json") {
      if (!result.options.launch_request_json.empty()) {
        result.error = "duplicate controlled launch request";
        return result;
      }
      std::string document;
      if (!ReadOptionValue(argc, argv, &index, argument, &document,
                           &result.error)) {
        return result;
      }
      RobloxExperienceLaunchRequest launch_request;
      const Status launch_status =
          ParseRobloxExperienceLaunchJson(document, &launch_request);
      if (!launch_status.ok()) {
        result.error = "invalid controlled launch request";
        return result;
      }
      result.options.raw_launch_argument = std::move(document);
      result.options.launch_request_json = launch_request.canonical_json;
      result.options.launch_argument_index = index;
    } else if (!argument.empty() && argument.front() != '-' &&
               result.options.launch_request_json.empty()) {
      if (!HasRobloxScheme(argument)) {
        result.error = "unknown argument";
        return result;
      }
      RobloxExperienceLaunchRequest launch_request;
      if (!ParseLaunchLink(argument, resolve_share_link, &launch_request,
                           &result.error)) {
        result.launch_link_rejected = true;
        return result;
      }
      result.options.raw_launch_argument = argument;
      result.options.launch_request_json = launch_request.canonical_json;
      result.options.launch_argument_index = index;
    } else {
      result.error = !argument.empty() && argument.front() != '-'
                         ? "unknown argument"
                         : "unknown option: " + argument;
      return result;
    }
  }
  if (result.options.mode == CommandMode::kSettings && argc != 2) {
    result.error = "--settings must be used on its own";
    return result;
  }
  if (result.options.mode == CommandMode::kShowLocation && argc != 2) {
    result.error = "--show-location must be used on its own";
    return result;
  }
  if (result.options.force_run_latest &&
      (!result.options.roblox_library_path.empty() ||
       result.options.window_mode != WindowMode::kUnspecified ||
       !result.options.graphics_backend.empty() ||
       result.options.vr_enabled.has_value() ||
       result.options.allow_unverified_build ||
       !result.options.launch_request_json.empty())) {
    result.error = "--force-run-latest must be used on its own";
  }
  return result;
}

void ScrubCommandLineLaunchArguments(CommandLineOptions* options, int argc,
                                     char* argv[]) {
  if (options == nullptr || options->raw_launch_argument.empty()) return;
  const int argument_index = options->launch_argument_index;
  if (argv != nullptr && argument_index > 0 && argument_index < argc &&
      argv[argument_index] != nullptr) {
    SecureErase(argv[argument_index], options->raw_launch_argument.size());
  }
  SecureErase(options->raw_launch_argument.data(),
              options->raw_launch_argument.size());
  options->raw_launch_argument.clear();
  SecureErase(options->launch_request_json.data(),
              options->launch_request_json.size());
  options->launch_request_json.clear();
  options->launch_argument_index = -1;
}

bool ApplyCommandLineEnvironment(const CommandLineOptions& options,
                                 std::string* error) {
  if (options.vr_enabled.has_value() &&
      !SetEnvironment("MOCKTAIL_VR_ENABLED", *options.vr_enabled ? "1" : "0",
                      error)) {
    return false;
  }
  if (!options.roblox_library_path.empty() &&
      !SetEnvironment("ROBLOX_LIB_PATH", options.roblox_library_path, error)) {
    return false;
  }
  if (!options.graphics_backend.empty() &&
      !SetEnvironment("MOCKTAIL_GRAPHICS_BACKEND", options.graphics_backend,
                      error)) {
    return false;
  }
  if (!options.profile_trace_path.empty()) {
    // Absolute, so a later working-directory change cannot move the trace.
    std::error_code absolute_error;
    const std::filesystem::path trace_path =
        std::filesystem::absolute(options.profile_trace_path, absolute_error);
    if (absolute_error ||
        !SetEnvironment("MOCKTAIL_PROFILE_TRACE", trace_path.string(),
                        error)) {
      if (error != nullptr && absolute_error) {
        *error = "could not resolve --profile path";
      }
      return false;
    }
  }
  if (options.window_mode == WindowMode::kHeadless) {
    return SetEnvironment("MOCKTAIL_HEADLESS", "1", error);
  }
  if (options.window_mode == WindowMode::kWindowed) {
    return SetEnvironment("MOCKTAIL_HEADLESS", "0", error);
  }
  return true;
}

std::string CommandLineUsage(const std::string& program_name) {
  std::ostringstream usage;
  usage
      << "Usage: " << (program_name.empty() ? "mocktail" : program_name)
      << " [options] [roblox-uri]\n\n"
      << "Normal startup downloads and activates a verified managed "
      << compat::kGuestAbi
      << " Roblox payload automatically.\n\n"
      << "Options:\n"
      << "  --roblox-lib <path>      Development override for a specific "
      << compat::kGuestAbi << " libroblox.so\n"
      << "  --headless               Run without creating an SDL window\n"
      << "  --windowed               Force windowed startup (default)\n"
      << "  -vr / --vr / --no-vr     Launch Roblox via OpenXR (WiVRn) or "
         "disable vr.enabled\n"
      << "                          VR builds enable VR by default; use --no-vr to opt out.\n"
      << "  --graphics <backend>     direct-vulkan | opengl | system | "
         "angle-vulkan (default: direct-vulkan)\n"
      << "  --allow-unverified-build Run a known but unverified Build-ID "
         "profile\n"
      << "  --force-run-latest       Download and run the provider latest once "
         "without approval; it is not activated\n"
      << "  --launch-uri <uri>       Join from a roblox: or roblox-player: "
         "website link\n"
      << "  --profile <file>         Write a Chrome trace of Vulkan adapter "
         "work for ui.perfetto.dev\n"
      << "  --settings               Open the launcher on its settings\n"
      << "  --show-location          Show the server location in the running "
         "game again\n"
      << "  --play                   Start the game without the launcher\n"
      << "  --version                Show the version and exit\n"
      << "  --help, -h               Show this help\n\n"
      << "Auth:\n"
      << "  When no saved Roblox session is found, Roblox's welcome screen "
         "opens with the native sign-in flow.\n"
      << "  Set MOCKTAIL_NATIVE_LOGIN=0 to use the optional WebView sign-in "
         "window.\n"
      << "  Roblox may still open a WebView for required verification "
         "challenges.\n"
      << "  New credentials are stored privately.\n\n"
      << "Additional runtime options are available as MOCKTAIL_* environment "
         "variables.\n";
  return usage.str();
}

}  // namespace runtime
}  // namespace mocktail
