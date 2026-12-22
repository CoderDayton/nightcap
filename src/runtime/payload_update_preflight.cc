#include "runtime/payload_update_preflight.h"

#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

#include <array>
#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstddef>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "runtime/helper_environment.h"
#include "runtime/https_json.h"
#include "runtime/runtime_config_file.h"

extern char** environ;

#ifndef MOCKTAIL_INSTALL_LIBDIR
#define MOCKTAIL_INSTALL_LIBDIR "lib"
#endif

namespace mocktail {
namespace runtime {
namespace {

constexpr char kProgressFinishedPacket = 'S';
constexpr std::chrono::milliseconds kFirstBackgroundUpdateDelay =
    std::chrono::minutes(2);
constexpr int kBackgroundUpdateNice = 10;
// ioprio_set(2) values; glibc ships no header for them.
constexpr int kIoprioWhoProcess = 1;
constexpr int kIoprioLowestBestEffort = (2 << 13) | 7;

bool Enabled(const Environment& environment, std::string_view name) {
  const auto value = environment.Get(name);
  return value.has_value() && !value->empty() && *value != "0";
}

bool HasDisplay(const Environment& environment) {
  return environment.HasNonEmpty("DISPLAY") ||
         environment.HasNonEmpty("WAYLAND_DISPLAY");
}

bool IsExecutableRegularFile(const std::filesystem::path& path) {
  std::error_code error;
  return std::filesystem::is_regular_file(path, error) &&
         !std::filesystem::is_symlink(path, error) &&
         access(path.c_str(), X_OK) == 0;
}

std::filesystem::path UpdateHelper(const Environment& environment) {
  const auto helper_override = environment.Get("MOCKTAIL_UPDATE_HELPER");
  if (helper_override.has_value()) {
    const std::filesystem::path helper(*helper_override);
    if (helper.is_absolute() && IsExecutableRegularFile(helper)) {
      return helper;
    }
    return {};
  }

  const auto project_override = environment.Get("MOCKTAIL_PROJECT_ROOT");
  if (project_override.has_value()) {
    const std::filesystem::path root(*project_override);
    if (!root.is_absolute()) {
      return {};
    }
    for (const std::filesystem::path& helper :
         {root / "build" / "mocktail_updater",
          root / "bin" / "mocktail_updater"}) {
      if (IsExecutableRegularFile(helper)) {
        return helper;
      }
    }
    return {};
  }

  std::error_code error;
  const std::filesystem::path executable =
      std::filesystem::read_symlink("/proc/self/exe", error);
  if (error || executable.empty()) {
    return {};
  }
  const std::filesystem::path executable_dir = executable.parent_path();
  const std::vector<std::filesystem::path> candidates = {
      executable_dir / "mocktail_updater",
      executable_dir.parent_path() / "libexec" / "mocktail" /
          "mocktail_updater",
      executable_dir.parent_path() / MOCKTAIL_INSTALL_LIBDIR / "mocktail" /
          "mocktail_updater",
  };
  for (const std::filesystem::path& candidate : candidates) {
    if (IsExecutableRegularFile(candidate)) {
      return candidate;
    }
  }
  return {};
}

std::filesystem::path ProgressHelper(const Environment& environment) {
  const auto helper_override =
      environment.Get("MOCKTAIL_UPDATE_PROGRESS_HELPER");
  if (helper_override.has_value()) {
    const std::filesystem::path helper(*helper_override);
    return helper.is_absolute() && IsExecutableRegularFile(helper)
               ? helper
               : std::filesystem::path{};
  }

  std::error_code error;
  const std::filesystem::path executable =
      std::filesystem::read_symlink("/proc/self/exe", error);
  if (error || executable.empty()) {
    return {};
  }
  const std::filesystem::path helper =
      executable.parent_path() / "mocktail_failure_dialog";
  return IsExecutableRegularFile(helper) ? helper : std::filesystem::path{};
}

void WaitForProcess(pid_t process) {
  if (process <= 0) {
    return;
  }
  while (waitpid(process, nullptr, 0) < 0 && errno == EINTR) {
  }
}

class UpdateProgressMonitor final {
 public:
  UpdateProgressMonitor() = default;
  ~UpdateProgressMonitor() { Finish(); }

  UpdateProgressMonitor(const UpdateProgressMonitor&) = delete;
  UpdateProgressMonitor& operator=(const UpdateProgressMonitor&) = delete;

