#include "mocktail/vr/openxr_backend.h"
#include <cstdlib>
namespace mocktail::vr {
bool PreferSrgbEyeSwapchain(const std::string &setting,
                            const std::string &runtime_name) {
  if (setting == "1")
    return true;
  if (setting == "0")
    return false;
  return runtime_name.find("SteamVR") == std::string::npos;
}

std::string VrRuntimeUnavailableHint(bool user_selected,
                                     const std::string &manifest) {
  if (user_selected) {
    return "User-selected XR_RUNTIME_JSON '" + manifest +
           "' is unavailable. Check the manifest/library and that its runtime "
           "server "
           "is running with a connected headset; this error alone does not "
           "distinguish them.";
  }
  if (!manifest.empty()) {
    return "Selected OpenXR runtime '" + manifest +
           "' is unavailable. Start its server "
           "(WiVRn, or SteamVR with ALVR) and connect the headset. Run the "
           "server and "
           "Mocktail as the same desktop user in the same runtime environment.";
  }
  return "The registered OpenXR runtime is unavailable. Start WiVRn or SteamVR "
         "with ALVR and "
         "connect the headset, or explicitly select an installed runtime with "
         "XR_RUNTIME_JSON.";
}

VrBackendMode ResolveVrBackendMode(bool vr_enabled) {
  if (!vr_enabled) {
    return VrBackendMode::kDisabled;
  }
  const char *value = std::getenv("MOCKTAIL_VR_BACKEND");
  const std::string mode = value ? value : "xr";
  if (mode == "native" || mode == "native-stereo") {
    return VrBackendMode::kNativeOnly;
  }
  return VrBackendMode::kXrOutput;
}

const char *VrBackendModeName(VrBackendMode mode) {
  switch (mode) {
  case VrBackendMode::kDisabled:
    return "disabled";
  case VrBackendMode::kNativeOnly:
    return "native-stereo-diagnostic";
  case VrBackendMode::kXrOutput:
    return "openxr-output";
  }
  return "disabled";
}

} // namespace mocktail::vr
