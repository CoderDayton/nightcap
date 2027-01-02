#include "update/update_coordinator.h"

#include <fcntl.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "compat/elf_build_id.h"
#include "compat/file_digest_record.h"
#include "compat/guest_abi.h"
#include "update/apk_bundle.h"
#include "update/apk_provider.h"
#include "update/file_lock.h"
#include "update/apkpure_provider.h"
#include "update/compatibility_catalog.h"
#include "update/host_abi_deriver.h"
#include "update/payload_integrity.h"
#include "update/payload_store.h"
#include "update/pinned_apk_provider.h"
#include "update/readiness_canary.h"
#include "update/state_file.h"
#include "update/unsafe_latest_runner.h"
#include "update/update_config.h"
#include "update/zip_archive.h"

namespace mocktail::update {
namespace {

class UpdateLock final {
 public:
  UpdateLock(const std::filesystem::path& root, std::string* error) {
    std::error_code filesystem_error;
    std::filesystem::create_directories(root, filesystem_error);
    if (filesystem_error) {
      *error = "cannot create updater data root";
      return;
    }
    descriptor_ = open((root / ".native-update.lock").c_str(),
                       O_WRONLY | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
    std::string lock_error = "cannot open native updater lock";
    if (descriptor_ < 0 ||
        !LockExclusiveWithin(descriptor_, std::chrono::minutes(10),
                             "Roblox updater lock", &lock_error)) {
      if (descriptor_ >= 0) close(descriptor_);
      descriptor_ = -1;
      *error = lock_error;
    }
  }

  ~UpdateLock() {
    if (descriptor_ >= 0) close(descriptor_);
  }

  explicit operator bool() const { return descriptor_ >= 0; }

 private:
  int descriptor_ = -1;
};

void Progress(int descriptor, std::string_view message) {
  if (descriptor < 0) return;
  const std::string packet = "P" + std::string(message);
  (void)send(descriptor, packet.data(), packet.size(), MSG_NOSIGNAL);
}

bool TraceFlagEnabled(const char* name) {
  const char* value = std::getenv(name);
  return value != nullptr && value[0] != '\0' && std::strcmp(value, "0") != 0;
}

bool UpdateTraceEnabled() {
  static const bool enabled = TraceFlagEnabled("MOCKTAIL_UPDATE_TRACE") ||
                              TraceFlagEnabled("MOCKTAIL_TRACE_ALL") ||
                              TraceFlagEnabled("MOCKTAIL_FULL_TRACE");
  return enabled;
}

// A first install downloads, verifies, canaries, and promotes several hundred
// MiB. Without a per-stage breakdown there is no way to tell which stage owns
// the wall-clock time, so the timer reports one line per stage on request.
class StageTimer final {
 public:
  explicit StageTimer(std::string name)
      : name_(std::move(name)), start_(std::chrono::steady_clock::now()) {}

  ~StageTimer() { Report(); }

  StageTimer(const StageTimer&) = delete;
  StageTimer& operator=(const StageTimer&) = delete;

  void Report() {
    if (name_.empty()) return;
    if (UpdateTraceEnabled()) {
      const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
          std::chrono::steady_clock::now() - start_);
      std::fprintf(stderr, "  [update] %s %lld ms\n", name_.c_str(),
                   static_cast<long long>(elapsed.count()));
    }
    name_.clear();
  }

 private:
  std::string name_;
  std::chrono::steady_clock::time_point start_;
};

// The update lock is held, so no live run owns one of these.
void RemoveStaleWorkspaces(const std::filesystem::path& parent) {
  std::error_code filesystem_error;
  std::vector<std::filesystem::path> stale;
  std::filesystem::directory_iterator iterator(
      parent, std::filesystem::directory_options::none, filesystem_error);
  const std::filesystem::directory_iterator end;
  while (!filesystem_error && iterator != end) {
    if (iterator->path().filename().string().rfind(".update-", 0) == 0) {
      stale.push_back(iterator->path());
    }
    iterator.increment(filesystem_error);
  }
  for (const std::filesystem::path& entry : stale) {
    std::error_code ignored;
    std::filesystem::remove_all(entry, ignored);
  }
}

std::filesystem::path UniqueDirectory(const std::filesystem::path& parent,
                                      std::string* error) {
  std::error_code filesystem_error;
  std::filesystem::create_directories(parent, filesystem_error);
  if (filesystem_error) {
    *error = "cannot create native updater cache";
    return {};
  }
  std::string pattern = (parent / ".update-XXXXXX").string();
  std::vector<char> mutable_pattern(pattern.begin(), pattern.end());
  mutable_pattern.push_back('\0');
  char* created = mkdtemp(mutable_pattern.data());
  if (created == nullptr) {
    *error = "cannot create native updater workspace";
    return {};
  }
  return created;
}

ProviderVersion StoredVersion(const nlohmann::json& value) {
  if (!value.is_object() || !value.contains("version_name") ||
      !value["version_name"].is_string() || !value.contains("version_code") ||
      !value["version_code"].is_number_unsigned())
    return {};
  return {value["version_name"].get<std::string>(),
          value["version_code"].get<std::uint64_t>(),
          {}};
}

struct Candidate {
  PayloadStoreResult staged;
  ExpectedPayloadIdentity identity;
  bool exact_supported = false;
  std::filesystem::path profile;
  std::filesystem::path compatibility;
  std::string error;

