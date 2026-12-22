#ifndef MOCKTAIL_RUNTIME_PAYLOAD_UPDATE_PREFLIGHT_H_
#define MOCKTAIL_RUNTIME_PAYLOAD_UPDATE_PREFLIGHT_H_

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>

#include <nlohmann/json.hpp>

#include "runtime/environment.h"
#include "runtime/runtime_paths.h"

namespace mocktail {
namespace runtime {

struct PayloadUpdatePreflightResult {
  bool attempted = false;
  std::string error;
  // Last failure the updater reported on its own stderr. Empty when the
  // updater never ran or never explained itself.
  std::string details;

  explicit operator bool() const { return error.empty(); }
};

// Startup keeps a runnable Roblox unless `install_waiting`, set when Roblox
// refuses the installed build.
PayloadUpdatePreflightResult RunPayloadUpdatePreflight(
    const Environment& environment, const RuntimePaths& paths,
    bool force_run_latest = false, bool install_waiting = false);

struct LatestRoblox {
  std::string version_name;
  std::uint64_t version_code = 0;
};

// MOCKTAIL_SKIP_UPDATE_CHECK, or a Roblox of the user's own.
bool RobloxUpdateChecksOff(const Environment& environment);

// Asks the mirror for its newest Roblox. Downloads nothing and takes no update
// lock. Empty on failure, or when update checks are off.
LatestRoblox CheckLatestRoblox(const Environment& environment,
                               const RuntimePaths& paths);

// Home's Update: checks, downloads, installs and tests the newest Roblox.
PayloadUpdatePreflightResult RunRobloxUpdate(const Environment& environment,
                                             const RuntimePaths& paths);

// Turns the updater's failure into dialog text: its FAQ hint as a sentence
// first, then the underlying error without the updater's internal prefixes.
std::string DescribeUpdateFailure(std::string_view details);

// Roblox's answer to whether an app version is current: "Required",
// "Recommended" or "None". Empty when the reply has no answer.
std::string ReadRobloxUpgradeAction(const nlohmann::json& reply);

// Asks clientsettings.roblox.com, which needs no sign-in. Empty on failure.
std::string QueryRobloxUpgradeAction(const std::string& version_name,
                                     const std::atomic<bool>* cancel);

using UpgradeActionQuery = std::function<std::string(
    const std::string& version_name, const std::atomic<bool>* cancel)>;

// The installed Roblox version, e.g. "2.746.123"; empty when none is.
std::string ActiveVersionName(const RuntimePaths& paths);

struct NightcapUpdateNeed {
  bool required = false;
  std::string installed_roblox;
  std::string newest_roblox;
};

// Required when this build rejected the newest Roblox and Roblox refuses the
// installed one. Roblox is asked only when such a rejection is on record.
NightcapUpdateNeed AssessNightcapUpdateNeed(const RuntimePaths& paths,
                                            std::string_view runtime_build_id,
                                            const UpgradeActionQuery& ask_roblox);

struct NightcapUpdaterStatus {
  std::string error;
  std::string installed;
  std::string installed_pending;
  bool newer = false;
  bool can_install = false;
  std::string kind;
  std::string latest;
  std::string command;
  std::string note;
};

// kCached asks GitHub only when the last answer is 6 hours old; kOffline
// never asks; kForce always does.
enum class NightcapCheck { kCached, kOffline, kForce };

NightcapUpdaterStatus ReadNightcapUpdaterStatus(const Environment& environment,
                                                const RuntimePaths& paths,
                                                NightcapCheck check);

// `mocktail_updater nightcap install` behind the update progress window.
PayloadUpdatePreflightResult RunNightcapInstall(const Environment& environment,
                                                const RuntimePaths& paths);

class BackgroundPayloadUpdate final {
 public:
  ~BackgroundPayloadUpdate();
  // When `ask_roblox` says the active version needs an update, the first
  // check runs right away instead of after the startup delay.
  void Start(const Environment& environment, const RuntimePaths& paths,
             std::chrono::milliseconds interval = std::chrono::minutes(30),
             UpgradeActionQuery ask_roblox = {});
  void Stop();

 private:
  std::mutex mutex_;
  std::condition_variable wake_;
  std::thread worker_;
  bool stopped_ = false;
  std::atomic<bool> cancel_{false};
  int child_ = -1;
};

}  // namespace runtime
}  // namespace mocktail

#endif  // MOCKTAIL_RUNTIME_PAYLOAD_UPDATE_PREFLIGHT_H_
