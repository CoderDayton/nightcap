#ifndef MOCKTAIL_UPDATE_UPDATE_COORDINATOR_H_
#define MOCKTAIL_UPDATE_UPDATE_COORDINATOR_H_

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include "update/apk_bundle.h"
#include "update/apk_provider.h"
#include "update/compatibility_catalog.h"
#include "update/payload_store.h"
#include "update/readiness_canary.h"

namespace mocktail::update {

struct UpdatePaths {
  std::filesystem::path config_file;
  std::filesystem::path data_root;
  std::filesystem::path cache_root;
  std::filesystem::path state_root;
  std::filesystem::path compatibility_manifest;
  std::filesystem::path signing_trust_manifest;
  // One HostAbi sidecar, or a directory holding one per supported build.
  std::filesystem::path host_abi_reference_profile;
  std::filesystem::path runtime_binary;
  // Optional packaging wrapper; runtime_binary identifies the actual ELF.
  std::filesystem::path runtime_launcher;
};

struct UpdateRequest {
  bool startup_preflight = false;
  bool check_latest = true;
  bool run_canary = true;
  bool download_only = false;
  // Explicit manual escape hatch. It launches the provider latest once with a
  // derived candidate profile and never promotes it into current.json.
  bool force_run_latest = false;
  CanaryGraphicsBackend canary_graphics_backend =
      CanaryGraphicsBackend::kDirectVulkan;
  int progress_fd = -1;
  CanarySpawn canary_spawn;
};

struct UpdateResult {
  bool changed = false;
  // The active payload is older than the supported pin or a published release.
  bool stale = false;
  // A newer Roblox has been seen published, so joins can be refused. Being
  // behind the pin alone does not count.
  bool outdated = false;
  std::string payload_id;
  std::string message;
  std::vector<std::string> warnings;
  std::string error;

  explicit operator bool() const { return error.empty(); }
};

// Best first. The installed payload is never a plan: it is the fallback, so a
// rejected candidate cannot pin the user to a version the catalog moved past.
struct UpdateCandidatePlan {
  ExpectedPayloadIdentity identity;
  bool exact_supported = false;
  // Approved profile already stored: re-run canaries, skip the download.
  bool reuse_installed = false;
  std::string origin;
};

// Newest supported profile whose own bytes an available sidecar describes,
// with `sidecar` set to that file. `location` is one sidecar or a directory
// of them. A library picked any other way cannot pass the derivation's own
// reference check. With `payloads`, a reference already staged there wins
// over a newer one that would have to be downloaded.
std::optional<SupportedPayloadProfile> ResolveReferenceProfile(
    const std::filesystem::path& location,
    const std::vector<SupportedPayloadProfile>& profiles,
    std::filesystem::path* sidecar, const std::filesystem::path& payloads = {});

// `latest` is null when the provider could not be consulted. `current` is the
// runnable payload (empty when there is none) and `installed` is whatever the
// activation manifest points at, runnable or not.
std::vector<UpdateCandidatePlan> PlanUpdateCandidates(
    const std::vector<SupportedPayloadProfile>& profiles,
    const SupportedPayloadProfile& preferred, const ProviderVersion* latest,
    const PayloadStoreResult& current, const PayloadStoreResult& installed);

// Guest-ABI native libraries the candidate payload's APKs ship that the
// reference payload's did not, other than those Nightcap loads itself. Empty
// when the reference has no APKs to compare against.
std::vector<std::string> NewNativeLibraries(
    const std::filesystem::path& reference_payload,
    const std::filesystem::path& candidate_payload, std::string* error);

// True when a compatibility manifest's profile has no FMOD output-device
// bridge, so an approved build keeps no audio device menu. False when the
// manifest cannot be read.
bool LacksFmodBridge(const std::filesystem::path& compatibility_manifest);

// True when `current` was approved by probation and its payload lacks the
// voice chat library its APK ships, or its profile lacks the FMOD bridge.
// Nothing restages the newest Roblox, so these are repaired in place.
bool NeedsRepair(const PayloadStoreResult& current);

// Restages `staged` from its own APKs when they ship librobloxwebrtc.so and
// the payload, staged before Nightcap kept that library, lacks it. Returns
// `staged` unchanged when there is nothing to add.
PayloadStoreResult AddMissingVoiceLibrary(
    const UpdatePaths& paths, const PayloadStoreResult& staged,
    const ExpectedPayloadIdentity& identity,
    const std::filesystem::path& workspace);

// An installed updater launches <prefix>/bin/mocktail, which a package may make
// a wrapper with no build ID, so the runtime beside the updater identifies the
// build.
struct RuntimeLocation {
  std::filesystem::path launcher;
  std::filesystem::path binary;
};
RuntimeLocation LocateRuntime(const std::filesystem::path& updater);

UpdateResult RunUpdate(const UpdatePaths& paths, const UpdateRequest& request,
                       const ApkProvider* source = nullptr);

}  // namespace mocktail::update

#endif  // MOCKTAIL_UPDATE_UPDATE_COORDINATOR_H_