  explicit operator bool() const { return error.empty() && staged; }
};

// Without `verify` only the layout and metadata are read. Verification
// remembers each archive's digest under the cache root, so a candidate the
// background check already hashed is not hashed again until it changes.
Candidate FindStagedCandidate(const UpdatePaths& paths,
                              const ExpectedPayloadIdentity& identity,
                              bool exact_supported, bool verify = true) {
  Candidate result;
  const std::filesystem::path payloads = paths.data_root / "payloads";
  std::error_code filesystem_error;
  std::filesystem::directory_iterator iterator(
      payloads, std::filesystem::directory_options::none, filesystem_error);
  const std::filesystem::directory_iterator end;
  while (!filesystem_error && iterator != end) {
    const auto status = iterator->symlink_status(filesystem_error);
    if (filesystem_error) break;
    if (std::filesystem::is_directory(status) &&
        !std::filesystem::is_symlink(status)) {
      const PayloadIntegrityResult payload =
          InspectPreparedPayload(iterator->path());
      if (payload && payload.payload_id == iterator->path().filename() &&
          payload.metadata.version_name == identity.version_name &&
          payload.metadata.version_code == identity.version_code &&
          (!identity.exact_build_id.has_value() ||
           payload.metadata.build_id == *identity.exact_build_id)) {
        if (!result.staged.payload_id.empty()) {
          // Provider download remains the unambiguous source of truth if the
          // local store somehow contains two Build IDs for one version.
          return {};
        }
        result.identity = identity;
        result.exact_supported = exact_supported;
        result.staged.payload_id = payload.payload_id;
        result.staged.payload_directory = iterator->path();
        result.staged.version_name = payload.metadata.version_name;
        result.staged.version_code = payload.metadata.version_code;
        result.staged.build_id = payload.metadata.build_id;
      }
    }
    iterator.increment(filesystem_error);
  }
  if (filesystem_error) return {};
  if (verify && result.staged &&
      !VerifyPreparedPayload(result.staged.payload_directory,
                             paths.cache_root.empty()
                                 ? std::filesystem::path()
                                 : paths.cache_root /
                                       compat::kFileDigestRecordDirectory)) {
    return {};
  }
  return result;
}

// update.json "retry_after" holds every build a background run leaves alone
// for a while, as {"at": epoch seconds, "reason": text}:
// "download:<version code>" after a failed download, and
// "rejected:<payload>-<runtime>-<fingerprint>-<backend>" after failed
// probation.
constexpr std::chrono::hours kRetryAfter(6);

std::string RejectionKey(const UpdatePaths& paths, const Candidate& candidate,
                         CanaryGraphicsBackend graphics_backend) {
  if (!candidate.staged || paths.runtime_binary.empty()) return {};
  const compat::BuildIdResult runtime =
      compat::ReadElfBuildId(paths.runtime_binary.string());
  if (!runtime) return {};
  // The manifest without its activation time, which changes each time another
  // build sharing this data re-activates the same payload.
  std::string active;
  {
    std::ifstream input(paths.data_root / "current.json");
    nlohmann::json manifest = nlohmann::json::parse(input, nullptr, false);
    if (manifest.is_object()) {
      manifest.erase("activated_at_epoch");
      active = HashText(manifest.dump());
    } else {
      active = HashRegularFile(paths.data_root / "current.json");
    }
  }
  // The catalog carries the derivation references, so its hash covers them.
  const std::string fingerprint =
      HashRegularFile(paths.compatibility_manifest) + active;
  return "rejected:" + candidate.staged.payload_id + "-" + runtime.build_id +
         "-" + HashText(fingerprint, 16) + "-" +
         std::string(CanaryGraphicsBackendName(graphics_backend));
}

void RecordRetry(nlohmann::json* retry, const std::string& key,
                 std::int64_t now, std::string_view reason) {
  (*retry)[key] = {{"at", now}, {"reason", std::string(reason.substr(0, 512))}};
}

// The store with expired entries dropped. Stable 0.6.0 shares this data and
// still writes its "download_failed" map and rejections/*.txt markers, so
// they are read in on every run and left in place.
nlohmann::json& RetryStore(nlohmann::json* state,
                           const std::filesystem::path& data_root,
                           std::int64_t now) {
  if (!state->contains("retry_after") || !(*state)["retry_after"].is_object())
    (*state)["retry_after"] = nlohmann::json::object();
  nlohmann::json& retry = (*state)["retry_after"];
  // An older time from the other build must not shorten a backoff.
  const auto import = [&](const std::string& key, std::int64_t at,
                          std::string_view reason) {
    const nlohmann::json& existing = retry[key];
    if (existing.is_object() && existing.contains("at") &&
        existing["at"].is_number_integer() &&
        existing["at"].get<std::int64_t>() >= at)
      return;
    RecordRetry(&retry, key, at, reason);
  };
  if (state->contains("download_failed") &&
      (*state)["download_failed"].is_object()) {
    for (const auto& entry : (*state)["download_failed"].items()) {
      if (entry.value().is_number_integer())
        import("download:" + entry.key(), entry.value().get<std::int64_t>(),
               "");
    }
  }
  std::error_code error;
  for (std::filesystem::directory_iterator it(data_root / "rejections", error),
       end;
       !error && it != end; it.increment(error)) {
    struct stat status {};
    if (it->path().extension() != ".txt" ||
        lstat(it->path().c_str(), &status) != 0 || !S_ISREG(status.st_mode))
      continue;
    std::string reason;
    std::ifstream input(it->path());
    std::getline(input, reason);
    import("rejected:" + it->path().stem().string(), status.st_mtime, reason);
  }
  const std::int64_t retry_after =
      std::chrono::duration_cast<std::chrono::seconds>(kRetryAfter).count();
  for (auto it = retry.begin(); it != retry.end();) {
    const bool live = it->is_object() && it->contains("at") &&
                      (*it)["at"].is_number_integer() &&
                      now - (*it)["at"].get<std::int64_t>() < retry_after;
    it = live ? std::next(it) : retry.erase(it);
  }
  return retry;
}

ProviderChain BuildProviderChain(const UpdatePaths& paths) {
  ProviderChain chain;
  if (!paths.compatibility_manifest.empty())
    chain.Add(std::make_unique<PinnedApkProvider>(paths.compatibility_manifest));
  chain.Add(std::make_unique<ApkPureProvider>());
  return chain;
}

Candidate DownloadCandidate(const ApkProvider* provider, PayloadStore* store,
                            const ExpectedPayloadIdentity& identity,
                            bool exact_supported, const UpdatePaths& paths,
                            const std::filesystem::path& workspace,
                            int progress_fd) {
  Candidate result;
  result.identity = identity;
  result.exact_supported = exact_supported;
  Progress(progress_fd, "Downloading Roblox...");
  StageTimer download_timer("download-and-verify");
  const std::filesystem::path archives =
      paths.cache_root / "downloads/native-updater/archives";
  const std::filesystem::path download_directory =
      archives / (std::string(compat::kGuestAbi) + "-" +
                  std::to_string(identity.version_code));
  {
    std::error_code ignored;
    std::vector<std::filesystem::path> stale;
    for (std::filesystem::directory_iterator iterator(archives, ignored), end;
         !ignored && iterator != end; iterator.increment(ignored)) {
      if (iterator->path() != download_directory)
        stale.push_back(iterator->path());
    }
    for (const auto& entry : stale) std::filesystem::remove_all(entry, ignored);
  }
  PreparedPayload prepared;
  std::size_t preparation = 0;
  const ProviderDownloadResult downloaded = provider->DownloadVerified(
      ProviderVersion{identity.version_name, identity.version_code, {}},
      download_directory, progress_fd,
      [&](const ProviderDownloadResult& archives) {
        Progress(progress_fd, "Verifying Roblox...");
        prepared = PreparePayloadFromArchives(
            archives.archives, identity, paths.signing_trust_manifest,
            workspace / ("prepare-" + std::to_string(++preparation)),
            archives.source + "-native");
        return prepared.error;
      });
  if (!downloaded) {
    result.error = downloaded.error;
    return result;
  }
  download_timer.Report();
  StageTimer stage_timer("stage");
  result.staged = store->Stage(prepared.directory);
  if (!result.staged) result.error = result.staged.error;
  if (result.staged) {
    std::error_code ignored;
    std::filesystem::remove_all(download_directory, ignored);
  }
  return result;
}

struct ReferenceProfile {
  std::filesystem::path library;
  std::filesystem::path profile;
  std::vector<std::filesystem::path> compatibility_manifests;
  // libroblox.so of the shipped reference payload when the reference is a
  // different, machine-derived payload. Empty when it is not staged.
  std::filesystem::path runtime_fallback_library;
  std::string error;