  static UpdateProgressMonitor Start(const Environment& environment) {
    if (Enabled(environment, "MOCKTAIL_DISABLE_UPDATE_PROGRESS") ||
        Enabled(environment, "MOCKTAIL_DISABLE_FAILURE_DIALOG") ||
        Enabled(environment, "MOCKTAIL_ISOLATED_CANARY") ||
        Enabled(environment, "MOCKTAIL_HEADLESS") || !HasDisplay(environment)) {
      return {};
    }
    const std::filesystem::path helper = ProgressHelper(environment);
    if (helper.empty()) {
      return {};
    }

    int sockets[2] = {-1, -1};
    if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, sockets) != 0) {
      return {};
    }
    if (sockets[0] <= STDERR_FILENO) {
      const int descriptor =
          fcntl(sockets[0], F_DUPFD_CLOEXEC, STDERR_FILENO + 1);
      close(sockets[0]);
      if (descriptor < 0) {
        close(sockets[1]);
        return {};
      }
      sockets[0] = descriptor;
    }
    posix_spawn_file_actions_t actions;
    if (posix_spawn_file_actions_init(&actions) != 0) {
      close(sockets[0]);
      close(sockets[1]);
      return {};
    }
    int action_status = 0;
    if (sockets[1] != STDIN_FILENO) {
      action_status =
          posix_spawn_file_actions_adddup2(&actions, sockets[1], STDIN_FILENO);
    }
    if (action_status == 0) {
      action_status = posix_spawn_file_actions_addclose(&actions, sockets[0]);
    }
    if (action_status == 0 && sockets[1] != STDIN_FILENO) {
      action_status = posix_spawn_file_actions_addclose(&actions, sockets[1]);
    }

    std::string helper_string = helper.string();
    char progress_option[] = "--progress-monitor";
    char* arguments[] = {helper_string.data(), progress_option, nullptr};
    pid_t child = -1;
    int spawn_status = action_status;
    if (spawn_status == 0) {
      const auto child_environment = BuildHelperEnvironment(environ);
      spawn_status = posix_spawn(&child, helper.c_str(), &actions, nullptr,
                                 arguments, child_environment.data());
    }
    posix_spawn_file_actions_destroy(&actions);
    close(sockets[1]);
    if (spawn_status != 0) {
      close(sockets[0]);
      return {};
    }
    return UpdateProgressMonitor(sockets[0], child);
  }

  bool active() const { return socket_ >= 0; }
  int socket() const { return socket_; }

 private:
  UpdateProgressMonitor(int socket, pid_t process)
      : socket_(socket), process_(process) {}

  void Finish() {
    if (!active()) {
      return;
    }
    (void)send(socket_, &kProgressFinishedPacket,
               sizeof(kProgressFinishedPacket), MSG_NOSIGNAL);
    (void)shutdown(socket_, SHUT_RDWR);
    close(socket_);
    socket_ = -1;
    WaitForProcess(process_);
    process_ = -1;
  }

  int socket_ = -1;
  pid_t process_ = -1;
};

bool IsEnvironmentEntry(std::string_view entry, std::string_view name) {
  return entry.size() > name.size() && entry[name.size()] == '=' &&
         entry.substr(0, name.size()) == name;
}

bool IsOverriddenEnvironmentEntry(
    std::string_view entry,
    const std::vector<std::pair<std::string_view, std::filesystem::path>>&
        overrides) {
  for (const auto& [name, ignored] : overrides) {
    if (IsEnvironmentEntry(entry, name)) {
      return true;
    }
  }
  return false;
}

// The updater runs as a separate process, so the reason it failed ("api.
// pureapk.com request returned status 503") only ever reached the session log.
// Relay its stderr verbatim and keep the last failure it reported, so the
// launcher can tell the user what actually went wrong.
class UpdaterStderrRelay final {
 public:
  UpdaterStderrRelay() {
    if (pipe2(descriptors_, O_CLOEXEC) != 0) {
      descriptors_[0] = -1;
      descriptors_[1] = -1;
    }
  }

  ~UpdaterStderrRelay() {
    CloseDescriptor(&descriptors_[0]);
    CloseWrite();
  }

  UpdaterStderrRelay(const UpdaterStderrRelay&) = delete;
  UpdaterStderrRelay& operator=(const UpdaterStderrRelay&) = delete;

