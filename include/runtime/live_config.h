#ifndef MOCKTAIL_RUNTIME_LIVE_CONFIG_H_
#define MOCKTAIL_RUNTIME_LIVE_CONFIG_H_

#include <filesystem>
#include <memory>
#include <optional>

#include "runtime/environment.h"
#include "runtime/runtime_config.h"
#include "runtime/runtime_config_file.h"
#include "runtime/server_info.h"

namespace mocktail::runtime {

// Take before launch exports settings to the environment, or they outrank saves.
std::shared_ptr<const Environment> CopyProcessEnvironment();

struct LiveConfigChange {
  RuntimeConfig before;
  RuntimeConfig after;
};

bool SameDiscordDisplay(const DiscordRpcConfig& a, const DiscordRpcConfig& b);

class LiveConfigReloader final {
 public:
  LiveConfigReloader(std::filesystem::path file,
                     std::shared_ptr<const Environment> environment,
                     const RuntimeConfig& launched,
                     const OverlayConfigReloader::Stamp& written);

  std::optional<LiveConfigChange> Poll();

 private:
  std::filesystem::path file_;
  std::shared_ptr<const Environment> environment_;
  RuntimeConfig current_;
  OverlayConfigReloader::Stamp written_;
};

}  // namespace mocktail::runtime

#endif
