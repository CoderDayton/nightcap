#ifndef NIGHTCAP_PLUGINS_CONFIG_SERVICE_H_
#define NIGHTCAP_PLUGINS_CONFIG_SERVICE_H_

#include <filesystem>

#include "plugins/host.h"

namespace nightcap::plugins {

// config.get, config.set and config.all over the settings Settings marks live.
// A set is saved to `config_file`, which the running game then reloads.
ServiceReply ServeConfig(const ServiceCall& call,
                         const std::filesystem::path& config_file);

}

#endif  // NIGHTCAP_PLUGINS_CONFIG_SERVICE_H_
