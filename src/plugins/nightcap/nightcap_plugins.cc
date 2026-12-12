#include "plugins/nightcap/nightcap_plugins.h"

#include <chrono>
#include <cstdio>

#include "plugins/launch_layers.h"
#include "plugins/nightcap/config_service.h"
#include "runtime/desktop_notification.h"
#include "runtime/helper_environment.h"
#include "runtime/helper_program.h"
#include "runtime/roblox_universe.h"
#include "window/window.h"

#ifndef MOCKTAIL_PROJECT_VERSION
#define MOCKTAIL_PROJECT_VERSION "unknown"
#endif

extern char** environ;

namespace nightcap::plugins {
namespace {

using mocktail::runtime::RobloxExperiencePresencePhase;

const char* PhaseName(RobloxExperiencePresencePhase phase) {
  switch (phase) {
    case RobloxExperiencePresencePhase::kJoining: return "joining";
    case RobloxExperiencePresencePhase::kPlaying: return "playing";
    case RobloxExperiencePresencePhase::kBrowsing: break;
  }
  return "browsing";
}

}

NightcapPlugins::NightcapPlugins(const mocktail::runtime::Environment& environment,
                                 const std::filesystem::path& config_root,
                                 const std::filesystem::path& config_file,
                                 const std::filesystem::path& data_root,
                                 std::int64_t account_user_id,
                                 mocktail::runtime::DiscordRpcSession& discord,
                                 mocktail::runtime::ServerMonitor& server)
    : config_file_(config_file), discord_(discord), server_(server) {
  std::error_code missing;
  const std::filesystem::path dir = config_root / "plugins";
  // No folder, no plugins: nothing starts and nothing is logged.
  if (!std::filesystem::is_directory(dir, missing)) return;
  HostOptions options;
  options.plugins_dir = dir;
  options.storage_dir = data_root / "plugins" / "storage";
  options.account_user_id = account_user_id;
  options.flags = AppliedFlags(
      environment.GetOr("MOCKTAIL_CLIENT_SETTINGS_OVERRIDES_JSON", "{}"),
      environment.GetOr("NIGHTCAP_FFLAG_SOURCES", "{}"));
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
  options.service = [this](const ServiceCall& call) { return Serve(call); };
  PanelRenderer::Options drawing;
  drawing.plugins_dir = dir;
  drawing.viewport = [] {
    const mocktail::window::WindowViewportSnapshot view =
        mocktail::window::GetWindowViewportSnapshot();
    if (!view.valid()) return PanelViewport{};
    return PanelViewport{view.pixel_width, view.pixel_height,
                         static_cast<float>(view.pixel_width) /
                             static_cast<float>(view.logical_width)};
  };
  drawing.glyphs = MakeTtfGlyphs();
  drawing.log = [](std::string_view line) {
    std::fprintf(stderr, "[plugins] %.*s\n", static_cast<int>(line.size()),
                 line.data());
  };
  panels_ = std::make_unique<PanelRenderer>(std::move(drawing));
  options.panels = panels_.get();
  host_ = std::make_unique<PluginHost>(std::move(options));
  host_->Start();
  media_ = std::make_unique<MediaWatcher>(
      [this](const nlohmann::json& track) { Publish("media.track", track); },
      [](std::string_view line) {
        std::fprintf(stderr, "[plugins] %.*s\n", static_cast<int>(line.size()),
                     line.data());
      });
  feed_ = std::make_unique<GamePhaseFeed>(
      &mocktail::runtime::LookUpUniverseId,
      [this](const nlohmann::json& payload) { Publish("game.phase", payload); });
  mocktail::window::SetFirstPresentListener(
      [](void* self) {
        static_cast<NightcapPlugins*>(self)->Publish("session.ready",
                                                     nlohmann::json::object());
      },
      this);
  server_.SetListener([this](const mocktail::runtime::ServerSnapshot& snapshot) {
    // The location and ping are measured only while a plugin may read them.
    const bool readers = host_->AnyRunningWith(Capability::kServerRead);
    server_.WantLocation(mocktail::runtime::ServerMonitor::Wanter::kPlugins, readers);
    server_.WantPing(mocktail::runtime::ServerMonitor::Wanter::kPlugins, readers);
    if (!snapshot.in_game) {
      Publish("server.info", nullptr);
      return;
    }
    const auto or_null = [](const std::string& text) {
      return text.empty() ? nlohmann::json() : nlohmann::json(text);
    };
    Publish("server.info",
            {{"address", or_null(snapshot.address)},
             {"port", snapshot.port},
             {"ping", snapshot.ping_ms ? nlohmann::json(*snapshot.ping_ms) : nlohmann::json()},
             {"fps", snapshot.fps},
             {"location", or_null(snapshot.location)}});
  });
}

NightcapPlugins::~NightcapPlugins() {
  if (host_) {
    mocktail::window::ClearFirstPresentListener();
    server_.SetListener(nullptr);
    server_.WantLocation(mocktail::runtime::ServerMonitor::Wanter::kPlugins, false);
    server_.WantPing(mocktail::runtime::ServerMonitor::Wanter::kPlugins, false);
  }
  // First: plugins' session.stop handlers can still call media.now through Serve.
  if (host_) host_->Shutdown(std::chrono::milliseconds(300));
  feed_.reset();
  media_.reset();
}

void NightcapPlugins::Publish(std::string_view event,
                              const nlohmann::json& payload) {
  if (host_) host_->Publish(event, payload);
}

mocktail::runtime::RobloxExperiencePresenceObserver NightcapPlugins::observer(
    mocktail::runtime::RobloxExperiencePresenceObserver next) {
  next_ = next;
  return {this, &NightcapPlugins::Notify};
}

void NightcapPlugins::Notify(void* context, RobloxExperiencePresencePhase phase,
                             const mocktail::runtime::RobloxExperienceLaunchRequest* request) {
  auto* self = static_cast<NightcapPlugins*>(context);
  // Only the place and the server: never access, link or reserved-server
  // codes, nor the launch data.
  if (self->feed_) {
    self->feed_->Notify(PhaseName(phase), request ? request->place_id : 0,
                        request ? request->game_instance_id : std::string());
  }
  if (self->next_.valid()) self->next_.notify(self->next_.context, phase, request);
}

ServiceReply NightcapPlugins::Serve(const ServiceCall& call) {
  const nlohmann::json& params = call.params;
  if (call.method == "media.now") {
    return {{}, media_ ? media_->Now() : nlohmann::json()};
  }
  if (call.method.rfind("config.", 0) == 0) {
    return ServeConfig(call, config_file_);
  }
  if (call.method == "notify.send") {
    // Named after the plugin, so it can't pass as Nightcap's own.
    mocktail::runtime::ShowDesktopNotification(
        call.plugin_name + ": " + params.value("title", ""),
        params.value("body", ""));
    return {};
  }
  std::optional<mocktail::runtime::DiscordRpcActivity> activity;
  if (call.method == "presence.set") {
    activity.emplace();
    activity->details = params.value("details", "");
    activity->state = params.value("state", "");
    activity->large_image = params.value("image", "");
    if (params.contains("startedAt")) {
      activity->start_timestamp = params["startedAt"].get<std::int64_t>() / 1000;
    }
  }
  std::string error;
  if (!discord_.SetPluginActivity(std::move(activity), &error)) {
    return {error, nullptr};
  }
  return {};
}

}
