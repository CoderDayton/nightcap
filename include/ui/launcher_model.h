// What the launcher's Home and Servers pages show. No GTK, so it is tested
// without a display.
#ifndef NIGHTCAP_UI_LAUNCHER_MODEL_H_
#define NIGHTCAP_UI_LAUNCHER_MODEL_H_

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <ctime>
#include <string>
#include <string_view>
#include <vector>

#include "runtime/server_history.h"
#include "ui/settings_model.h"

namespace nightcap::ui {

using mocktail::ui::Setting;

inline constexpr std::string_view kQuickSettingsKey = "launcher.quick_settings";
inline constexpr char kQuickSettingsVariable[] = "NIGHTCAP_QUICK_SETTINGS";
inline constexpr std::size_t kQuickSettingsMax = 4;
// The Play bar's "Skip launcher" switch.
inline constexpr std::string_view kOpenGameDirectlyKey = "launcher.open_game_directly";
inline constexpr std::string_view kCheckServersKey = "launcher.check_servers";
inline constexpr std::string_view kVrPlayButtonKey = "vr.play_button";

inline constexpr std::string_view kHomeBackgroundKey = "launcher.home_background";
inline constexpr char kHomeBackgroundVariable[] = "NIGHTCAP_HOME_BACKGROUND";
inline constexpr std::string_view kHomeBackgroundImageKey =
    "launcher.home_background_image";
inline constexpr char kHomeBackgroundImageVariable[] =
    "NIGHTCAP_HOME_BACKGROUND_IMAGE";

inline constexpr std::string_view kWindowOpacityKey = "launcher.window_opacity";
inline constexpr char kWindowOpacityVariable[] = "NIGHTCAP_WINDOW_OPACITY";
inline constexpr int kWindowOpacityMinimum = 50;

inline constexpr std::string_view kAfterPlayKey = "launcher.after_play";
inline constexpr char kAfterPlayVariable[] = "NIGHTCAP_AFTER_PLAY";
inline constexpr std::string_view kReopenAfterGameKey =
    "launcher.reopen_after_game";
inline constexpr char kReopenAfterGameVariable[] = "NIGHTCAP_REOPEN_AFTER_GAME";

enum class AfterPlay { kKeep, kMinimize, kClose };
// The saved choices, each overridden for one run by its variable (null when
// unset). An unknown choice keeps the launcher open.
AfterPlay AfterPlayInUse(std::string_view saved, const char* variable);
bool ReopensAfterGame(AfterPlay after_play, std::string_view saved,
                      const char* variable);

// Follows the game through its instance lock, which the launcher polls. The
// game is not the launcher's child, so there is no exit status to read.
class GameWatch {
 public:
  using Time = std::chrono::steady_clock::time_point;
  enum class Event { kNone, kShown, kClosed, kCrashed, kNotStarted };

  static constexpr std::chrono::seconds kQuiet{2};
  // Also for a restart, which may first mount an AppImage from a slow disk.
  static constexpr std::chrono::seconds kStartTimeout{30};

  void Launched(Time now);
  // `state` is what the lock file holds.
  Event Update(bool lock_held, std::string_view state, Time now);

  bool running() const { return running_; }
  // From Play until the game's window shows or the start fails.
  bool starting() const { return starting_; }

 private:
  bool running_ = false;
  bool starting_ = false;
  Time launched_;
  Time last_held_;
};

// The launcher window's opacity in percent, the variable winning for one run.
// 100, a solid window, for anything outside kWindowOpacityMinimum to 100.
int WindowOpacityInUse(std::string_view saved, const char* variable);

// What fills the banner at the top of Home.
enum class HomeBackground { kNightcap, kOff, kCustom };

struct HomeBackgroundChoice {
  HomeBackground kind = HomeBackground::kNightcap;
  // The picture; set only for kCustom.
  std::string image;
};

// The saved choice and picture, each overridden for one run by its variable
// (null when unset). Custom without an absolute picture is Off, and an
// unknown choice is the Nightcap scene.
HomeBackgroundChoice HomeBackgroundInUse(std::string_view saved, const char* variable,
                                         std::string_view saved_image,
                                         const char* image_variable);

struct QuickSettingCandidate {
  const Setting* setting = nullptr;
  std::string_view page_title;
  // Its group's title, or the page's when the group has none: "Frame rate"
  // alone does not say it is the overlay's.
  std::string_view context;
};

std::vector<QuickSettingCandidate> QuickSettingCandidates();
std::string_view QuickSettingContext(std::string_view key);

// The rows named in `saved`, in its order, without repeats or keys that are
// not candidates, cut to kQuickSettingsMax. The defaults when none is left.
std::vector<const Setting*> ChosenQuickSettings(std::string_view saved);
// `variable` (the environment's value, or null) wins for this run.
std::string_view QuickSettingsInUse(std::string_view saved, const char* variable);
std::string FormatQuickSettings(const std::vector<const Setting*>& settings);

struct ServerDay {
  std::string label;
  std::vector<nightcap::session::PastServer> servers;
};

std::vector<ServerDay> GroupServersByDay(
    const std::vector<nightcap::session::PastServer>& servers,
    std::time_t now);
// The newest rejoinable server of each place, up to `count`.
std::vector<nightcap::session::PastServer> RecentServers(
    const std::vector<nightcap::session::PastServer>& servers,
    std::size_t count);
// The last server's InviteLink, never an older server's.
std::string NewestInviteLink(
    const std::vector<nightcap::session::PastServer>& servers);

std::string ServerName(const nightcap::session::PastServer& server);
std::string ServerKind(const nightcap::session::PastServer& server);
std::string PlayedAgo(std::int64_t played, std::time_t now);

struct UpdateStripFacts {
  std::string roblox_installed;
  std::string roblox_newer;
  bool roblox_refused = false;
  bool roblox_updating = false;
  bool roblox_automatic = false;
  std::string nightcap_version;
  // Set while a newer Nightcap is out and not yet installed.
  std::string nightcap_latest;
  bool nightcap_can_install = false;
  bool nightcap_installing = false;
  bool game_running = false;
};

enum class UpdateStripAction { kNone, kRoblox, kNightcap, kNightcapHowTo };

// One line over Home, Roblox first; an empty title hides it.
struct UpdateStrip {
  std::string title;
  bool urgent = false;
  std::string button;
  bool button_enabled = true;
  UpdateStripAction action = UpdateStripAction::kNone;
};

UpdateStrip DescribeUpdateStrip(const UpdateStripFacts& facts);

// Whether to install the newer Roblox now, without waiting for Update.
// `tried` is the last release installed this way.
bool InstallsRobloxNow(const UpdateStripFacts& facts, std::string_view tried);

// On disk, so a release that will not install is not retried on every start.
std::string ReadAutoInstallTried(const std::filesystem::path& marker);
bool RememberAutoInstallTried(const std::filesystem::path& marker,
                              std::string_view version);

std::string DownloadSizeText(std::uint64_t bytes);
std::string HomeStatusText(bool game_starting, bool game_running,
                           std::string_view roblox_version,
                           std::uint64_t download_bytes);

}  // namespace nightcap::ui

#endif  // NIGHTCAP_UI_LAUNCHER_MODEL_H_