  bool active() const { return descriptors_[0] >= 0; }
  int write_descriptor() const { return descriptors_[1]; }
  void CloseWrite() { CloseDescriptor(&descriptors_[1]); }
  const std::string& failure() const { return failure_; }

  // Must run before waitpid: a child that fills the pipe blocks until it is
  // drained, and waiting first would deadlock the launcher.
  void Drain() {
    if (!active()) {
      return;
    }
    std::string pending;
    std::array<char, 4096> buffer{};
    while (true) {
      const ssize_t received =
          read(descriptors_[0], buffer.data(), buffer.size());
      if (received < 0 && errno == EINTR) {
        continue;
      }
      if (received <= 0) {
        break;
      }
      const auto bytes = static_cast<std::size_t>(received);
      WriteAll(buffer.data(), bytes);
      pending.append(buffer.data(), bytes);
      for (std::size_t end = pending.find('\n'); end != std::string::npos;
           end = pending.find('\n')) {
        RecordLine(std::string_view(pending).substr(0, end));
        pending.erase(0, end + 1);
      }
    }
    RecordLine(pending);
    CloseDescriptor(&descriptors_[0]);
  }

 private:
  // An Adwaita alert dialog stays readable well below the packet limit.
  static constexpr std::size_t kMaximumFailureBytes = 400;

  static void CloseDescriptor(int* descriptor) {
    if (*descriptor >= 0) {
      close(*descriptor);
      *descriptor = -1;
    }
  }

  static void WriteAll(const char* data, std::size_t bytes) {
    std::size_t offset = 0;
    while (offset < bytes) {
      const ssize_t written =
          write(STDERR_FILENO, data + offset, bytes - offset);
      if (written < 0 && errno == EINTR) {
        continue;
      }
      if (written <= 0) {
        return;
      }
      offset += static_cast<std::size_t>(written);
    }
  }

  // A message cut mid-codepoint fails UTF-8 validation in the dialog helper
  // and would be replaced by the generic text.
  static std::string_view TrimToCharacterBoundary(std::string_view text) {
    if (text.size() <= kMaximumFailureBytes) {
      return text;
    }
    std::size_t size = kMaximumFailureBytes;
    while (size > 0 &&
           (static_cast<unsigned char>(text[size]) & 0xC0U) == 0x80U) {
      --size;
    }
    return text.substr(0, size);
  }

  void RecordLine(std::string_view line) {
    constexpr std::string_view kPrefix = "[native-updater] ";
    constexpr std::string_view kWarningPrefix = "warning: ";
    if (line.size() <= kPrefix.size() ||
        line.substr(0, kPrefix.size()) != kPrefix) {
      return;
    }
    const std::string_view detail = line.substr(kPrefix.size());
    if (detail.substr(0, kWarningPrefix.size()) == kWarningPrefix) {
      return;
    }
    failure_.assign(TrimToCharacterBoundary(detail));
  }

  int descriptors_[2] = {-1, -1};
  std::string failure_;
};

std::vector<std::string> ChildEnvironment(const RuntimePaths& paths,
                                          int progress_descriptor = -1) {
  const std::vector<std::pair<std::string_view, std::filesystem::path>>
      overrides = {
          {"MOCKTAIL_CONFIG_FILE", paths.config_file()},
          {"MOCKTAIL_CONFIG_ROOT", paths.config_root()},
          {"MOCKTAIL_DATA_ROOT", paths.data_root()},
          {"MOCKTAIL_CACHE_ROOT", paths.cache_root()},
          {"MOCKTAIL_STATE_ROOT", paths.state_root()},
      };
  std::vector<std::string> child_environment;
  for (char** entry = environ; entry != nullptr && *entry != nullptr; ++entry) {
    if (!IsOverriddenEnvironmentEntry(*entry, overrides) &&
        !IsEnvironmentEntry(*entry, "MOCKTAIL_UPDATE_PROGRESS_FD")) {
      child_environment.emplace_back(*entry);
    }
  }
  for (const auto& [name, value] : overrides) {
    child_environment.emplace_back(std::string(name) + "=" + value.string());
  }
  if (progress_descriptor >= 0) {
    child_environment.emplace_back("MOCKTAIL_UPDATE_PROGRESS_FD=" +
                                   std::to_string(progress_descriptor));
  }
  return child_environment;
}

bool StripPrefix(std::string_view* text, std::string_view prefix) {
  if (text->substr(0, prefix.size()) != prefix) return false;
  text->remove_prefix(prefix.size());
  return true;
}

std::string Sentence(std::string text) {
  if (!text.empty() && text[0] >= 'a' && text[0] <= 'z') {
    text[0] = static_cast<char>(text[0] - 'a' + 'A');
  }
  return text;
}

struct UpdaterRun {
  std::string error;
  std::string details;
  // It ran and exited unsuccessfully, as opposed to never running.
  bool failed = false;
};

// Runs `helper <command>`, relaying its stderr and keeping its last failure;
// `output`, when given, receives its stdout. `extra` entries are added to the
// child's environment.
UpdaterRun RunUpdater(const Environment& environment, const RuntimePaths& paths,
                      const std::filesystem::path& helper,
                      const std::vector<std::string>& command,
                      bool show_progress, std::string_view name,
                      std::string* output,
                      const std::vector<std::string>& extra = {});

}  // namespace

