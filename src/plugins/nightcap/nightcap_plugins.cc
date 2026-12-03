#include "plugins/nightcap/nightcap_plugins.h"

#include <chrono>
#include <cstdio>

#include "runtime/helper_environment.h"
#include "runtime/helper_program.h"

#ifndef MOCKTAIL_PROJECT_VERSION
#define MOCKTAIL_PROJECT_VERSION "unknown"
#endif

extern char** environ;

namespace nightcap::plugins {

NightcapPlugins::NightcapPlugins(const mocktail::runtime::Environment& environment,
                                 const std::filesystem::path& config_root) {
  std::error_code missing;
  const std::filesystem::path dir = config_root / "plugins";
  // No folder, no plugins: nothing starts and nothing is logged.
  if (!std::filesystem::is_directory(dir, missing)) return;
  HostOptions options;
  options.plugins_dir = dir;
  options.helper = mocktail::runtime::FindHelperProgram(
      environment, "NIGHTCAP_PLUGINS_HELPER", "nightcap_plugins");
  if (options.helper.empty()) {
    std::fprintf(stderr, "[plugins] nightcap_plugins is missing; plugins are off\n");
    return;
  }
  for (char* entry : mocktail::runtime::BuildHelperEnvironment(environ)) {
    if (entry != nullptr) options.environment.emplace_back(entry);
  }
  options.edition = "nightcap";
  options.version = MOCKTAIL_PROJECT_VERSION;
  options.use_bwrap = true;
  host_ = std::make_unique<PluginHost>(std::move(options));
  host_->Start();
}

NightcapPlugins::~NightcapPlugins() {
  if (host_) host_->Shutdown(std::chrono::milliseconds(300));
}

void NightcapPlugins::Publish(std::string_view event,
                              const nlohmann::json& payload) {
  if (host_) host_->Publish(event, payload);
}

}
