#include "mocktail/vr/runtime_manifests.h"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <sys/stat.h>
#include <unistd.h>
#define JSON_NOEXCEPTION 1
#include <nlohmann/json.hpp>

namespace mocktail::vr {
namespace {

bool IsFile(const std::string& path) {
  std::error_code error;
  return std::filesystem::is_regular_file(path, error);
}

bool IsRegistration(const std::string& path) {
  return std::filesystem::path(path).filename().string().rfind(
             "active_runtime", 0) == 0;
}

// The manifest's resolved path, runtime name and library, lowercased, so a
// registration symlink or copy still names the runtime behind it.
std::string ManifestIdentity(const std::string& path) {
  std::error_code error;
  std::string identity =
      std::filesystem::weakly_canonical(path, error).string();
  if (std::filesystem::file_size(path, error) <= 1024 * 1024 && !error) {
    std::ifstream input(path);
    const auto json = nlohmann::json::parse(input, nullptr, false);
    if (json.is_object() && json.contains("runtime") &&
        json["runtime"].is_object()) {
      const auto& runtime = json["runtime"];
      for (const auto* key : {"name", "library_path"}) {
        if (runtime.contains(key) && runtime[key].is_string())
          identity += " " + runtime[key].get<std::string>();
      }
    }
  }
  std::transform(identity.begin(), identity.end(), identity.begin(),
                 [](unsigned char c) { return std::tolower(c); });
  return identity;
}

// Reads the kernel's socket table: a leftover socket file alone is not
// evidence of a listening server, and connecting would create a dummy XR
// client.
bool UnixSocketListening(const std::filesystem::path& socket,
                         const std::string& proc_root) {
  const auto wanted = socket.lexically_normal();
  std::ifstream sockets(std::filesystem::path(proc_root) / "net/unix");
  std::string line;
  while (std::getline(sockets, line)) {
    std::istringstream row(line);
    std::string num, refs, protocol, flags, type, state, inode, path;
    if (!(row >> num >> refs >> protocol >> flags >> type >> state >> inode))
      continue;
    std::getline(row >> std::ws, path);
    if (flags == "00010000" && type == "0001" &&
        std::filesystem::path(path).lexically_normal() == wanted) {
      struct stat socket_info{};
      if (stat(path.c_str(), &socket_info) == 0 &&
          S_ISSOCK(socket_info.st_mode) && socket_info.st_uid == getuid())
        return true;
    }
  }
  return false;
}

// Restrict process discovery to this user. In particular, never select a
// root server for a desktop client or another user's SteamVR installation.
std::vector<std::pair<std::string, std::filesystem::path>> UserVrServers(
    const std::string& proc_root) {
  std::vector<std::pair<std::string, std::filesystem::path>> servers;
  std::error_code error;
  std::filesystem::directory_iterator processes(proc_root, error);
  for (; !error && processes != std::filesystem::directory_iterator();
       processes.increment(error)) {
    const auto name = processes->path().filename().string();
    if (name.empty() || !std::all_of(name.begin(), name.end(), [](char c) {
          return c >= '0' && c <= '9';
        }))
      continue;
    struct stat metadata{};
    if (stat(processes->path().c_str(), &metadata) != 0 ||
        metadata.st_uid != getuid())
      continue;
    std::ifstream comm_file(processes->path() / "comm");
    std::string comm;
    std::getline(comm_file, comm);
    if (comm != "vrserver" && comm != "wivrn-server")
      continue;
    std::error_code exe_error;
    const auto executable =
        std::filesystem::read_symlink(processes->path() / "exe", exe_error);
    if (exe_error || !executable.is_absolute() || executable.filename() != comm)
      continue;
    servers.emplace_back(comm, executable);
  }
  return servers;
}

// vrserver lives in <SteamVR>/bin/linux64/.
std::string SteamVrManifestForServer(const std::filesystem::path& vrserver) {
  return (vrserver.parent_path().parent_path().parent_path() /
          "steamxr_linux64.json")
      .string();
}

bool UserProcessRunning(const std::string& proc_root, const std::string& name) {
  std::error_code error;
  std::filesystem::directory_iterator processes(proc_root, error);
  for (; !error && processes != std::filesystem::directory_iterator();
       processes.increment(error)) {
    const auto pid = processes->path().filename().string();
    if (pid.empty() || !std::all_of(pid.begin(), pid.end(), [](char c) {
          return c >= '0' && c <= '9';
        }))
      continue;
    struct stat metadata{};
    if (stat(processes->path().c_str(), &metadata) != 0 ||
        metadata.st_uid != getuid())
      continue;
    std::ifstream comm_file(processes->path() / "comm");
    std::string comm;
    if (std::getline(comm_file, comm) && comm == name)
      return true;
  }
  return false;
}

// /proc/net/unix lists only this network namespace's sockets, so under a VPN
// namespace (vpn-run) a running server is missing from it. Then this user's
// socket file plus its server process counts.
bool ServerUp(const std::filesystem::path& socket, const char* process,
              const std::string& proc_root) {
  if (UnixSocketListening(socket, proc_root))
    return true;
  struct stat socket_info{};
  return stat(socket.c_str(), &socket_info) == 0 &&
         S_ISSOCK(socket_info.st_mode) && socket_info.st_uid == getuid() &&
         UserProcessRunning(proc_root, process);
}

// Names the runtime behind a manifest. Monado and WiVRn need their server up
// before xrCreateInstance; SteamVR starts itself.
VrRuntimeCheck CheckManifest(const std::string& manifest,
                             const std::string& runtime_dir,
                             const std::string& proc_root) {
  const std::string identity = ManifestIdentity(manifest);
  const std::filesystem::path dir(runtime_dir);
  const auto up = [&](const char* socket, const char* process) {
    return runtime_dir.empty() || ServerUp(dir / socket, process, proc_root);
  };
  if (identity.find("wivrn") != std::string::npos) {
    return {"WiVRn", up("wivrn/comp_ipc", "wivrn-server")
                         ? ""
                         : "WiVRn is not running. Start the WiVRn server, "
                           "then press Play VR again"};
  }
  if (identity.find("monado") != std::string::npos) {
    return {"Monado", up("monado_comp_ipc", "monado-service")
                          ? ""
                          : "Monado is not running. Start monado-service, "
                            "then press Play VR again"};
  }
  if (identity.find("steamxr") != std::string::npos ||
      identity.find("steamvr") != std::string::npos)
    return {"SteamVR", ""};
  return {"the OpenXR runtime", ""};
}

}  // namespace

std::vector<std::string> VrRuntimeManifestCandidates(
    const std::string& preference, const std::string& home,
    const std::string& config_home, const std::string& config_dirs) {
  if (preference == "steamvr" || preference == "alvr") {
    if (home.empty())
      return {};
    std::vector<std::string> paths;
    const auto config = config_home.empty() ? home + "/.config" : config_home;
    const auto registry = config + "/openvr/openvrpaths.vrpath";
    std::error_code error;
    if (std::filesystem::file_size(registry, error) <= 1024 * 1024 && !error) {
      std::ifstream input(registry);
      const auto json = nlohmann::json::parse(input, nullptr, false);
      if (json.is_object() && json.contains("runtime") &&
          json["runtime"].is_array()) {
        for (const auto& item : json["runtime"]) {
          if (item.is_string()) {
            const auto root = std::filesystem::path(item.get<std::string>());
            if (root.is_absolute())
              paths.push_back((root / "steamxr_linux64.json").string());
          }
        }
      }
    }
    for (const char* steam :
         {"/.local/share/Steam", "/.steam/steam",
          "/.steam/debian-installation",
          "/.var/app/com.valvesoftware.Steam/.local/share/Steam",
          "/.var/app/com.valvesoftware.Steam/data/Steam"}) {
      paths.push_back(home + steam +
                      "/steamapps/common/SteamVR/steamxr_linux64.json");
    }
    return paths;
  }
  if (preference == "monado") {
    return {"/usr/local/share/openxr/1/openxr_monado.json",
            "/usr/share/openxr/1/openxr_monado.json"};
  }
  // Flathub WiVRn last: it is the only WiVRn the Nightcap Flatpak can load.
  const std::string flathub =
      "/app/io.github.wivrn.wivrn/current/active/files/share/openxr/1/"
      "openxr_wivrn.json";
  std::vector<std::string> wivrn = {
      "/usr/local/share/openxr/1/openxr_wivrn.json",
      "/usr/share/openxr/1/openxr_wivrn.json"};
  if (!home.empty())
    wivrn.push_back(home + "/.local/share/flatpak" + flathub);
  wivrn.push_back("/var/lib/flatpak" + flathub);
  if (preference == "wivrn")
    return wivrn;
  if (preference == "system")
    return {};  // Use the loader's full discovery rules.
  std::vector<std::string> candidates;
  const auto add_config = [&](const std::string& path) {
    if (path.empty() || path[0] != '/')
      return;
    candidates.push_back(path + "/openxr/1/active_runtime.x86_64.json");
    candidates.push_back(path + "/openxr/1/active_runtime.json");
  };
  add_config(!config_home.empty() ? config_home
                                  : (home.empty() ? "" : home + "/.config"));
  std::istringstream directories(config_dirs.empty() ? "/etc/xdg"
                                                     : config_dirs);
  std::string directory;
  while (std::getline(directories, directory, ':'))
    add_config(directory);
  add_config("/etc");
  candidates.insert(candidates.end(), wivrn.begin(), wivrn.end());
  return candidates;
}

std::string SelectVrRuntimeManifest(
    const std::string& explicit_manifest,
    const std::vector<std::string>& candidates) {
  if (!explicit_manifest.empty())
    return explicit_manifest;
  for (const auto& path : candidates) {
    if (IsFile(path))
      return path;
  }
  return {};
}

std::string RunningSteamVrManifest(const std::string& proc_root) {
  for (const auto& [comm, executable] : UserVrServers(proc_root))
    if (comm == "vrserver")
      return SteamVrManifestForServer(executable);
  return {};
}

VrRuntimeDiscovery DiscoverVrRuntime(const std::string& preference,
                                     const std::string& home,
                                     const std::string& config_home,
                                     const std::string& config_dirs,
                                     const std::string& runtime_dir,
                                     const std::string& proc_root) {
  VrRuntimeDiscovery result;
  auto steam =
      VrRuntimeManifestCandidates("steamvr", home, config_home, config_dirs);
  auto wivrn =
      VrRuntimeManifestCandidates("wivrn", home, config_home, config_dirs);
  bool steam_running = false;
  const bool wivrn_listening =
      !runtime_dir.empty() &&
      UnixSocketListening(std::filesystem::path(runtime_dir) / "wivrn/comp_ipc",
                          proc_root);
  for (const auto& [comm, executable] : UserVrServers(proc_root)) {
    if (comm == "vrserver") {
      steam_running = true;
      steam.insert(steam.begin(), SteamVrManifestForServer(executable));
    } else {
      // Native developer builds keep this manifest at their build root.
      auto directory = executable.parent_path();
      for (int i = 0; i < 3 && directory.has_relative_path();
           ++i, directory = directory.parent_path()) {
        wivrn.insert(wivrn.begin(),
                     (directory / "openxr_wivrn-dev.json").string());
      }
    }
  }
  if (preference == "steamvr" || preference == "alvr") {
    result.candidates = steam;
    result.reason = "explicit SteamVR/ALVR preference";
  } else if (preference == "wivrn") {
    result.candidates = wivrn;
    result.reason = "explicit WiVRn preference";
  } else if (preference == "monado") {
    result.candidates =
        VrRuntimeManifestCandidates("monado", home, config_home, config_dirs);
    result.reason = "explicit Monado preference";
  } else if (preference == "system") {
    result.reason = "system OpenXR loader selection";
  } else {
    const auto registered =
        VrRuntimeManifestCandidates("auto", home, config_home, config_dirs);
    if (steam_running != wivrn_listening) {
      const std::string runtime_tag = steam_running ? "steamvr" : "wivrn";
      for (const auto& path : registered) {
        // Only registered entries, not native fallback paths.
        if (!IsRegistration(path))
          continue;
        std::error_code manifest_error;
        if (std::filesystem::file_size(path, manifest_error) > 1024 * 1024 ||
            manifest_error)
          continue;
        if (ManifestIdentity(path).find(runtime_tag) != std::string::npos)
          result.candidates.push_back(path);
      }
      const auto& active = steam_running ? steam : wivrn;
      result.candidates.insert(result.candidates.end(), active.begin(),
                               active.end());
      result.reason = steam_running
                          ? "running SteamVR detected (including ALVR)"
                          : "listening WiVRn server detected";
    } else {
      result.reason =
          steam_running
              ? "both servers detected; registered runtime has priority"
              : "no single running server detected; registered runtime has "
                "priority";
    }
    result.candidates.insert(result.candidates.end(), registered.begin(),
                             registered.end());
    result.candidates.insert(result.candidates.end(), steam.begin(),
                             steam.end());
    result.candidates.insert(result.candidates.end(), wivrn.begin(),
                             wivrn.end());
  }
  return result;
}

bool VrRuntimeInstalled(const std::string& preference, const std::string& home,
                        const std::string& config_home,
                        const std::string& config_dirs) {
  if (preference == "auto" || preference == "system")
    return true;
  return !SelectVrRuntimeManifest(
              "", VrRuntimeManifestCandidates(preference, home, config_home,
                                              config_dirs))
              .empty();
}

VrRuntimeCheck CheckVrRuntime(const std::string& preference,
                              const std::string& manifest,
                              const std::string& home,
                              const std::string& config_home,
                              const std::string& config_dirs,
                              const std::string& runtime_dir,
                              const std::string& proc_root) {
  // Checks the manifest --vr would load, the way the backend picks it.
  std::string selected = manifest;
  if (!selected.empty()) {
    if (!IsFile(selected))
      return {"", "The custom runtime manifest does not exist"};
  } else if (preference == "system") {
    for (const auto& path :
         VrRuntimeManifestCandidates("auto", home, config_home, config_dirs)) {
      if (IsRegistration(path) && IsFile(path)) {
        selected = path;
        break;
      }
    }
    if (selected.empty())
      return {"",
              "No OpenXR runtime is active. Pick one under VR, OpenXR runtime"};
  } else {
    selected = SelectVrRuntimeManifest(
        "", DiscoverVrRuntime(preference, home, config_home, config_dirs,
                              runtime_dir, proc_root)
                .candidates);
    if (selected.empty() && preference == "auto") {
      return {"",
              "No OpenXR runtime is installed or active. Install WiVRn or "
              "SteamVR, or pick one under VR, OpenXR runtime"};
    }
    if (selected.empty()) {
      const std::string name = preference == "wivrn"    ? "WiVRn"
                               : preference == "monado" ? "Monado"
                               : preference == "alvr"   ? "SteamVR (for ALVR)"
                                                        : "SteamVR";
      return {"", name + " is not installed"};
    }
  }
  return CheckManifest(selected, runtime_dir, proc_root);
}

std::string VrRuntimeMissing(const std::string& preference,
                             const std::string& manifest,
                             const std::string& home,
                             const std::string& config_home,
                             const std::string& config_dirs,
                             const std::string& runtime_dir,
                             const std::string& proc_root) {
  return CheckVrRuntime(preference, manifest, home, config_home, config_dirs,
                        runtime_dir, proc_root)
      .missing;
}

}  // namespace mocktail::vr
