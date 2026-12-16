#include "plugins/host/launch.h"

#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>
#include <string_view>

namespace nightcap::plugins::host {
namespace {

using Clock = std::chrono::steady_clock;

std::vector<char*> Pointers(const std::vector<std::string>& strings) {
  std::vector<char*> out;
  out.reserve(strings.size() + 1);
  for (const std::string& value : strings) {
    out.push_back(const_cast<char*>(value.c_str()));
  }
  out.push_back(nullptr);
  return out;
}

std::string_view Value(const std::vector<std::string>& environment,
                       std::string_view name) {
  for (const std::string& entry : environment) {
    if (entry.size() > name.size() && entry.compare(0, name.size(), name) == 0 &&
        entry[name.size()] == '=') {
      return std::string_view(entry).substr(name.size() + 1);
    }
  }
  return {};
}

bool Executable(const std::filesystem::path& path) {
  std::error_code error;
  return std::filesystem::is_regular_file(path, error) &&
         access(path.c_str(), X_OK) == 0;
}

std::optional<pid_t> SpawnWith(const std::vector<std::string>& command,
                               const std::vector<std::string>& environment,
                               int stdin_fd, int stdout_fd,
                               std::string* error) {
  posix_spawn_file_actions_t actions;
  posix_spawn_file_actions_init(&actions);
  posix_spawn_file_actions_adddup2(&actions, stdin_fd, 0);
  if (stdout_fd >= 0) posix_spawn_file_actions_adddup2(&actions, stdout_fd, 1);
  posix_spawnattr_t attributes;
  posix_spawnattr_init(&attributes);
  sigset_t none;
  sigemptyset(&none);
  sigset_t defaults;
  sigemptyset(&defaults);
  sigaddset(&defaults, SIGPIPE);
  posix_spawnattr_setsigmask(&attributes, &none);
  posix_spawnattr_setsigdefault(&attributes, &defaults);
  posix_spawnattr_setflags(&attributes,
                           POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSIGDEF);
  auto argv = Pointers(command);
  auto envp = Pointers(environment);
  pid_t pid = -1;
  const int failed = posix_spawn(&pid, command.front().c_str(), &actions,
                                 &attributes, argv.data(), envp.data());
  posix_spawnattr_destroy(&attributes);
  posix_spawn_file_actions_destroy(&actions);
  if (failed != 0) {
    if (error) *error = command.front() + ": " + std::strerror(failed);
    return std::nullopt;
  }
  return pid;
}

}

std::optional<std::filesystem::path> FindOnPath(
    const std::string& name, const std::vector<std::string>& environment) {
  std::string_view path = Value(environment, "PATH");
  if (path.empty()) path = "/usr/local/bin:/usr/bin:/bin";
  std::size_t start = 0;
  while (start <= path.size()) {
    const std::size_t end = path.find(':', start);
    const std::string_view folder = path.substr(start, end - start);
    if (!folder.empty() && folder.front() == '/') {
      const std::filesystem::path candidate =
          std::filesystem::path(std::string(folder)) / name;
      if (Executable(candidate)) return candidate;
    }
    if (end == std::string_view::npos) break;
    start = end + 1;
  }
  return std::nullopt;
}

bool InFlatpak(const std::vector<std::string>& environment) {
  return access("/.flatpak-info", F_OK) == 0 ||
         !Value(environment, "FLATPAK_ID").empty();
}

std::vector<std::string> BwrapCommand(const std::filesystem::path& bwrap,
                                      const std::filesystem::path& helper) {
  std::vector<std::string> command = {
      bwrap.string(), "--unshare-all", "--die-with-parent", "--new-session",
      "--cap-drop", "ALL", "--ro-bind", "/usr", "/usr",
      "--tmpfs", "/tmp"};
  for (const char* link : {"/lib", "/lib64", "/lib32", "/bin"}) {
    command.insert(command.end(), {"--ro-bind-try", link, link});
  }
  command.insert(command.end(), {"--ro-bind-try", "/etc/ld.so.cache",
                                 "/etc/ld.so.cache"});
  // A helper outside /usr brings its folder; an AppImage brings its mount,
  // where its libraries live.
  std::error_code error;
  const std::filesystem::path real =
      std::filesystem::canonical(helper, error);
  const std::string text = (error ? helper : real).string();
  std::filesystem::path bound = (error ? helper : real).parent_path();
  const std::size_t mount = text.find("/.mount_");
  if (mount != std::string::npos) {
    const std::size_t end = text.find('/', mount + 1);
    bound = text.substr(0, end);
  }
  if (bound.string().rfind("/usr/", 0) != 0) {
    command.insert(command.end(),
                   {"--ro-bind", bound.string(), bound.string()});
  }
  command.insert(command.end(), {"--chdir", "/", "--", text});
  return command;
}

std::optional<Child> Spawn(const std::vector<std::string>& command,
                           const std::vector<std::string>& environment,
                           std::string* error) {
  int pair[2];
  if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, pair) != 0) {
    if (error) *error = std::string("socketpair: ") + std::strerror(errno);
    return std::nullopt;
  }
  const auto pid = SpawnWith(command, environment, pair[1], -1, error);
  close(pair[1]);
  if (!pid) {
    close(pair[0]);
    return std::nullopt;
  }
  return Child{*pid, pair[0]};
}

