#ifndef MOCKTAIL_COMPAT_HOST_ABI_PROFILE_LOADER_H_
#define MOCKTAIL_COMPAT_HOST_ABI_PROFILE_LOADER_H_

#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "compat/host_abi_profile.h"

namespace mocktail::compat {

// The "host_abi_profile" of each roblox_compatibility.json entry. The built-in
// table is this, parsed from the catalog compiled into the binary, so an
// edited install cannot add a profile.
class HostAbiProfileCatalog {
 public:
  struct Entry;

  HostAbiProfileCatalog();
  ~HostAbiProfileCatalog();
  HostAbiProfileCatalog(HostAbiProfileCatalog&&) noexcept;
  HostAbiProfileCatalog& operator=(HostAbiProfileCatalog&&) noexcept;

  // An entry whose profile is invalid is left out and named in errors().
  static HostAbiProfileCatalog Parse(std::string_view catalog_json);
  const HostAbiProfile* Find(std::string_view build_id) const noexcept;
  const std::vector<std::string>& errors() const noexcept { return errors_; }

 private:
  std::vector<std::unique_ptr<Entry>> entries_;
  std::vector<std::string> errors_;
};

struct FileSha256Result {
  std::string sha256;
  std::string error;

  explicit operator bool() const noexcept { return error.empty(); }
};

// Approval receipts bind the profile, manifest, and payload to this digest.
// Runtime identity uses its Build ID because installation may rewrite RPATH.
FileSha256Result ComputeFileSha256(const std::string& path);

struct ExternalHostAbiProfileRequest {
  std::string profile_file;
  std::string payload_path;
  std::string compatibility_manifest_path;
  std::string expected_build_id;
  std::string approval_receipt_path;
  std::string digest_record_directory;
  bool candidate_canary = false;
  bool candidate_process_authorization = false;
  bool explicit_unverified_authorization = false;
};

struct ExternalHostAbiProfileResult {
  const HostAbiProfile* profile = nullptr;
  std::string payload_sha256;
  std::string profile_sha256;
  std::string error;

  explicit operator bool() const noexcept { return error.empty(); }
};

// Candidates require canary authorization; normal launches require an
// approval receipt. Built-in profiles always win.
ExternalHostAbiProfileResult LoadExternalHostAbiProfile(
    const ExternalHostAbiProfileRequest& request);

// An unset profile is a no-op. Candidates require both canary flags and the
// research CLI marker; approved profiles require a receipt and no canary flag.
ExternalHostAbiProfileResult InitializeHostAbiProfileFromEnvironment(
    const std::string& payload_path,
    const std::string& compatibility_manifest_path,
    const std::string& expected_build_id,
    bool explicit_unverified_authorization,
    const std::string& digest_record_directory = {});

const HostAbiProfile* FindLoadedExternalHostAbiProfile(
    std::string_view build_id) noexcept;

void SetHostAbiProfileHashingFaultForTesting(bool enabled) noexcept;

// Unregisters every loaded external profile, so a Build ID can load again.
// Pointers returned earlier stay valid.
void ResetLoadedExternalHostAbiProfilesForTesting() noexcept;

}  // namespace mocktail::compat

#endif  // MOCKTAIL_COMPAT_HOST_ABI_PROFILE_LOADER_H_