std::string DescribeUpdateFailure(std::string_view details) {
  constexpr std::string_view kNotPrepared = " could not be prepared: ";
  constexpr std::string_view kFaq = " in the FAQ";
  StripPrefix(&details, "no Roblox payload could be installed; ");
  const std::size_t prepared = details.find(kNotPrepared);
  if (details.substr(0, 7) == "Roblox " && prepared != std::string_view::npos) {
    details.remove_prefix(prepared + kNotPrepared.size());
  }
  StripPrefix(&details, "apk-pure: ");
  const std::size_t hint = details.rfind("; ");
  if (hint == std::string_view::npos || details.size() < kFaq.size() ||
      details.substr(details.size() - kFaq.size()) != kFaq) {
    return Sentence(std::string(details));
  }
  return Sentence(std::string(details.substr(hint + 2))) +
         ".\n\nDetails: " + std::string(details.substr(0, hint));
}

PayloadUpdatePreflightResult RunPayloadUpdatePreflight(
    const Environment& environment, const RuntimePaths& paths,
    bool force_run_latest, bool install_waiting) {
  PayloadUpdatePreflightResult result;
  if (!force_run_latest &&
      (Enabled(environment, "MOCKTAIL_SKIP_UPDATE_CHECK") ||
       environment.HasNonEmpty("ROBLOX_LIB_PATH"))) {
    return result;
  }

  const std::filesystem::path helper = UpdateHelper(environment);
  if (helper.empty()) {
    if (force_run_latest ||
        environment.HasNonEmpty("MOCKTAIL_RUNTIME_LIBRARY_DIR")) {
      result.error = "cannot locate the Mocktail update helper";
    }
    return result;
  }

  result.attempted = true;
  std::vector<std::string> command = {
      "update", force_run_latest ? "--force-run-latest" : "--startup-preflight"};
  if (install_waiting && !force_run_latest) command.emplace_back("--install-waiting");
  const UpdaterRun run = RunUpdater(environment, paths, helper, command, true,
                                    "Roblox update preflight", nullptr);
  result.error = run.error;
  result.details = run.details;
  if (run.failed) {
    result.error = force_run_latest ? "forced latest Roblox run failed"
                                     : "Roblox update preflight failed";
  }
  return result;
}

bool RobloxUpdateChecksOff(const Environment& environment) {
  return Enabled(environment, "MOCKTAIL_SKIP_UPDATE_CHECK") ||
         environment.HasNonEmpty("ROBLOX_LIB_PATH");
}

LatestRoblox CheckLatestRoblox(const Environment& environment,
                               const RuntimePaths& paths) {
  if (RobloxUpdateChecksOff(environment)) return {};
  const std::filesystem::path helper = UpdateHelper(environment);
  if (helper.empty()) return {};
  std::string output;
  const UpdaterRun run = RunUpdater(environment, paths, helper, {"check-latest"},
                                    false, "Roblox update check", &output);
  LatestRoblox latest;
  std::istringstream line(output);
  if (!run.error.empty() ||
      !(line >> latest.version_name >> latest.version_code)) {
    return {};
  }
  return latest;
}

