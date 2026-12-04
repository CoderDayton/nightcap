#ifndef NIGHTCAP_UI_PLUGINS_PAGE_MODEL_H_
#define NIGHTCAP_UI_PLUGINS_PAGE_MODEL_H_

#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "plugins/capability.h"
#include "plugins/manifest.h"
#include "plugins/state_store.h"

namespace mocktail {
namespace ui {

// The Settings window's Plugins page, without GTK. It reads plugin folders
// the way the game does, and writes only state.json, prefs/ and the folders
// it creates or removes.

enum class PluginStatus {
  kOff,
  kOn,
  kStarting,
  kRunning,
  kNeedsApproval,
  kFailed,
};

std::string_view PluginStatusLabel(PluginStatus status);

struct PluginEntry {
  std::string id;
  std::filesystem::path folder;
  std::optional<nightcap::plugins::Manifest> manifest;
  std::string error;
  nightcap::plugins::PluginState state;
  PluginStatus status = PluginStatus::kOff;
  std::string status_detail;
  std::vector<std::string> log;

  std::string name() const;
  // Requested and not yet granted or decided for this version.
  std::vector<nightcap::plugins::Capability> undecided() const;
};

struct CodeFinding {
  std::string file;
  std::size_t line = 0;
  std::string what;
};

// Things a payload would try: leaving the sandbox, taking the account, or
// hiding its code. A hint for the install prompt, not proof either way.
std::vector<CodeFinding> ScanPluginCode(const std::map<std::string, std::string>& modules);

// An unpacked plugin waiting for the user's yes, in a dot folder the game skips.
struct StagedPlugin {
  std::filesystem::path folder;
  nightcap::plugins::Manifest manifest;
  std::vector<CodeFinding> findings;
  // Files a removed plugin with this id left behind. Install deletes them.
  bool leftovers = false;
  // From its flags.json: set at every launch while it's on, with no permission.
  std::vector<std::pair<std::string, std::string>> flags;
};

class PluginsDocument {
 public:
  PluginsDocument(std::filesystem::path plugins_dir, std::filesystem::path storage_dir);

  // False when state.json can't be read. Nothing is written until it is
  // reset: an unreadable file is never overwritten.
  bool Load(std::string* error);
  bool ResetState(std::string* error);

  const std::vector<PluginEntry>& plugins() const { return plugins_; }
  const PluginEntry* Find(std::string_view id) const;
  const std::filesystem::path& plugins_dir() const { return plugins_dir_; }

  bool SetEnabled(std::string_view id, bool enabled, std::string* error);
  bool SetHudHidden(std::string_view id, bool hidden, std::string* error);
  bool Decide(std::string_view id,
              const std::vector<nightcap::plugins::Capability>& granted,
              std::string* error);

  nlohmann::json Preferences(std::string_view id) const;
  bool SetPreference(std::string_view id, std::string_view key,
                     const nlohmann::json& value, std::string* error);

  std::vector<std::pair<std::string, std::string>> FlagsSetBy(std::string_view id) const;

  std::vector<std::filesystem::path> RemovedFiles(std::string_view id) const;
  bool Remove(std::string_view id, std::string* error);

  std::optional<std::string> Create(std::string_view name, std::string_view id,
                                    std::string* error);
  // A plugin folder, or a .zip of one. Nothing is installed until Install.
  std::optional<StagedPlugin> Stage(const std::filesystem::path& source,
                                    std::string* error);
  // Moves it in, switched on, with everything it asks for granted.
  bool Install(const StagedPlugin& staged, std::string* error);
  static void Discard(const StagedPlugin& staged);

 private:
  bool Change(std::string_view id,
              const std::function<void(nightcap::plugins::PluginState&)>& change,
              std::string* error);
  bool ForgetState(std::string_view id, std::string* error);
  bool ClearLeftovers(std::string_view id, std::string* error) const;

  std::filesystem::path plugins_dir_;
  std::filesystem::path storage_dir_;
  std::vector<PluginEntry> plugins_;
  bool state_unreadable_ = false;
};

// Deletes .import-* folders a killed Settings left: those over a day old.
void ClearStaleStaging(const std::filesystem::path& plugins_dir);

// A plugin id from a name: "Raid Timer" becomes "raid-timer". Empty when
// nothing usable is left.
std::string SuggestPluginId(std::string_view name);

}
}

#endif
