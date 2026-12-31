#include "runtime/live_config.h"

#include <unistd.h>

#include <map>
#include <string>
#include <tuple>
#include <utility>

namespace mocktail::runtime {
namespace {

class CopiedEnvironment final : public Environment {
 public:
  CopiedEnvironment() {
    for (char** entry = environ; entry != nullptr && *entry != nullptr;
         ++entry) {
      const std::string text(*entry);
      const std::size_t split = text.find('=');
      if (split != std::string::npos) {
        values_.emplace(text.substr(0, split), text.substr(split + 1));
      }
    }
  }

  std::optional<std::string> Get(std::string_view name) const override {
    const auto found = values_.find(name);
    if (found == values_.end()) return std::nullopt;
    return found->second;
  }

 private:
  std::map<std::string, std::string, std::less<>> values_;
};

bool SameLive(const RuntimeConfig& a, const RuntimeConfig& b) {
  return a.input_capabilities().controller_deadzone ==
             b.input_capabilities().controller_deadzone &&
         a.input_capabilities().raw_mouse ==
             b.input_capabilities().raw_mouse &&
         a.input_capabilities().anti_afk == b.input_capabilities().anti_afk &&
         a.window().title == b.window().title &&
         a.performance().memory_limit_mb == b.performance().memory_limit_mb &&
         a.audio_output_device() == b.audio_output_device() &&
         a.audio_input_device() == b.audio_input_device() &&
         SameDiscordDisplay(a.discord_rpc(), b.discord_rpc());
}

}  // namespace

std::shared_ptr<const Environment> CopyProcessEnvironment() {
  return std::make_shared<CopiedEnvironment>();
}

// The on/off switch waits for a restart.
bool SameDiscordDisplay(const DiscordRpcConfig& a, const DiscordRpcConfig& b) {
  const auto shown = [](const DiscordRpcConfig& c) {
    return std::tie(c.application_id, c.show_place_name, c.show_elapsed_time, c.join_enabled,
                    c.public_servers_only, c.join_button_label, c.text.title,
                    c.text.browsing, c.text.joining, c.text.playing,
                    c.text.state, c.text.unknown_place, c.images.large,
                    c.images.large_text, c.images.small, c.images.small_text);
  };
  return shown(a) == shown(b);
}

LiveConfigReloader::LiveConfigReloader(
    std::filesystem::path file, std::shared_ptr<const Environment> environment,
    const RuntimeConfig& launched, const OverlayConfigReloader::Stamp& written)
    : file_(std::move(file)),
      environment_(std::move(environment)),
      current_(launched),
      written_(written) {}

std::optional<LiveConfigChange> LiveConfigReloader::Poll() {
  const OverlayConfigReloader::Stamp written =
      OverlayConfigReloader::StampOf(file_);
  if (written == written_) return std::nullopt;
  written_ = written;
  RuntimeConfigLoadResult loaded = LoadRuntimeConfig(*environment_, file_);
  if (!loaded || !loaded.file_loaded) return std::nullopt;
  LiveConfigChange change{current_, std::move(loaded.config)};
  current_ = change.after;
  if (SameLive(change.before, change.after)) return std::nullopt;
  return change;
}

}  // namespace mocktail::runtime