PayloadUpdatePreflightResult RunRobloxUpdate(const Environment& environment,
                                             const RuntimePaths& paths) {
  PayloadUpdatePreflightResult result;
  const std::filesystem::path helper = UpdateHelper(environment);
  if (helper.empty()) {
    result.error = "cannot locate the Mocktail update helper";
    return result;
  }
  result.attempted = true;
  // The launcher opens before the game exports its backend; the test launch
  // needs the configured one.
  std::vector<std::string> extra;
  if (!environment.HasNonEmpty("MOCKTAIL_GRAPHICS_BACKEND")) {
    const RuntimeConfigLoadResult config =
        LoadRuntimeConfig(environment, paths.config_file());
    if (config && !config.config.graphics_backend_name().empty()) {
      extra.push_back("MOCKTAIL_GRAPHICS_BACKEND=" +
                      config.config.graphics_backend_name());
    }
  }
  const UpdaterRun run = RunUpdater(environment, paths, helper, {"update"},
                                    false, "Roblox update", nullptr, extra);
  result.error = run.error;
  result.details = run.details;
  if (run.failed) result.error = "Roblox update failed";
  return result;
}

namespace {

UpdaterRun RunUpdater(const Environment& environment, const RuntimePaths& paths,
                      const std::filesystem::path& helper,
                      const std::vector<std::string>& command,
                      bool show_progress, std::string_view name,
                      std::string* output,
                      const std::vector<std::string>& extra) {
  UpdaterRun result;
  std::vector<std::string> argument_storage = {helper.string()};
  argument_storage.insert(argument_storage.end(), command.begin(),
                          command.end());
  std::vector<char*> arguments;
  for (std::string& argument : argument_storage) {
    arguments.push_back(argument.data());
  }
  arguments.push_back(nullptr);
  UpdateProgressMonitor progress = show_progress
                                       ? UpdateProgressMonitor::Start(environment)
                                       : UpdateProgressMonitor();
  int output_pipe[2] = {-1, -1};
  if (output != nullptr && pipe2(output_pipe, O_CLOEXEC) != 0) {
    result.error = "cannot capture the " + std::string(name) +
                   " output: " + std::strerror(errno);
    return result;
  }
  const auto close_output = [&output_pipe] {
    for (int& descriptor : output_pipe) {
      if (descriptor >= 0) close(descriptor);
      descriptor = -1;
    }
  };
  std::vector<std::string> child_environment =
      ChildEnvironment(paths, progress.socket());
  child_environment.insert(child_environment.end(), extra.begin(), extra.end());
  std::vector<char*> child_environment_pointers;
  child_environment_pointers.reserve(child_environment.size() + 1);
  for (std::string& entry : child_environment) {
    child_environment_pointers.push_back(entry.data());
  }
  child_environment_pointers.push_back(nullptr);
  UpdaterStderrRelay stderr_relay;
  posix_spawn_file_actions_t actions;
  bool actions_initialized = false;
  int action_status = 0;
  if (progress.active() || stderr_relay.active()) {
    action_status = posix_spawn_file_actions_init(&actions);
    actions_initialized = action_status == 0;
  }
  if (action_status == 0 && progress.active()) {
    // Same-descriptor spawn dup2 clears FD_CLOEXEC in the child.
    action_status = posix_spawn_file_actions_adddup2(
        &actions, progress.socket(), progress.socket());
  }
  if (action_status == 0 && stderr_relay.active()) {
    action_status = posix_spawn_file_actions_adddup2(
        &actions, stderr_relay.write_descriptor(), STDERR_FILENO);
  }
  if (action_status == 0 && output_pipe[1] >= 0) {
    if (!actions_initialized) {
      action_status = posix_spawn_file_actions_init(&actions);
      actions_initialized = action_status == 0;
    }
    if (action_status == 0) {
      action_status = posix_spawn_file_actions_adddup2(&actions, output_pipe[1],
                                                       STDOUT_FILENO);
    }
  }
  if (action_status != 0) {
    if (actions_initialized) {
      posix_spawn_file_actions_destroy(&actions);
    }
    close_output();
    result.error = "cannot prepare the " + std::string(name) +
                   " channels: " + std::string(std::strerror(action_status));
    return result;
  }
  pid_t child = -1;
  const int spawn_status = posix_spawn(
      &child, helper.c_str(), actions_initialized ? &actions : nullptr, nullptr,
      arguments.data(), child_environment_pointers.data());
  if (actions_initialized) {
    posix_spawn_file_actions_destroy(&actions);
  }
  if (spawn_status != 0) {
    close_output();
    result.error = "cannot start " + std::string(name) + ": " +
                   std::string(std::strerror(spawn_status));
    return result;
  }

  // The child owns the write end now; the relay must observe end-of-file.
  stderr_relay.CloseWrite();
  stderr_relay.Drain();
  // Read after stderr: the output is one short line, far below a pipe buffer.
  if (output_pipe[1] >= 0) {
    close(output_pipe[1]);
    output_pipe[1] = -1;
    std::array<char, 4096> buffer{};
    for (;;) {
      const ssize_t received = read(output_pipe[0], buffer.data(), buffer.size());
      if (received < 0 && errno == EINTR) continue;
      if (received <= 0 || output->size() > 65536) break;
      output->append(buffer.data(), static_cast<std::size_t>(received));
    }
  }
  close_output();

  int child_status = 0;
  while (waitpid(child, &child_status, 0) < 0) {
    if (errno == EINTR) {
      continue;
    }
    result.error = "cannot wait for " + std::string(name) + ": " +
                   std::string(std::strerror(errno));
    return result;
  }
  if (!WIFEXITED(child_status) || WEXITSTATUS(child_status) != 0) {
    result.failed = true;
    result.error = std::string(name) + " failed";
    result.details = stderr_relay.failure();
    if (WIFSIGNALED(child_status)) {
      const int signal_number = WTERMSIG(child_status);
      const std::string killed = "the updater was killed by signal " +
                                 std::to_string(signal_number) + " (" +
                                 strsignal(signal_number) + ")";
      // A last progress message is not the reason it died.
      result.details = result.details.empty()
                           ? killed + " before it reported a reason"
                           : result.details + "; then " + killed;
    } else if (result.details.empty()) {
      result.details = "the updater exited with status " +
                       std::to_string(WEXITSTATUS(child_status)) +
                       " without reporting a reason";
    }
  }
  return result;
}

}  // namespace

