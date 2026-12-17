#pragma once

#include <string>
#include <vector>

namespace mocktail::vr {

// Manifests to try for a vr.runtime preference: auto, system, wivrn, monado,
// steamvr or alvr.
std::vector<std::string> VrRuntimeManifestCandidates(
    const std::string& preference, const std::string& home,
    const std::string& config_home, const std::string& config_dirs);
// Explicit XR_RUNTIME_JSON wins. Runtime preference can select SteamVR (ALVR),
// WiVRn, or the registered OpenXR runtime without changing system registration.
std::string SelectVrRuntimeManifest(const std::string& explicit_manifest,
                                    const std::vector<std::string>& candidates);
struct VrRuntimeDiscovery {
  std::vector<std::string> candidates;
  std::string reason;
};
VrRuntimeDiscovery DiscoverVrRuntime(
    const std::string& preference, const std::string& home,
    const std::string& config_home, const std::string& config_dirs,
    const std::string& runtime_dir, const std::string& proc_root = "/proc");
// SteamVR's OpenXR manifest when this user's vrserver is running, else empty.
std::string RunningSteamVrManifest(const std::string& proc_root = "/proc");
// Whether a named runtime has a manifest on disk. auto and system always do.
bool VrRuntimeInstalled(const std::string& preference, const std::string& home,
                        const std::string& config_home,
                        const std::string& config_dirs);
struct VrRuntimeCheck {
  std::string runtime;
  std::string missing;
};
// Checks the manifest --vr would load with this preference and custom
// manifest: none found, or its Monado or WiVRn server is not running. An
// empty runtime_dir skips the server check.
VrRuntimeCheck CheckVrRuntime(const std::string& preference,
                              const std::string& manifest,
                              const std::string& home,
                              const std::string& config_home,
                              const std::string& config_dirs,
                              const std::string& runtime_dir,
                              const std::string& proc_root = "/proc");
std::string VrRuntimeMissing(const std::string& preference,
                             const std::string& manifest,
                             const std::string& home,
                             const std::string& config_home,
                             const std::string& config_dirs,
                             const std::string& runtime_dir,
                             const std::string& proc_root = "/proc");

}  // namespace mocktail::vr