  explicit operator bool() const {
    return error.empty() && !library.empty() && !profile.empty();
  }
};

// Library and sidecar are one unit: choosing the library by catalog order
// let the two drift apart as soon as a newer profile was added, and the pair
// then failed every derivation.
ReferenceProfile ResolveReference(
    const UpdatePaths& paths, const PayloadStoreResult& installed,
    const std::vector<SupportedPayloadProfile>& profiles,
    const ApkProvider* provider, PayloadStore* store,
    const std::filesystem::path& workspace, int progress_fd) {
  ReferenceProfile result;
  std::string reference_error;
  const std::vector<CatalogReference> references =
      LoadCatalogReferences(paths.compatibility_manifest, &reference_error);
  const std::filesystem::path payloads = paths.data_root / "payloads";
  // An approved probation payload carries the sidecar derived for its own
  // bytes, and is the closest reference to whatever Roblox ships next.
  if (installed && !installed.host_abi_profile.empty()) {
    std::error_code filesystem_error;
    const HostAbiSidecarIdentity identity =
        ReadHostAbiSidecarIdentity(installed.host_abi_profile);
    if (identity && identity.elf_build_id == installed.build_id &&
        std::filesystem::is_regular_file(
            installed.payload_directory / "libroblox.so", filesystem_error)) {
      result.library = installed.payload_directory / "libroblox.so";
      result.profile = installed.host_abi_profile;
      if (!installed.compatibility_manifest.empty() &&
          std::filesystem::is_regular_file(installed.compatibility_manifest,
                                           filesystem_error)) {
        result.compatibility_manifests.push_back(
            installed.compatibility_manifest);
      }
      if (std::filesystem::is_regular_file(paths.compatibility_manifest,
                                           filesystem_error) &&
          (result.compatibility_manifests.empty() ||
           result.compatibility_manifests.front() !=
               paths.compatibility_manifest)) {
        result.compatibility_manifests.push_back(paths.compatibility_manifest);
      }
      // A machine-derived profile can lack the optional FMOD output-device
      // anchors. The shipped reference payload stays staged and has them.
      const std::optional<CatalogReference> shipped =
          ResolveReferenceProfile(references, profiles, payloads);
      if (shipped.has_value()) {
        const std::filesystem::path shipped_directory =
            payloads / shipped->payload_id;
        const PayloadIntegrityResult shipped_payload =
            InspectPreparedPayload(shipped_directory);
        if (shipped->payload_id != installed.payload_id && shipped_payload &&
            shipped_payload.payload_id == shipped->payload_id) {
          result.runtime_fallback_library = shipped_directory / "libroblox.so";
        }
      }
      return result;
    }
  }
  const std::optional<CatalogReference> selected =
      ResolveReferenceProfile(references, profiles, payloads);
  if (!selected.has_value()) {
    result.error = "no catalog HostAbi reference matches a supported Roblox "
                   "profile";
    if (!reference_error.empty()) result.error += ": " + reference_error;
    return result;
  }
  // The deriver reads its reference from a file; this run's workspace holds it.
  const std::filesystem::path sidecar =
      workspace / ("reference-" + selected->payload_id + ".json");
  if (!WriteStateFile(sidecar,
                      nlohmann::json::parse(selected->sidecar, nullptr, false))) {
    result.error = "cannot stage HostAbi reference " + sidecar.string();
    return result;
  }
  const SupportedPayloadProfile& reference = selected->profile;
  const std::filesystem::path reference_directory =
      payloads / selected->payload_id;
  const PayloadIntegrityResult reference_payload =
      InspectPreparedPayload(reference_directory);
  if (reference_payload &&
      reference_payload.payload_id == selected->payload_id) {
    result.library = reference_directory / "libroblox.so";
    result.profile = sidecar;
    result.compatibility_manifests.push_back(paths.compatibility_manifest);
    return result;
  }
  Candidate downloaded =
      DownloadCandidate(provider, store, ExactPayloadIdentity(reference), true,
                        paths, workspace / "reference", progress_fd);
  if (!downloaded) {
    result.error = "cannot obtain HostAbi derivation reference " +
                   reference.version_name + ": " + downloaded.error;
    return result;
  }
  result.library = downloaded.staged.payload_directory / "libroblox.so";
  result.profile = sidecar;
  result.compatibility_manifests.push_back(paths.compatibility_manifest);
  return result;
}

UpdateResult RunUnsafeLatest(
    const UpdatePaths& paths, const UpdateRequest& request,
    const std::vector<SupportedPayloadProfile>& profiles,
    const PayloadStoreResult& installed, PayloadStore* store,
    const ApkProvider& provider) {
  UpdateResult result;
  if (request.startup_preflight || !request.check_latest) {
    result.error =
        "unsafe latest launch requires an explicit latest-version check";
    return result;
  }

  Progress(request.progress_fd, "Checking latest Roblox...");
  const ProviderVersion latest = [&] {
    StageTimer timer("check-latest");
    return provider.CheckLatest();
  }();
  if (!latest) {
    result.error = "cannot check latest Roblox for unsafe launch: " +
                   latest.error;
    return result;
  }

  std::string workspace_error;
  const std::filesystem::path workspace = UniqueDirectory(
      paths.cache_root / "downloads/native-updater", &workspace_error);
  if (!workspace_error.empty()) {
    result.error = workspace_error;
    return result;
  }
  std::error_code filesystem_error;
  const auto cleanup = [&]() {
    std::filesystem::remove_all(workspace, filesystem_error);
  };

  ExpectedPayloadIdentity identity;
  identity.version_name = latest.version_name;
  identity.version_code = latest.version_code;
  const std::optional<SupportedPayloadProfile> exact =
      FindSupportedProfile(profiles, identity.version_name, identity.version_code);
  if (exact.has_value()) identity.exact_build_id = exact->elf_build_id;
  Candidate candidate = FindStagedCandidate(paths, identity, exact.has_value());
  if (!candidate) {
    candidate = DownloadCandidate(&provider, store, identity, exact.has_value(),
                                  paths, workspace / "candidate",
                                  request.progress_fd);
  }
  if (candidate) {
    const PayloadStoreResult restaged = AddMissingVoiceLibrary(
        paths, candidate.staged, candidate.identity, workspace / "restage");
    if (!restaged) candidate.error = restaged.error;
  }
  if (!candidate) {
    result.error = "cannot prepare latest Roblox for unsafe launch: " +
                   candidate.error;
    cleanup();
    return result;
  }

  if (!candidate.exact_supported) {
    const ReferenceProfile reference = ResolveReference(
        paths, installed, profiles, &provider, store, workspace,
        request.progress_fd);
    if (!reference) {
      result.error = "cannot prepare latest Roblox for unsafe launch: " +
                     reference.error;
      cleanup();
      return result;
    }
    HostAbiDerivationOptions derivation;
    derivation.reference_library = reference.library;
    derivation.reference_profile = reference.profile;
    derivation.reference_compatibility_manifests =
        reference.compatibility_manifests;
    derivation.runtime_fallback_library = reference.runtime_fallback_library;
    derivation.candidate_payload_directory = candidate.staged.payload_directory;
    derivation.output_directory = workspace / "derived";
    Progress(request.progress_fd, "Deriving latest Roblox compatibility...");
    const HostAbiDerivationResult derived = [&] {
      StageTimer timer("derive-host-abi");
      return DeriveHostAbiProfile(derivation);
    }();
    if (!derived) {
      result.error = "cannot derive latest Roblox HostAbi profile: " +
                     derived.error;
      cleanup();
      return result;
    }
    candidate.profile = derived.profile;
    candidate.compatibility = derived.compatibility_manifest;
  }

  // Staging preserves the immutable APK for inspection, but this path must
  // never promote it or alter the normal current payload.
  UnsafeLatestRunOptions launch;
  launch.runtime_binary = paths.runtime_launcher.empty()
                              ? paths.runtime_binary
                              : paths.runtime_launcher;
  launch.payload_directory = candidate.staged.payload_directory;
  launch.compatibility_manifest = candidate.exact_supported
                                      ? paths.compatibility_manifest
                                      : candidate.compatibility;
  launch.host_abi_profile = candidate.profile;
  Progress(request.progress_fd, "Launching unapproved latest Roblox...");
  const UnsafeLatestRunResult launched = RunUnsafeLatestCandidate(launch);
  result.payload_id = candidate.staged.payload_id;
  if (!launched) {
    result.error = "unsafe latest Roblox " + candidate.staged.version_name +
                   " did not complete: " + launched.error;
    cleanup();
    return result;
  }
  result.message = "unsafe latest Roblox " + candidate.staged.version_name +
                   " exited successfully; active payload was not changed";
  cleanup();
  return result;
}

struct TestLaunch {
  std::string problem;  // why a run did not pass
  bool failed = false;  // the build ran and failed, not just went untested
};

// A build that fails its test launch is installed all the same: an older one
// cannot play either. logs holds the passing runs only.
void RunCandidateCanaries(const UpdatePaths& paths, const Candidate& candidate,
                          bool run_canary,
                          CanaryGraphicsBackend graphics_backend,
                          int progress_fd, const CanarySpawn& spawn,
                          std::array<std::filesystem::path, 2>* logs,
                          TestLaunch* test) {
  if (!run_canary) return;
  const std::size_t runs = candidate.exact_supported ? 1 : 2;
  bool hidden = true;
  for (std::size_t index = 0; index < runs; ++index) {
    Progress(progress_fd, candidate.exact_supported
                              ? "Testing Roblox..."
                              : "Testing latest Roblox (" +
                                    std::to_string(index + 1) + "/2)...");
    CanaryOptions canary;
    canary.runtime_binary = paths.runtime_launcher.empty()
                                ? paths.runtime_binary
                                : paths.runtime_launcher;
    canary.payload_directory = candidate.staged.payload_directory;
    canary.compatibility_manifest = candidate.exact_supported
                                        ? paths.compatibility_manifest
                                        : candidate.compatibility;
    canary.host_abi_profile = candidate.profile;
    canary.cache_root = paths.cache_root;
    canary.state_root = paths.state_root;
    canary.graphics_backend = graphics_backend;
    canary.spawn = spawn;
    const CanaryResult canary_result = [&] {
      StageTimer timer("canary[" + std::to_string(index + 1) + "/" +
                       std::to_string(runs) + "]");
      if (hidden) {
        CanaryOptions unseen = canary;
        unseen.hidden = true;
        unseen.timeout_seconds = 60;
        CanaryResult result = RunReadinessCanary(unseen);
        // A desktop or driver that can't draw a window it never shows would
        // fail a good build.
        if (result || result.spawn_error != 0) return result;
        hidden = false;
        std::fprintf(stderr,
                     "[native-updater] the hidden test launch failed, trying "
                     "with a window: %s\n",
                     result.error.c_str());
      }
      return RunReadinessCanary(canary);
    }();
    if (!canary_result) {
      test->failed = canary_result.spawn_error != EAGAIN;
      test->problem =
          (test->failed ? "failed its test launch: " : "could not be tested: ") +
          canary_result.error;
      if (!canary_result.log_path.empty()) {
        test->problem += "; log: " + canary_result.log_path.string();
      }
      std::fprintf(stderr, "[native-updater] warning: Roblox %s %s\n",
                   candidate.staged.version_name.c_str(), test->problem.c_str());
      return;
    }
    (*logs)[index] = canary_result.log_path;
  }
}

PayloadStoreResult PromoteCandidate(const UpdatePaths& paths,
                                    const UpdateRequest& request,
                                    const Candidate& candidate,
                                    PayloadStore* store, std::string* error,
                                    TestLaunch* test) {
  std::array<std::filesystem::path, 2> logs;
  RunCandidateCanaries(paths, candidate, request.run_canary,
                       request.canary_graphics_backend, request.progress_fd,
                       request.canary_spawn, &logs, test);
  Progress(request.progress_fd, "Installing Roblox...");
  StageTimer promote_timer("promote");
  PayloadStoreResult promoted =
      candidate.exact_supported
          ? store->Promote(candidate.staged.payload_id)
          : store->PromoteProbation(candidate.staged.payload_id,
                                    candidate.profile, candidate.compatibility,
                                    logs);
  if (!promoted) *error = promoted.error;
  return promoted;
}

std::string PlanDescription(const UpdateCandidatePlan& plan) {
  return "Roblox " + plan.identity.version_name + " (" +
         std::to_string(plan.identity.version_code) + ")";
}

// No manifest points at the derivation reference, so the collector below has
// to be told about it or the next Tier C update downloads it again.
std::vector<std::string> ReferencePayloadIds(
    const UpdatePaths& paths,
    const std::vector<SupportedPayloadProfile>& profiles) {
  std::string ignored;
  const std::optional<CatalogReference> reference = ResolveReferenceProfile(
      LoadCatalogReferences(paths.compatibility_manifest, &ignored), profiles,
      paths.data_root / "payloads");
  if (!reference.has_value()) return {};
  return {reference->payload_id};
}

// Called only once an install is known good; keeps the rollback target.
std::string CollectSupersededPayloads(PayloadStore* store,
                                      const std::vector<std::string>& keep) {
  if (TraceFlagEnabled("MOCKTAIL_KEEP_OLD_PAYLOADS")) return {};
  const PayloadGarbageResult collected = store->CollectGarbage(keep);
  if (!collected || collected.removed.empty()) return {};
  return "; freed " +
         std::to_string(collected.freed_bytes / (1024ULL * 1024ULL)) +
         " MiB from " + std::to_string(collected.removed.size()) +
         " superseded payload" + (collected.removed.size() == 1 ? "" : "s");
}

}  // namespace

std::optional<CatalogReference> ResolveReferenceProfile(
    const std::vector<CatalogReference>& references,
    const std::vector<SupportedPayloadProfile>& profiles,
    const std::filesystem::path& payloads) {
  const auto staged = [&](const CatalogReference& reference) {
    std::error_code ignored;
    return !payloads.empty() &&
           std::filesystem::is_directory(payloads / reference.payload_id,
                                         ignored);
  };
  // Newest one available: the shorter the distance to the candidate, the more
  // signatures survive derivation. A staged one comes first, because the
  // newest may be a build this network cannot download.
  std::optional<CatalogReference> selected;
  bool selected_staged = false;
  for (const CatalogReference& reference : references) {
    const bool supported = std::any_of(
        profiles.begin(), profiles.end(),
        [&](const SupportedPayloadProfile& profile) {
          return profile.elf_build_id == reference.profile.elf_build_id &&
                 profile.version_code == reference.profile.version_code;
        });
    if (!supported) continue;
    const bool is_staged = staged(reference);
    if (!selected.has_value() || (is_staged && !selected_staged) ||
        (is_staged == selected_staged &&
         selected->profile.version_code < reference.profile.version_code)) {
      selected = reference;
      selected_staged = is_staged;
    }
  }
  return selected;
}

std::vector<UpdateCandidatePlan> PlanUpdateCandidates(
    const std::vector<SupportedPayloadProfile>& profiles,
    const SupportedPayloadProfile& preferred, const ProviderVersion* latest,
    const PayloadStoreResult& current, const PayloadStoreResult& installed) {
  // One build for everyone, the newest known; no older build stands behind it.
  std::vector<UpdateCandidatePlan> plans;
  const bool runnable = static_cast<bool>(current);
  const std::uint64_t runnable_code = runnable ? current.version_code : 0;
  const bool latest_known = latest != nullptr && *latest &&
                            latest->version_code >= preferred.version_code;
  if (latest_known && (!runnable || latest->version_code > runnable_code)) {
    UpdateCandidatePlan plan;
    plan.identity.version_name = latest->version_name;
    plan.identity.version_code = latest->version_code;
    const std::optional<SupportedPayloadProfile> exact = FindSupportedProfile(
        profiles, latest->version_name, latest->version_code);
    if (exact.has_value()) plan.identity.exact_build_id = exact->elf_build_id;
    plan.exact_supported = exact.has_value();
    plan.reuse_installed = installed &&
                           installed.version_name == latest->version_name &&
                           installed.version_code == latest->version_code &&
                           !installed.host_abi_profile.empty() &&
                           !installed.compatibility_manifest.empty();
    plan.origin = "provider latest";
    plans.push_back(std::move(plan));
  } else if (!latest_known &&
             (!runnable || preferred.version_code > runnable_code)) {
    UpdateCandidatePlan plan;
    plan.identity = ExactPayloadIdentity(preferred);
    plan.exact_supported = true;
    plan.origin = "supported catalog";
    plans.push_back(std::move(plan));
  }
  return plans;
}

std::vector<std::string> NewNativeLibraries(
    const std::filesystem::path& reference_payload,
    const std::filesystem::path& candidate_payload, std::string* error) {
  const std::string prefix = "lib/" + std::string(compat::kGuestAbi) + "/";
  // False when the payload has no APKs or one cannot be listed.
  const auto list = [&](const std::filesystem::path& payload,
                        std::set<std::string>* names) {
    bool found = false;
    for (const std::string_view apk :
         {std::string_view("base.apk"), compat::kGuestSplitApkFile}) {
      const std::filesystem::path archive = payload / "sober_apk" / apk;
      std::error_code missing;
      if (!std::filesystem::is_regular_file(archive, missing)) continue;
      const ZipListResult listed = ListZipEntries(archive);
      if (!listed) {
        *error = listed.error;
        return false;
      }
      found = true;
      for (const ZipEntry& entry : listed.entries) {
        if (entry.directory || entry.name.rfind(prefix, 0) != 0) continue;
        const std::string name = entry.name.substr(prefix.size());
        if (name.find('/') == std::string::npos && name.size() > 3 &&
            name.compare(name.size() - 3, 3, ".so") == 0) {
          names->insert(name);
        }
      }
    }
    return found;
  };
  // The runtime registers librobloxwebrtc.so's imports itself.
  std::set<std::string> known = {"libroblox.so", "librobloxwebrtc.so"};
  std::set<std::string> shipped;
  if (!list(reference_payload, &known) || !list(candidate_payload, &shipped)) {
    return {};
  }
  std::vector<std::string> added;
  std::set_difference(shipped.begin(), shipped.end(), known.begin(),
                      known.end(), std::back_inserter(added));
  return added;
}

bool LacksFmodBridge(const std::filesystem::path& compatibility_manifest) {
  std::ifstream input(compatibility_manifest);
  const nlohmann::json manifest = nlohmann::json::parse(input, nullptr, false);
  if (!manifest.is_object() || !manifest.contains("profiles") ||
      !manifest["profiles"].is_array() || manifest["profiles"].empty() ||
      !manifest["profiles"][0].is_object()) {
    return false;
  }
  return !manifest["profiles"][0].contains("fmod_output_device_bridge");
}

// The split APK ships librobloxwebrtc.so and the payload records none.
bool MissesVoiceLibrary(const std::filesystem::path& payload) {
  const PayloadIntegrityResult inspected = InspectPreparedPayload(payload);
  if (!inspected || !inspected.metadata.webrtc_library_sha256.empty()) {
    return false;
  }
  const std::string entry = "lib/" + std::string(compat::kGuestAbi) +
                            "/librobloxwebrtc.so";
  const ZipListResult listed =
      ListZipEntries(payload / "sober_apk" / compat::kGuestSplitApkFile);
  return listed && std::any_of(listed.entries.begin(), listed.entries.end(),
                               [&](const ZipEntry& candidate) {
                                 return candidate.name == entry;
                               });
}

bool NeedsRepair(const PayloadStoreResult& current) {
  if (current.host_abi_profile.empty()) return false;
  return MissesVoiceLibrary(current.payload_directory) ||
         LacksFmodBridge(current.compatibility_manifest);
}

PayloadStoreResult AddMissingVoiceLibrary(
    const UpdatePaths& paths, const PayloadStoreResult& staged,
    const ExpectedPayloadIdentity& identity,
    const std::filesystem::path& workspace) {
  if (!MissesVoiceLibrary(staged.payload_directory)) return staged;
  const std::filesystem::path apks = staged.payload_directory / "sober_apk";
  const std::filesystem::path split = apks / compat::kGuestSplitApkFile;
  PayloadStoreResult result = staged;
  StageTimer timer("restage-voice-library");
  const PreparedPayload prepared = PreparePayloadFromArchives(
      {apks / "base.apk", split}, identity, paths.signing_trust_manifest,
      workspace, "restage");
  if (!prepared) {
    result.error = "cannot add librobloxwebrtc.so: " + prepared.error;
    return result;
  }
  PayloadStore store(paths.data_root, paths.compatibility_manifest);
  const PayloadStoreResult restaged = store.Stage(prepared.directory);
  if (!restaged) {
    result.error = "cannot add librobloxwebrtc.so: " + restaged.error;
  } else if (restaged.payload_directory != staged.payload_directory) {
    result.error = "restaged payload identity changed";
  }
  return result;
}

RuntimeLocation LocateRuntime(const std::filesystem::path& updater) {
  const std::filesystem::path directory = updater.parent_path();
  RuntimeLocation location;
  location.launcher = directory / "mocktail";
  const std::string library = directory.parent_path().filename().string();
  if (directory.filename() == "mocktail" &&
      (library == "lib" || library == "lib64" || library == "libexec")) {
    const std::filesystem::path public_runtime =
        directory.parent_path().parent_path() / "bin/mocktail";
    std::error_code error;
    if (std::filesystem::is_regular_file(public_runtime, error)) {
      location.launcher = public_runtime;
    }
  }
  // The runtime beside the updater is the same build without any wrapper.
  std::error_code error;
  location.binary = std::filesystem::is_regular_file(directory / "mocktail", error)
                        ? directory / "mocktail"
                        : location.launcher;
  return location;
}

UpdateResult RunUpdate(const UpdatePaths& paths, const UpdateRequest& request,
                       const ApkProvider* source) {
  UpdateResult result;
  StageTimer total_timer("total");
  UpdateLock update_lock(paths.data_root, &result.error);
  if (!update_lock) return result;
  RemoveStaleWorkspaces(paths.cache_root / "downloads/native-updater");

  auto state = ReadStateFile(paths.data_root / "update.json");
  if (!state.is_object()) state = nlohmann::json::object();
  state["schema_version"] = 1;
  state["metadata_status"] = "unchecked";
  std::uint64_t supported_version_code = 0;
  const auto save_phase = [&](std::string_view phase) {
    state["phase"] = phase;
    state["updated_at"] = std::time(nullptr);
    (void)WriteStateFile(paths.data_root / "update.json", state);
  };
  const auto finish = [&]() {
    PayloadStore store(paths.data_root, paths.compatibility_manifest,
                       paths.runtime_binary);
    const auto active = store.InspectCurrent();
    state["active"] =
        active ? nlohmann::json{{"payload_id", active.payload_id},
                                {"version_name", active.version_name},
                                {"version_code", active.version_code}}
               : nlohmann::json(nullptr);
    result.stale =
        active &&
        active.version_code < std::max(
            supported_version_code, StoredVersion(state["latest_seen"]).version_code);
    result.outdated =
        active &&
        active.version_code < StoredVersion(state["latest_seen"]).version_code;
    state["message"] = result.message;
    state["error"] = result.error;
    state["stale"] = result.stale;
    if (!result)
      save_phase("error");
    else if (result.changed)
      save_phase(result.stale ? "blocked" : "current");
    else if (state["phase"] == "checking") {
      save_phase(state["metadata_status"] == "unavailable"
                     ? "metadata-unavailable"
                 : result.stale ? "blocked"
                                : "current");
    } else
      save_phase(state["phase"].get<std::string>());
    return result;
  };
  state["phase"] = "checking";
  const UpdateConfigResult configured = LoadUpdateConfig(paths.config_file);
  result.warnings = configured.warnings;
  if (!configured) {
    result.error = configured.error;
    return finish();
  }
  if (configured.config.source != "apk-pure" &&
      configured.config.source != "auto") {
    result.error = "native updater supports only the direct APK providers";
    return finish();
  }
  const CompatibilityCatalogResult catalog =
      LoadCompatibilityCatalog(paths.compatibility_manifest);
  if (!catalog) {
    result.error = catalog.error;
    return finish();
  }
  const auto preferred = PreferredSupportedProfile(catalog.profiles);
  if (!preferred.has_value()) {
    result.error = "no preferred supported Roblox profile is available";
    return finish();
  }
  supported_version_code = preferred->version_code;

  PayloadStore store(paths.data_root, paths.compatibility_manifest,
                     paths.runtime_binary);
  const PayloadStoreResult current =
      request.download_only
          ? store.InspectCurrent()
          : store.VerifyCurrent(
                paths.cache_root.empty()
                    ? std::filesystem::path()
                    : paths.cache_root / compat::kFileDigestRecordDirectory);
  PayloadStoreResult installed = current;
  if (!current && !current.payload_id.empty() &&
      !current.host_abi_profile.empty() &&
      !current.compatibility_manifest.empty()) {
    // Integrity was already checked. A receipt from an older runtime is still
    // a valid derivation reference, but it must pass probation again before it
    // can become runnable with this runtime.
    installed.error.clear();
  } else if (!current) {
    installed = store.InspectCurrent();
  }
  const ProviderChain providers = BuildProviderChain(paths);
  const ApkProvider& provider = source != nullptr ? *source : providers;
  if (request.force_run_latest) {
    UpdateResult unsafe =
        RunUnsafeLatest(paths, request, catalog.profiles, installed, &store,
                        provider);
    unsafe.warnings = std::move(result.warnings);
    result = std::move(unsafe);
    return finish();
  }
  if (!configured.config.automatic &&
      (request.startup_preflight || request.download_only)) {
    save_phase("disabled");
    if (current || request.download_only) {
      result.payload_id = current.payload_id;
      result.message = "automatic Roblox updates are disabled";
      return finish();
    }
    // A newer build sharing this data, such as the nightly, can leave a
    // Roblox version this build cannot run. Go back to the version before it.
    if (const PayloadStoreResult previous = store.Rollback(); previous) {
      const PayloadStoreResult verified = store.VerifyCurrent(
          paths.cache_root.empty()
              ? std::filesystem::path()
              : paths.cache_root / compat::kFileDigestRecordDirectory);
      if (verified) {
        result.payload_id = verified.payload_id;
        result.changed = true;
        result.message =
            "automatic Roblox updates are disabled; using the installed "
            "Roblox " + verified.version_name + " this version supports";
        return finish();
      }
    }
    result.error =
        "no runnable payload is installed and automatic updates are disabled";
    return finish();
  }
  std::optional<ProviderVersion> latest_version;
  // Startup skips discovery unless Roblox refuses the installed build.
  const bool check_latest =
      request.check_latest &&
      (!request.startup_preflight || request.install_waiting);
  if (request.startup_preflight && !check_latest) {
    state["metadata_status"] = "deferred";
  }
  if (check_latest) {
    Progress(request.progress_fd, "Checking Roblox...");
    const ProviderVersion latest = [&] {
      StageTimer timer("check-latest");
      return provider.CheckLatest();
    }();
    state["checked_at"] = std::time(nullptr);
    if (latest) {
      state["metadata_status"] = "available";
      latest_version = latest;
      if (StoredVersion(state["latest_seen"]).version_code <=
          latest.version_code) {
        state["latest_seen"] = {{"version_name", latest.version_name},
                                {"version_code", latest.version_code}};
      }
    } else {
      state["metadata_status"] = "unavailable";
      result.warnings.push_back("update metadata is temporarily unavailable: " +
                                latest.error);
    }
  }
  const ProviderVersion downloaded = StoredVersion(state["latest_downloaded"]);
  if (downloaded && (!latest_version ||
                     downloaded.version_code > latest_version->version_code) &&
      (!request.startup_preflight || current ||
       FindSupportedProfile(catalog.profiles, downloaded.version_name,
                             downloaded.version_code))) {
    const ExpectedPayloadIdentity identity{
        downloaded.version_name, downloaded.version_code, {}};
    if (FindStagedCandidate(paths, identity, false, false))
      latest_version = downloaded;
  }
  if (request.download_only && !latest_version) {
    result.payload_id = current.payload_id;
    result.message = "cannot discover a newer Roblox release";
    return finish();
  }
  // Startup skips discovery, so with nothing newer downloaded it only needs
  // the preferred supported version.
  const bool nothing_newer =
      latest_version ? current.version_code >= latest_version->version_code
                     : request.startup_preflight;
  const bool up_to_date = current && nothing_newer &&
                          current.version_code >= preferred->version_code;
  // Once per payload and runtime: a repair that cannot add the bridge, or
  // fails probation, must not repeat on every launch.
  const compat::BuildIdResult runtime_identity =
      compat::ReadElfBuildId(paths.runtime_binary.string());
  const nlohmann::json repair_marker = {
      {"payload_id", current.payload_id},
      {"runtime_build_id", runtime_identity.build_id}};
  const bool repair = up_to_date && !request.download_only &&
                      runtime_identity && installed &&
                      installed.payload_id == current.payload_id &&
                      !installed.host_abi_profile.empty() &&
                      state.value("repair_attempted", nlohmann::json()) !=
                          repair_marker &&
                      NeedsRepair(current);
  if (up_to_date && !repair) {
    result.payload_id = current.payload_id;
    result.message = "Roblox " + current.version_name + " is installed";
    if (!request.download_only) {
      auto keep = ReferencePayloadIds(paths, catalog.profiles);
      if (downloaded && state["latest_downloaded"].contains("payload_id") &&
          state["latest_downloaded"]["payload_id"].is_string()) {
        keep.push_back(
            state["latest_downloaded"]["payload_id"].get<std::string>());
      }
      result.message += CollectSupersededPayloads(&store, keep);
    }
    return finish();
  }
  // A working Roblox starts at once; Home's Update installs the newer one.
  if (request.startup_preflight && !request.install_waiting && current &&
      !repair) {
    result.payload_id = current.payload_id;
    result.message = "Roblox " + current.version_name +
                     " is installed; a newer Roblox waits for Update";
    return finish();
  }
  std::vector<UpdateCandidatePlan> plans;
  if (repair) {
    UpdateCandidatePlan plan;
    plan.identity = {current.version_name, current.version_code, std::nullopt};
    plan.reuse_installed = true;
    plan.origin = "repair";
    plans.push_back(std::move(plan));
    state["repair_attempted"] = repair_marker;
  } else {
    plans = PlanUpdateCandidates(
        catalog.profiles, *preferred,
        latest_version.has_value() ? &*latest_version : nullptr, current,
        installed);
  }
  if (plans.empty()) {
    if (!current) {
      result.error = "no Roblox payload is available to install";
      return finish();
    }
    result.payload_id = current.payload_id;
    result.message = "installed Roblox " + current.version_name + " (" +
                     std::to_string(current.version_code) + ") remains installed";
    return finish();
  }

  const std::filesystem::path workspace = UniqueDirectory(
      paths.cache_root / "downloads/native-updater", &result.error);
  if (!result.error.empty()) return finish();
  std::error_code filesystem_error;
  const auto cleanup = [&]() {
    std::filesystem::remove_all(workspace, filesystem_error);
  };

  // Read at launch: a newer Roblox that this Nightcap build failed to run
  // means Nightcap itself needs updating.
  const auto note_rejected = [&](const Candidate& candidate) {
    const compat::BuildIdResult runtime =
        compat::ReadElfBuildId(paths.runtime_binary.string());
    if (!runtime) return;
    // An older build's record must not hide a newer one's.
    const auto previous = state.find("latest_rejected");
    if (previous != state.end() && previous->is_object() &&
        previous->value("runtime_build_id", nlohmann::json()) ==
            runtime.build_id &&
        StoredVersion(*previous).version_code > candidate.staged.version_code) {
      return;
    }
    state["latest_rejected"] = {
        {"payload_id", candidate.staged.payload_id},
        {"version_name", candidate.staged.version_name},
        {"version_code", candidate.staged.version_code},
        {"runtime_build_id", runtime.build_id}};
  };
  // Every candidate's reason, so a failed install shows each one.
  std::string blocked;
  const auto block = [&](const std::string& reason) {
    blocked += (blocked.empty() ? "" : "; ") + reason;
  };
  // Background runs that already have a working Roblox leave a build alone
  // for a while after its download failed, so a blocked provider costs one
  // request per kRetryAfter instead of one per launch.
  const std::int64_t now = std::time(nullptr);
  nlohmann::json& retry = RetryStore(&state, paths.data_root, now);
  const bool back_off =
      (request.startup_preflight || request.download_only) && current;
  std::size_t attempt = 0;
  // Includes a rejected payload: it stays staged so the next launch
  // recognises it instead of downloading it again.
  std::vector<std::string> examined =
      ReferencePayloadIds(paths, catalog.profiles);
  for (const UpdateCandidatePlan& plan : plans) {
    const std::string description = PlanDescription(plan);
    ++attempt;
    Candidate candidate;
    bool rederive_installed = false;
    if (plan.reuse_installed) {
      candidate.staged = installed;
      candidate.identity = plan.identity;
      candidate.exact_supported = plan.exact_supported;
      candidate.profile = installed.host_abi_profile;
      candidate.compatibility = installed.compatibility_manifest;
      // Derived again from the shipped reference, which has the bridge.
      if (!plan.exact_supported &&
          LacksFmodBridge(installed.compatibility_manifest)) {
        candidate.profile.clear();
        candidate.compatibility.clear();
        rederive_installed = true;
      }
    } else {
      candidate =
          FindStagedCandidate(paths, plan.identity, plan.exact_supported);
      const std::string download_key =
          "download:" + std::to_string(plan.identity.version_code);
      if (!candidate && back_off && retry.contains(download_key)) {
        block(description + " was not downloaded again: it failed less than " +
              std::to_string(kRetryAfter.count()) + " hours ago");
        continue;
      }
      if (!candidate) {
        save_phase("downloading");
        candidate = DownloadCandidate(
            &provider, &store, plan.identity, plan.exact_supported, paths,
            workspace / ("candidate-" + std::to_string(attempt)),
            request.progress_fd);
        if (candidate) {
          retry.erase(download_key);
        } else {
          RecordRetry(&retry, download_key, now, candidate.error);
        }
      }
    }
    if (candidate) {
      const PayloadStoreResult restaged = AddMissingVoiceLibrary(
          paths, candidate.staged, candidate.identity,
          workspace / ("restage-" + std::to_string(attempt)));
      if (!restaged) candidate.error = restaged.error;
    }
    if (!candidate) {
      save_phase("blocked");
      block(description + " could not be prepared: " + candidate.error);
      continue;
    }
    examined.push_back(candidate.staged.payload_id);
    if (StoredVersion(state["latest_downloaded"]).version_code <=
        candidate.staged.version_code) {
      state["latest_downloaded"] = {
          {"payload_id", candidate.staged.payload_id},
          {"version_name", candidate.staged.version_name},
          {"version_code", candidate.staged.version_code}};
    }
    const std::string rejection_key =
        RejectionKey(paths, candidate, request.canary_graphics_backend);
    const bool rejected =
        (request.startup_preflight || request.download_only) && current &&
        !rejection_key.empty() && retry.contains(rejection_key);
    if (request.download_only && !rejected) {
      result.payload_id = current.payload_id;
      result.message = "Roblox " + candidate.staged.version_name +
                       " is downloaded; Update on Home installs it";
      save_phase("ready");
      cleanup();
      return finish();
    }
    if (rejected) {
      note_rejected(candidate);
      block(description + " cannot run with this Nightcap");
      continue;
    }

    save_phase("verifying");
    std::string candidate_error;
    // Only a build Nightcap cannot run at all; a failed test launch is not.
    bool candidate_rejected = false;
    const auto check_libraries = [&](const std::filesystem::path& reference) {
      const std::vector<std::string> added = NewNativeLibraries(
          reference, candidate.staged.payload_directory, &candidate_error);
      if (added.empty()) return;
      candidate_error = "it ships native libraries Nightcap does not load:";
      for (const std::string& name : added) candidate_error += " " + name;
      candidate_rejected = true;
    };
    if (!candidate.exact_supported) {
      check_libraries(paths.data_root / "payloads" /
                      (std::to_string(preferred->version_code) + "-" +
                       preferred->elf_build_id));
    }
    if (candidate_error.empty() && !candidate.exact_supported &&
        candidate.profile.empty()) {
      const ReferenceProfile reference = ResolveReference(
          paths, rederive_installed ? PayloadStoreResult{} : installed,
          catalog.profiles, &provider, &store, workspace,
          request.progress_fd);
      if (!reference) {
        candidate_error = reference.error;
      } else {
        // The preferred payload may not have been staged for the check above.
        check_libraries(reference.library.parent_path());
      }
      if (candidate_error.empty() && reference) {
        HostAbiDerivationOptions derivation;
        derivation.reference_library = reference.library;
        derivation.reference_profile = reference.profile;
        derivation.reference_compatibility_manifests =
            reference.compatibility_manifests;
        derivation.runtime_fallback_library =
            reference.runtime_fallback_library;
        derivation.candidate_payload_directory =
            candidate.staged.payload_directory;
        derivation.output_directory =
            workspace / ("derived-" + std::to_string(attempt));
        Progress(request.progress_fd,
                 "Checking latest Roblox compatibility...");
        const HostAbiDerivationResult derived = [&] {
          StageTimer timer("derive-host-abi");
          return DeriveHostAbiProfile(derivation);
        }();
        if (!derived) {
          candidate_error = derived.error;
          candidate_rejected = true;
        } else {
          candidate.profile = derived.profile;
          candidate.compatibility = derived.compatibility_manifest;
        }
      }
    }
    PayloadStoreResult promoted;
    TestLaunch test;
    if (candidate_error.empty()) {
      promoted = PromoteCandidate(paths, request, candidate, &store,
                                  &candidate_error, &test);
    }
    if (candidate_error.empty() && promoted) {
      // Only a test that ran and passed clears an earlier failure.
      const bool passed = request.run_canary && test.problem.empty();
      if (test.failed) {
        note_rejected(candidate);
      } else if (passed && StoredVersion(state["latest_rejected"]).version_code <=
                               promoted.version_code) {
        state.erase("latest_rejected");
      }
      result.changed = !current || current.payload_id != promoted.payload_id;
      result.payload_id = promoted.payload_id;
      const std::string label = "Roblox " + promoted.version_name + " (" +
                                std::to_string(promoted.version_code) + ")";
      if (candidate.exact_supported) {
        result.message = "installed exact-supported " + label;
      } else if (passed) {
        result.message = label + " passed two " +
                         std::string(CanaryGraphicsBackendName(
                             request.canary_graphics_backend)) +
                         " graphics canaries and is current";
      } else {
        result.message = "installed " + label +
                         (request.run_canary ? "" : " without a test launch");
      }
      if (!test.problem.empty()) result.message += "; " + test.problem;
      if (!blocked.empty()) result.message += "; " + blocked;
      result.message += CollectSupersededPayloads(&store, examined);
      cleanup();
      return finish();
    }
    if (candidate_rejected) {
      if (!rejection_key.empty()) {
        RecordRetry(&retry, rejection_key, now, candidate_error);
        // On disk now, as the marker file was: a crash before the end of the
        // run must not run the same failing canary again.
        (void)WriteStateFile(paths.data_root / "update.json", state);
      }
      note_rejected(candidate);
    }
    block(description + " was rejected: " + candidate_error);
  }

  cleanup();
  if (!current) {
    result.error = "no Roblox payload could be installed; " + blocked;
    return finish();
  }
  save_phase("blocked");
  result.payload_id = current.payload_id;
  result.stale = latest_version.has_value() &&
                 current.version_code < latest_version->version_code;
  result.message = "kept Roblox " + current.version_name + " (" +
                   std::to_string(current.version_code) + "); " + blocked;
  if (result.stale) {
    result.message += "; Roblox " + latest_version->version_name +
                      " is published, so this session can be rejected as "
                      "outdated";
  }
  return finish();
}

}  // namespace mocktail::update
