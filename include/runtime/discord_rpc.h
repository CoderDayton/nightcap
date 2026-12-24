#ifndef MOCKTAIL_RUNTIME_DISCORD_RPC_H_
#define MOCKTAIL_RUNTIME_DISCORD_RPC_H_

#include <cstdint>
#include <memory>
#include <optional>
#include <string>

#include "runtime/roblox_experience_presence.h"
#include "runtime/runtime_config.h"

namespace mocktail {
namespace runtime {

struct DiscordRpcActivity {
  std::string name;
  std::string details;
  std::string state;
  std::optional<int64_t> start_timestamp;
  std::string large_image;
  std::string large_text;
  std::string small_image;
  std::string small_text;
  std::string button_label;
  std::string button_url;
};

// site/join.html: opens the place and server after its '#' as a roblox:// link.
inline constexpr char kDiscordJoinPage[] =
    "https://coderdayton.github.io/nightcap/join.html";

bool IsPublicDiscordJoin(const RobloxExperienceLaunchRequest& request);
std::string BuildDiscordJoinUrl(const RobloxExperienceLaunchRequest& request);
DiscordRpcActivity BuildDiscordRpcActivity(
    const DiscordRpcConfig& config, RobloxExperiencePresencePhase phase,
    const RobloxExperienceLaunchRequest* request, std::string place_name,
    int64_t session_started_at, std::string place_icon_url = {},
    std::string creator_name = {});

// Maintains a direct, unauthenticated Discord Desktop RPC connection. The
// worker owns all network and IPC work; lifecycle notifications only replace
// a small in-memory snapshot and never block the Roblox main thread.
class DiscordRpcSession final {
 public:
  explicit DiscordRpcSession(DiscordRpcConfig config);
  ~DiscordRpcSession();

  DiscordRpcSession(const DiscordRpcSession&) = delete;
  DiscordRpcSession& operator=(const DiscordRpcSession&) = delete;

  bool Start(std::string* detail = nullptr);
  void Stop();
  // Applies what presence shows; not the on/off switch or application ID.
  void Reconfigure(const DiscordRpcConfig& config);
  RobloxExperiencePresenceObserver observer();

  // A plugin's activity, only while Nightcap's own status is off. Starts the
  // worker on first use; nullopt clears the activity.
  bool SetPluginActivity(std::optional<DiscordRpcActivity> activity,
                         std::string* error);

 private:
  class Impl;
  static void Notify(void* context, RobloxExperiencePresencePhase phase,
                     const RobloxExperienceLaunchRequest* request);

  std::unique_ptr<Impl> impl_;
};

}  // namespace runtime
}  // namespace mocktail

#endif  // MOCKTAIL_RUNTIME_DISCORD_RPC_H_
