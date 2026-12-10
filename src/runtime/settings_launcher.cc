#include "runtime/settings_launcher.h"

#include <fcntl.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

#include "runtime/helper_program.h"
#include "runtime/launcher.h"

namespace mocktail {
namespace runtime {

std::filesystem::path FindSettingsWindow(const Environment& environment) {
  return FindHelperProgram(environment, "MOCKTAIL_SETTINGS_HELPER",
                           "mocktail_settings");
}

bool ExecSettingsWindow(const Environment& environment, std::string* error) {
  const std::filesystem::path helper = FindSettingsWindow(environment);
  if (helper.empty()) {
    *error = "the settings window program (mocktail_settings) is not "
             "installed";
    return false;
  }
  std::string helper_string = helper.string();
  char* arguments[] = {helper_string.data(), nullptr};
  execv(helper.c_str(), arguments);
  *error = "cannot start the settings window: " +
           std::string(std::strerror(errno));
  return false;
}

}  // namespace runtime
}  // namespace mocktail

namespace nightcap::launcher {

std::optional<std::string> RunLauncherWindow(
    const mocktail::runtime::Environment& environment, std::string* error) {
  const std::filesystem::path helper =
      mocktail::runtime::FindSettingsWindow(environment);
  if (helper.empty()) {
    *error = "the settings window program (mocktail_settings) is not "
             "installed";
    return std::nullopt;
  }
  std::string helper_string = helper.string();
  std::string launcher_argument = kLauncherArgument;
  char* arguments[] = {helper_string.data(), launcher_argument.data(), nullptr};
  // Built before fork: the child may only call async-signal-safe functions.
  std::vector<std::string> environment_entries;
  for (char** entry = environ; *entry != nullptr; ++entry) {
    if (std::string_view(*entry).rfind(std::string(kLauncherReplyVariable) + "=", 0) != 0) {
      environment_entries.emplace_back(*entry);
    }
  }
  environment_entries.push_back(std::string(kLauncherReplyVariable) + "=" +
                                std::to_string(kLauncherReplyFd));
  std::vector<char*> child_environment;
  for (std::string& entry : environment_entries) child_environment.push_back(entry.data());
  child_environment.push_back(nullptr);
  int reply[2];
  if (pipe2(reply, O_CLOEXEC) != 0) {
    *error = "cannot open the launcher: " + std::string(std::strerror(errno));
    return std::nullopt;
  }
  const pid_t child = fork();
  if (child < 0) {
    *error = "cannot open the launcher: " + std::string(std::strerror(errno));
    close(reply[0]);
    close(reply[1]);
    return std::nullopt;
  }
  if (child == 0) {
    constexpr int fd = kLauncherReplyFd;
    // dup2 onto itself keeps close-on-exec, so clear it by hand then.
    if (reply[1] == fd ? fcntl(fd, F_SETFD, 0) != 0
                       : dup2(reply[1], fd) != fd) {
      _exit(127);
    }
    execve(helper_string.c_str(), arguments, child_environment.data());
    _exit(127);
  }
  close(reply[1]);
  std::string text;
  char buffer[1024];
  for (;;) {
    const ssize_t length = read(reply[0], buffer, sizeof(buffer));
    if (length < 0 && errno == EINTR) continue;
    if (length <= 0) break;
    // A reply is one short line; more than this is not one.
    if (text.size() < 8192) text.append(buffer, static_cast<std::size_t>(length));
  }
  close(reply[0]);
  int status = 0;
  pid_t waited = -1;
  do {
    waited = waitpid(child, &status, 0);
  } while (waited < 0 && errno == EINTR);
  if (waited < 0) {
    *error = "cannot wait for the launcher: " + std::string(std::strerror(errno));
    return std::nullopt;
  }
  if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
    *error = WIFEXITED(status)
                 ? "the launcher exited with status " +
                       std::to_string(WEXITSTATUS(status))
                 : "the launcher stopped on signal " +
                       std::to_string(WTERMSIG(status));
    return std::nullopt;
  }
  return text;
}

}  // namespace nightcap::launcher
