#ifndef NIGHTCAP_PLUGINS_NIGHTCAP_PLUGINS_H_
#define NIGHTCAP_PLUGINS_NIGHTCAP_PLUGINS_H_

#include <filesystem>
#include <memory>
#include <string_view>

#include <nlohmann/json.hpp>

#include "plugins/host.h"
#include "runtime/environment.h"

namespace nightcap::plugins {

// Nightcap's side of the plugin host. Going out of scope sends session.stop
// and gives plugins up to 300 ms to finish.
class NightcapPlugins {
 public:
  NightcapPlugins(const mocktail::runtime::Environment& environment,
                  const std::filesystem::path& config_root);
  ~NightcapPlugins();
  NightcapPlugins(const NightcapPlugins&) = delete;
  NightcapPlugins& operator=(const NightcapPlugins&) = delete;

  void Publish(std::string_view event, const nlohmann::json& payload);

 private:
  std::unique_ptr<PluginHost> host_;
};

}

#endif