std::string ReadRobloxUpgradeAction(const nlohmann::json& reply) {
  if (!reply.is_object()) return {};
  const auto data = reply.find("data");
  if (data == reply.end() || !data->is_object()) return {};
  const auto action = data->find("UpgradeAction");
  if (action == data->end() || !action->is_string()) return {};
  return action->get<std::string>();
}

std::string QueryRobloxUpgradeAction(const std::string& version_name,
                                     const std::atomic<bool>* cancel) {
  if (version_name.empty() ||
      version_name.find_first_not_of("0123456789.") != std::string::npos)
    return {};
  const auto reply = GetHttpsJson(
      "https://clientsettings.roblox.com/v1/mobile-client-version"
      "?appVersion=AppAndroidV" +
          version_name,
      cancel);
  return reply ? ReadRobloxUpgradeAction(*reply) : std::string();
}

std::string ActiveVersionName(const RuntimePaths& paths) {
  std::ifstream input(paths.active_payload_manifest());
  const auto manifest = nlohmann::json::parse(input, nullptr, false);
  if (!manifest.is_object()) return {};
  const auto version = manifest.find("version_name");
  return version != manifest.end() && version->is_string()
             ? version->get<std::string>()
             : std::string();
}

NightcapUpdateNeed AssessNightcapUpdateNeed(const RuntimePaths& paths,
                                            std::string_view runtime_build_id,
                                            const UpgradeActionQuery& ask_roblox) {
  NightcapUpdateNeed need;
  std::ifstream state_input(paths.data_root() / "update.json");
  const auto state = nlohmann::json::parse(state_input, nullptr, false);
  std::ifstream active_input(paths.active_payload_manifest());
  const auto active = nlohmann::json::parse(active_input, nullptr, false);
  if (!state.is_object() || !active.is_object() || runtime_build_id.empty() ||
      !ask_roblox) {
    return need;
  }
  const auto rejected = state.find("latest_rejected");
  if (rejected == state.end() || !rejected->is_object()) return need;
  const auto text = [](const nlohmann::json& object, const char* key) {
    const auto it = object.find(key);
    return it != object.end() && it->is_string() ? it->get<std::string>()
                                                 : std::string();
  };
  const auto code = [](const nlohmann::json& object) {
    const auto it = object.find("version_code");
    return it != object.end() && it->is_number_unsigned()
               ? it->get<std::uint64_t>()
               : std::uint64_t{0};
  };
  need.installed_roblox = text(active, "version_name");
  need.newest_roblox = text(*rejected, "version_name");
  if (text(*rejected, "runtime_build_id") != runtime_build_id ||
      code(*rejected) <= code(active) || need.installed_roblox.empty()) {
    return need;
  }
  need.required = ask_roblox(need.installed_roblox, nullptr) == "Required";
  return need;
}

