// What the launcher's Home and Servers pages show. No GTK, so it is tested
// without a display.
#ifndef NIGHTCAP_UI_LAUNCHER_MODEL_H_
#define NIGHTCAP_UI_LAUNCHER_MODEL_H_

#include <cstddef>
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

inline constexpr std::string_view kHomeBackgroundKey = "launcher.home_background";
inline constexpr char kHomeBackgroundVariable[] = "NIGHTCAP_HOME_BACKGROUND";
inline constexpr std::string_view kHomeBackgroundImageKey =
    "launcher.home_background_image";
inline constexpr char kHomeBackgroundImageVariable[] =
    "NIGHTCAP_HOME_BACKGROUND_IMAGE";

inline constexpr std::string_view kWindowOpacityKey = "launcher.window_opacity";
inline constexpr char kWindowOpacityVariable[] = "NIGHTCAP_WINDOW_OPACITY";
inline constexpr int kWindowOpacityMinimum = 50;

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

std::string ServerName(const nightcap::session::PastServer& server);
std::string ServerKind(const nightcap::session::PastServer& server);
std::string PlayedAgo(std::int64_t played, std::time_t now);

}  // namespace nightcap::ui

#endif  // NIGHTCAP_UI_LAUNCHER_MODEL_H_
