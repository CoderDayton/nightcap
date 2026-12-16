#include "update/nightcap_install_method.h"

#include <utility>

#include <fcntl.h>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <vector>

extern char** environ;

namespace mocktail::update {
namespace {

using Path = std::filesystem::path;

constexpr char kReleasePackage[] = "nightcap";
constexpr char kFlatpakCommand[] =
    "flatpak update io.github.CoderDayton.nightcap";

bool Under(const Path& path, std::string_view prefix) {
  return path.string().rfind(prefix, 0) == 0;
}

InstallMethod NotSelfUpdated(InstallKind kind, std::string reason,
                             std::string command = {}) {
  InstallMethod method;
  method.kind = kind;
  method.reason = std::move(reason);
  method.command = std::move(command);
  return method;
}

InstallMethod FromPackage(const InstallProbe& probe, InstallKind kind,
                          std::string package) {
  InstallMethod method;
  method.kind = kind;
  method.package = std::move(package);
  // The release .pkg and the AUR source package share the name "nightcap",
  // so pacman installs always go through the AUR helper.
  if (kind == InstallKind::kArch) {
    const std::pair<const char*, const char*> helpers[] = {
        {"paru", "paru -S "}, {"yay", "yay -S "}, {"pikaur", "pikaur -S "},
        {"aura", "aura -A "}, {"trizen", "trizen -S "}};
    for (const auto& [helper, install] : helpers) {
      if (probe.has_program(helper)) {
        method.reason = "Installed from the AUR as " + method.package +
                        "; update it with " + helper + ".";
        method.command = install + method.package;
        return method;
      }
    }
    method.reason = "Installed from the AUR as " + method.package +
                    "; build the new release with makepkg.";
    method.command = "git clone https://aur.archlinux.org/" + method.package +
                     ".git && cd " + method.package + " && makepkg -si";
    return method;
  }
  if (method.package != kReleasePackage) {
    method.reason = "Installed as " + method.package +
                    "; update it with your package manager.";
    return method;
  }
  if (kind == InstallKind::kRpm) {
    if (probe.os_id != "fedora") {
      method.reason =
          "The release .rpm is built for Fedora; update with your package "
          "manager.";
      return method;
    }
    method.distro_version = probe.os_version_id;
  }
  if (!probe.has_program("pkexec")) {
    method.reason = "Installing a package needs pkexec, which is not installed.";
    return method;
  }
  method.self_update = true;
  return method;
}

// stdout of `argv`, or nullopt when it fails to run or exits nonzero.
std::optional<std::string> Capture(const std::vector<std::string>& argv) {
  int pipe_fds[2];
  if (pipe2(pipe_fds, O_CLOEXEC) != 0) return std::nullopt;
  posix_spawn_file_actions_t actions;
  posix_spawn_file_actions_init(&actions);
  posix_spawn_file_actions_adddup2(&actions, pipe_fds[1], STDOUT_FILENO);
  posix_spawn_file_actions_addopen(&actions, STDERR_FILENO, "/dev/null",
                                   O_WRONLY, 0);
  std::vector<char*> args;
  for (const std::string& arg : argv) {
    args.push_back(const_cast<char*>(arg.c_str()));
  }
  args.push_back(nullptr);
  pid_t pid = -1;
  const int spawned =
      posix_spawnp(&pid, args[0], &actions, nullptr, args.data(), environ);
  posix_spawn_file_actions_destroy(&actions);
  close(pipe_fds[1]);
  if (spawned != 0) {
    close(pipe_fds[0]);
    return std::nullopt;
  }
  std::string out;
  std::array<char, 512> buffer{};
  for (ssize_t n; (n = read(pipe_fds[0], buffer.data(), buffer.size())) != 0;) {
    if (n < 0) {
      if (errno == EINTR) continue;
      break;
    }
    if (out.size() < 4096) out.append(buffer.data(), static_cast<std::size_t>(n));
  }
  close(pipe_fds[0]);
  int status = 0;
  pid_t waited = -1;
  while ((waited = waitpid(pid, &status, 0)) < 0 && errno == EINTR) {
  }
  if (waited != pid || !WIFEXITED(status) || WEXITSTATUS(status) != 0) {
    return std::nullopt;
  }
  while (!out.empty() && (out.back() == '\n' || out.back() == ' ')) {
    out.pop_back();
  }
  return out;
}

std::optional<std::string> PackageOwner(std::string_view manager,
                                        const Path& path) {
  std::optional<std::string> out;
  if (manager == "pacman") out = Capture({"pacman", "-Qqo", path.string()});
  if (manager == "dpkg") {
    // "nightcap: /usr/bin/mocktail"; a diversion or several owners are
    // ambiguous.
    out = Capture({"dpkg-query", "-S", path.string()});
    if (out) {
      out = out->find('\n') == std::string::npos ? out->substr(0, out->find(':'))
                                                 : std::string();
    }
  }
  if (manager == "rpm") {
    out = Capture({"rpm", "-qf", "--qf", "%{NAME}", path.string()});
  }
  if (!out || out->empty() || out->find_first_of(" \n") != std::string::npos) {
    return std::nullopt;
  }
  return out;
}

bool OnPath(std::string_view program) {
  const char* path = std::getenv("PATH");
  std::string_view dirs = path != nullptr && *path != '\0'
                              ? path
                              : "/usr/local/bin:/usr/bin:/bin";
  while (!dirs.empty()) {
    const std::size_t colon = dirs.find(':');
    const std::string_view dir = dirs.substr(0, colon);
    if (!dir.empty() &&
        access((std::string(dir) + "/" + std::string(program)).c_str(),
               X_OK) == 0) {
      return true;
    }
    if (colon == std::string_view::npos) break;
    dirs.remove_prefix(colon + 1);
  }
  return false;
}

std::string OsReleaseField(const std::string& text, std::string_view key) {
  std::size_t at = 0;
  while (at < text.size()) {
    const std::size_t end = std::min(text.find('\n', at), text.size());
    std::string_view line(text.data() + at, end - at);
    if (line.size() > key.size() && line.substr(0, key.size()) == key &&
        line[key.size()] == '=') {
      line.remove_prefix(key.size() + 1);
      if (line.size() >= 2 && (line.front() == '"' || line.front() == '\'') &&
          line.back() == line.front()) {
        line = line.substr(1, line.size() - 2);
      }
      return std::string(line);
    }
    at = end + 1;
  }
  return {};
}

}  // namespace

std::string_view InstallKindName(InstallKind kind) {
  switch (kind) {
    case InstallKind::kAppImage:
      return "appimage";
    case InstallKind::kArch:
      return "arch";
    case InstallKind::kDeb:
      return "deb";
    case InstallKind::kRpm:
      return "rpm";
    case InstallKind::kFlatpak:
      return "flatpak";
    case InstallKind::kNix:
      return "nix";
    case InstallKind::kSource:
      return "source";
  }
  return "source";
}

InstallMethod DetectInstallMethod(const InstallProbe& probe) {
  if (probe.flatpak) {
    return NotSelfUpdated(InstallKind::kFlatpak,
                          "Flatpak installs its own updates.", kFlatpakCommand);
  }
  if (probe.appimage_variable && !probe.appimage_variable->empty()) {
    InstallMethod method;
    method.kind = InstallKind::kAppImage;
    method.appimage = *probe.appimage_variable;
    if (method.appimage.is_absolute() &&
        probe.writable_regular_file(method.appimage)) {
      method.self_update = true;
    } else {
      method.reason = "Nightcap cannot replace " + method.appimage.string() +
                      "; download the new AppImage instead.";
    }
    return method;
  }
  if (Under(probe.executable, "/nix/store/")) {
    return NotSelfUpdated(
        InstallKind::kNix,
        "Installed with Nix; update it through your Nix configuration.");
  }
  if (Under(probe.executable, "/usr/")) {
    constexpr std::pair<std::string_view, InstallKind> kManagers[] = {
        {"pacman", InstallKind::kArch},
        {"dpkg", InstallKind::kDeb},
        {"rpm", InstallKind::kRpm}};
    for (const auto& [manager, kind] : kManagers) {
      if (!probe.has_program(manager)) continue;
      if (auto owner = probe.owner(manager, probe.executable)) {
        return FromPackage(probe, kind, std::move(*owner));
      }
    }
  }
  return NotSelfUpdated(
      InstallKind::kSource,
      "Built from source; update the checkout and build again.");
}

InstallProbe SystemInstallProbe() {
  InstallProbe probe;
  std::error_code error;
  probe.executable = std::filesystem::read_symlink("/proc/self/exe", error);
  // APPIMAGE passes on to every child, so it names this copy only while the
  // updater runs from the AppImage's own mount.
  const char* appimage = std::getenv("APPIMAGE");
  const char* appdir = std::getenv("APPDIR");
  std::string mount =
      appdir != nullptr ? Path(appdir).lexically_normal().string() : std::string();
  if (!mount.empty() && mount.back() != '/') mount += '/';
  if (appimage != nullptr && mount.size() > 1 && Under(probe.executable, mount)) {
    probe.appimage_variable = appimage;
  }
  const char* flatpak_id = std::getenv("FLATPAK_ID");
  probe.flatpak = access("/.flatpak-info", F_OK) == 0 ||
                  (flatpak_id != nullptr && *flatpak_id != '\0');
  std::ifstream os_release("/etc/os-release");
  if (!os_release) os_release.open("/usr/lib/os-release");
  const std::string text((std::istreambuf_iterator<char>(os_release)),
                         std::istreambuf_iterator<char>());
  probe.os_id = OsReleaseField(text, "ID");
  probe.os_version_id = OsReleaseField(text, "VERSION_ID");
  probe.owner = PackageOwner;
  probe.has_program = [](std::string_view program) {
    return OnPath(program == "dpkg" ? "dpkg-query" : program);
  };
  probe.writable_regular_file = [](const Path& file) {
    struct stat info {};
    return lstat(file.c_str(), &info) == 0 && S_ISREG(info.st_mode) &&
           access(file.parent_path().c_str(), W_OK) == 0 &&
           access(file.c_str(), W_OK) == 0;
  };
  return probe;
}

}  // namespace mocktail::update