NightcapUpdaterStatus ReadNightcapUpdaterStatus(const Environment& environment,
                                                const RuntimePaths& paths,
                                                NightcapCheck check) {
  NightcapUpdaterStatus status;
  const std::filesystem::path helper = UpdateHelper(environment);
  if (helper.empty()) {
    status.error = "cannot locate the Mocktail update helper";
    return status;
  }
  std::vector<std::string> command = {"nightcap", "status"};
  if (check == NightcapCheck::kOffline) command.emplace_back("--offline");
  if (check == NightcapCheck::kForce) command.emplace_back("--force");
  std::string output;
  const UpdaterRun run = RunUpdater(environment, paths, helper, command, false,
                                    "Nightcap update check", &output);
  if (!run.error.empty()) {
    status.error = run.details.empty() ? run.error : run.details;
    return status;
  }
  const auto json = nlohmann::json::parse(output, nullptr, false);
  if (!json.is_object()) {
    status.error = "the Nightcap update check gave no answer";
    return status;
  }
  const auto text = [&json](const char* key) {
    const auto it = json.find(key);
    return it != json.end() && it->is_string() ? it->get<std::string>()
                                               : std::string();
  };
  const auto flag = [&json](const char* key) {
    const auto it = json.find(key);
    return it != json.end() && it->is_boolean() && it->get<bool>();
  };
  status.installed = text("installed");
  status.installed_pending = text("installed_pending");
  status.newer = flag("newer");
  status.can_install = flag("can_install");
  status.kind = text("kind");
  status.latest = text("latest");
  status.command = text("command");
  status.note = text("note");
  return status;
}

PayloadUpdatePreflightResult RunNightcapInstall(const Environment& environment,
                                                const RuntimePaths& paths) {
  PayloadUpdatePreflightResult result;
  const std::filesystem::path helper = UpdateHelper(environment);
  if (helper.empty()) {
    result.error = "cannot locate the Mocktail update helper";
    return result;
  }
  result.attempted = true;
  const UpdaterRun run = RunUpdater(environment, paths, helper,
                                    {"nightcap", "install"}, true,
                                    "Nightcap update", nullptr);
  result.error = run.error;
  result.details = run.details;
  return result;
}

BackgroundPayloadUpdate::~BackgroundPayloadUpdate() { Stop(); }