bool Probe(std::vector<std::string> command,
           const std::vector<std::string>& environment,
           std::chrono::milliseconds timeout, std::string* error,
           const ProbeCancel& cancel) {
  command.push_back("--probe");
  int output[2];
  if (pipe2(output, O_CLOEXEC) != 0) {
    if (error) *error = std::string("pipe: ") + std::strerror(errno);
    return false;
  }
  const int null_fd = open("/dev/null", O_RDONLY | O_CLOEXEC);
  const auto pid = SpawnWith(command, environment,
                             null_fd >= 0 ? null_fd : output[0], output[1],
                             error);
  if (null_fd >= 0) close(null_fd);
  close(output[1]);
  if (!pid) {
    close(output[0]);
    return false;
  }
  std::string said;
  bool cancelled = false;
  const Clock::time_point until = Clock::now() + timeout;
  for (;;) {
    const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(
        until - Clock::now());
    if (left.count() <= 0) break;
    pollfd watched[2] = {{output[0], POLLIN, 0}, {cancel.fd, POLLIN, 0}};
    const int ready =
        poll(watched, cancel.fd >= 0 ? 2 : 1, static_cast<int>(left.count()));
    if (ready < 0 && errno != EINTR) break;
    if (ready <= 0) continue;
    if (cancel.fd >= 0 && (watched[1].revents & POLLIN) != 0) {
      // One read: the descriptor may be blocking.
      char drain[256];
      [[maybe_unused]] const ssize_t drained =
          read(cancel.fd, drain, sizeof(drain));
      if (cancel.requested && cancel.requested()) {
        cancelled = true;
        break;
      }
    }
    if ((watched[0].revents & (POLLIN | POLLHUP)) == 0) continue;
    char buffer[64];
    const ssize_t got = read(output[0], buffer, sizeof(buffer));
    if (got <= 0) break;
    said.append(buffer, static_cast<std::size_t>(got));
  }
  close(output[0]);
  EndChild(*pid, std::chrono::milliseconds(0));
  if (cancelled) {
    if (error) *error = "cancelled";
    return false;
  }
  if (said.rfind("ok", 0) != 0) {
    if (error) *error = said.empty() ? "no answer" : "answered \"" + said + "\"";
    return false;
  }
  return true;
}

void EndChild(pid_t pid, std::chrono::milliseconds grace) {
  if (pid <= 0) return;
  const Clock::time_point until = Clock::now() + grace;
  int status = 0;
  for (;;) {
    const pid_t done = waitpid(pid, &status, WNOHANG);
    if (done == pid || (done < 0 && errno != EINTR)) return;
    if (Clock::now() >= until) break;
    usleep(5000);
  }
  kill(pid, SIGKILL);
  while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
  }
}

}
