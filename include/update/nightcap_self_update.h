#ifndef MOCKTAIL_UPDATE_NIGHTCAP_SELF_UPDATE_H_
#define MOCKTAIL_UPDATE_NIGHTCAP_SELF_UPDATE_H_

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "update/http_download.h"
#include "update/nightcap_install_method.h"

namespace mocktail::update {

inline constexpr char kNightcapLatestReleaseUrl[] =
    "https://api.github.com/repos/CoderDayton/nightcap/releases/latest";
// GitHub allows 60 unauthenticated API requests an hour per address.
inline constexpr std::chrono::hours kNightcapCheckInterval{6};

struct NightcapUpdaterEnvironment {
  std::filesystem::path data_root;
  std::filesystem::path cache_root;
  std::string running_version;
  std::string public_key_pem;
  InstallMethod method;
  std::function<HttpBytesResult(const HttpTransferRequest&)> fetch;
  std::function<HttpDownloadResult(const HttpTransferRequest&,
                                   const std::filesystem::path&, int)>
      download;
  std::function<int(const std::vector<std::string>&)> run;
  std::function<std::int64_t()> now;
};

struct NightcapStatus {
  std::string installed;
  std::optional<std::string> latest;
  std::string installed_pending;
  std::string page;
  InstallMethod method;
  std::int64_t checked_at = 0;
  bool newer = false;
  bool can_install = false;
  std::string note;

  std::string ToJson() const;
};

// Asks GitHub at most every kNightcapCheckInterval unless `force`; `offline`
// answers only from the last check.
std::optional<NightcapStatus> CheckNightcapRelease(
    const NightcapUpdaterEnvironment& environment, bool force, bool offline,
    std::string* error);

// Removes the partial AppImage copy a stopped install left beside the
// AppImage. Does nothing while another install holds the lock.
void CleanUpInterruptedInstall(const NightcapUpdaterEnvironment& environment);

// Installs the newest release when it is newer than the running one, after
// checking SHA256SUMS against the release key and the download against it.
// Progress goes to `progress_fd` in the Roblox updater's format.
bool InstallNightcapRelease(const NightcapUpdaterEnvironment& environment,
                            int progress_fd, std::string* message,
                            std::string* error);

NightcapUpdaterEnvironment SystemNightcapUpdaterEnvironment(
    std::filesystem::path data_root, std::filesystem::path cache_root,
    std::string running_version, std::string public_key_pem);

}  // namespace mocktail::update

#endif  // MOCKTAIL_UPDATE_NIGHTCAP_SELF_UPDATE_H_