void BackgroundPayloadUpdate::Start(const Environment& environment,
                                    const RuntimePaths& paths,
                                    std::chrono::milliseconds interval,
                                    UpgradeActionQuery ask_roblox) {
  if (worker_.joinable() || interval.count() <= 0 ||
      Enabled(environment, "MOCKTAIL_SKIP_UPDATE_CHECK") ||
      Enabled(environment, "MOCKTAIL_ISOLATED_CANARY") ||
      environment.HasNonEmpty("ROBLOX_LIB_PATH"))
    return;
  const auto helper = UpdateHelper(environment);
  if (helper.empty()) return;
  auto child_environment = ChildEnvironment(paths);
  child_environment.emplace_back("MOCKTAIL_UPDATE_PARENT_PID=" +
                                 std::to_string(getpid()));
  const std::string version_name =
      ask_roblox ? ActiveVersionName(paths) : std::string();
  stopped_ = false;
  cancel_ = false;
  worker_ =
      std::thread([this, helper, interval, version_name,
                   ask_roblox = std::move(ask_roblox),
                   child_environment = std::move(child_environment)]() mutable {
        std::vector<char*> environment_pointers;
        for (auto& entry : child_environment)
          environment_pointers.push_back(entry.data());
        environment_pointers.push_back(nullptr);
        std::string executable = helper.string();
        char update[] = "update";
        char download_only[] = "--download-only";
        char* arguments[] = {executable.data(), update, download_only, nullptr};
        // Ignored signals and the mask survive exec; Stop() relies on SIGTERM.
        posix_spawnattr_t attributes;
        const bool attributes_ready = posix_spawnattr_init(&attributes) == 0;
        if (attributes_ready) {
          sigset_t all;
          sigset_t none;
          sigfillset(&all);
          sigemptyset(&none);
          posix_spawnattr_setsigdefault(&attributes, &all);
          posix_spawnattr_setsigmask(&attributes, &none);
          posix_spawnattr_setflags(&attributes,
                                   POSIX_SPAWN_SETSIGDEF | POSIX_SPAWN_SETSIGMASK);
        }
        // A thread's nice value and I/O priority pass to the children it
        // spawns, so the download never competes with the game it started in.
        const auto thread = static_cast<int>(syscall(SYS_gettid));
        errno = 0;
        const int nice = getpriority(PRIO_PROCESS, thread);
        if (errno == 0) {
          (void)setpriority(PRIO_PROCESS, thread,
                            std::min(nice + kBackgroundUpdateNice, 19));
        }
        (void)syscall(SYS_ioprio_set, kIoprioWhoProcess, thread,
                      kIoprioLowestBestEffort);
        // Past most game joins, so a release found then is ready to install.
        auto delay = std::min(interval, kFirstBackgroundUpdateDelay);
        bool roblox_urgent = false;
        if (!version_name.empty()) {
          const std::string action = ask_roblox(version_name, &cancel_);
          if (action == "Required" || action == "Recommended") {
            delay = std::chrono::milliseconds(0);
            roblox_urgent = true;
            std::fprintf(stderr,
                         "  [update] Roblox marks %s as %s; checking for an "
                         "update now\n",
                         version_name.c_str(), action.c_str());
          } else {
            std::fprintf(stderr,
                         "  [update] Roblox marks %s as %s; first check in "
                         "%lld s\n",
                         version_name.c_str(),
                         action.empty() ? "unknown" : action.c_str(),
                         static_cast<long long>(
                             std::chrono::duration_cast<std::chrono::seconds>(
                                 delay)
                                 .count()));
          }
        }
        char nightcap[] = "nightcap";
        char automatic[] = "auto";
        char* nightcap_arguments[] = {executable.data(), nightcap, automatic,
                                      nullptr};
        bool nightcap_checked = false;
        bool roblox_checked = false;
        std::unique_lock<std::mutex> lock(mutex_);
        while (!wake_.wait_for(lock, delay, [this] { return stopped_; })) {
          delay = interval;
          // Nightcap's own release, once per launch, next to the first
          // Roblox check: after it when Roblox needs an update, so that
          // download is not held up, and before it otherwise.
          char** run = arguments;
          const char* what = "background check";
          if (!nightcap_checked && roblox_urgent) {
            roblox_urgent = false;
            delay = std::chrono::milliseconds(0);
          } else if (!nightcap_checked) {
            nightcap_checked = true;
            run = nightcap_arguments;
            what = "Nightcap check";
            if (!roblox_checked) delay = std::chrono::milliseconds(0);
          }
          if (run == arguments) roblox_checked = true;
          pid_t process = -1;
          const int status = posix_spawn(
              &process, executable.c_str(), nullptr,
              attributes_ready ? &attributes : nullptr, run,
              environment_pointers.data());
          if (status != 0) continue;
          child_ = process;
          const auto started = std::chrono::steady_clock::now();
          while (child_ > 0) {
            int child_status = 0;
            rusage usage{};
            const pid_t exited = wait4(child_, &child_status, WNOHANG, &usage);
            if (exited == child_) {
              const double seconds =
                  std::chrono::duration<double>(
                      std::chrono::steady_clock::now() - started)
                      .count();
              const double cpu =
                  static_cast<double>(usage.ru_utime.tv_sec +
                                      usage.ru_stime.tv_sec) +
                  static_cast<double>(usage.ru_utime.tv_usec +
                                      usage.ru_stime.tv_usec) /
                      1e6;
              std::fprintf(stderr,
                           "  [update] %s took %.1f s, %.1f s "
                           "CPU, peak %ld MiB, status %d\n",
                           what, seconds, cpu, usage.ru_maxrss / 1024,
                           WIFEXITED(child_status) ? WEXITSTATUS(child_status)
                                                   : -1);
              child_ = -1;
            } else if (exited < 0 && errno == ECHILD) {
              child_ = -1;
            } else {
              wake_.wait_for(lock, std::chrono::milliseconds(50));
            }
          }
        }
        if (attributes_ready) posix_spawnattr_destroy(&attributes);
      });
}

void BackgroundPayloadUpdate::Stop() {
  {
    std::lock_guard<std::mutex> lock(mutex_);
    stopped_ = true;
    cancel_ = true;
    if (child_ > 0) kill(child_, SIGTERM);
  }
  wake_.notify_all();
  if (worker_.joinable()) worker_.join();
}

}  // namespace runtime
}  // namespace mocktail
