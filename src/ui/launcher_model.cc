#include "ui/launcher_model.h"

#include <time.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <fstream>
#include <set>

#include "runtime/single_instance_lock.h"

namespace nightcap::ui {

using namespace mocktail::ui;
namespace {

using nightcap::session::PastServer;

// Headless hides the game and skips the launcher, so Home could not undo it;
// the Play bar has its own skip switch.
constexpr std::array<std::string_view, 2> kNotQuickSettings = {
    "runtime.headless", kOpenGameDirectlyKey};

constexpr std::array<std::string_view, kQuickSettingsMax> kDefaultQuickSettings =
    {"graphics.frame_rate_limit", "overlay.fps",
     "integrations.discord_rpc.enabled", "input.raw_mouse"};

const Setting* Candidate(std::string_view key) {
  for (const QuickSettingCandidate& candidate : QuickSettingCandidates()) {
    if (candidate.setting->key == key) return candidate.setting;
  }
  return nullptr;
}

std::vector<const Setting*> Pick(const std::vector<std::string_view>& keys) {
  std::vector<const Setting*> chosen;
  for (const std::string_view key : keys) {
    const Setting* setting = Candidate(key);
    if (setting == nullptr ||
        std::find(chosen.begin(), chosen.end(), setting) != chosen.end()) {
      continue;
    }
    chosen.push_back(setting);
    if (chosen.size() == kQuickSettingsMax) break;
  }
  return chosen;
}

// Days from the local date of `then` to that of `now`.
int DaysBefore(std::time_t then, std::time_t now) {
  const auto noon = [](std::time_t time) {
    std::tm local{};
    localtime_r(&time, &local);
    local.tm_hour = 12;  // Noon, so a DST change cannot move the date.
    local.tm_min = 0;
    local.tm_sec = 0;
    local.tm_isdst = -1;
    return std::mktime(&local);
  };
  const double seconds = std::difftime(noon(now), noon(then));
  return static_cast<int>((seconds + 43200) / 86400);
}

std::string Format(std::time_t time, const char* format) {
  std::tm local{};
  localtime_r(&time, &local);
  char text[64] = {};
  std::strftime(text, sizeof(text), format, &local);
  return text;
}

std::string DayLabel(std::time_t then, std::time_t now) {
  const int days = DaysBefore(then, now);
  if (days <= 0) return "Today";
  if (days == 1) return "Yesterday";
  if (days < 7) return Format(then, "%A");
  // An older year is named, so last December is not taken for this one.
  const bool same_year = Format(then, "%Y") == Format(now, "%Y");
  std::string date = Format(then, same_year ? "%b %d" : "%b %d, %Y");
  const std::size_t day = date.find(' ') + 1;
  if (day != 0 && day + 1 < date.size() && date[day] == '0') {
    date.erase(day, 1);
  }
  return date;
}

std::vector<PastServer> RejoinableNewestFirst(
    const std::vector<PastServer>& servers) {
  std::vector<PastServer> kept;
  std::copy_if(servers.begin(), servers.end(), std::back_inserter(kept),
               nightcap::session::CanRejoin);
  std::stable_sort(kept.begin(), kept.end(),
                   [](const PastServer& a, const PastServer& b) {
                     return a.last_played > b.last_played;
                   });
  return kept;
}

std::string Count(long count, const char* unit) {
  return std::to_string(count) + " " + unit + (count == 1 ? "" : "s") + " ago";
}

}  // namespace

std::vector<QuickSettingCandidate> QuickSettingCandidates() {
  std::vector<QuickSettingCandidate> candidates;
  for (const SettingsPage& page : SettingsPages()) {
    for (const SettingsGroup& group : page.groups) {
      for (const Setting& setting : group.settings) {
        if ((setting.kind == SettingKind::kToggle ||
             setting.kind == SettingKind::kChoice ||
             setting.kind == SettingKind::kFrameRate) &&
            setting.confirm_off_body.empty() &&
            std::find(kNotQuickSettings.begin(), kNotQuickSettings.end(),
                      setting.key) == kNotQuickSettings.end()) {
          candidates.push_back({&setting, page.title,
                                group.title.empty() ? page.title : group.title});
        }
      }
    }
  }
  return candidates;
}

std::string_view QuickSettingContext(std::string_view key) {
  for (const QuickSettingCandidate& candidate : QuickSettingCandidates()) {
    if (candidate.setting->key == key) return candidate.context;
  }
  return {};
}

std::string_view QuickSettingsInUse(std::string_view saved, const char* variable) {
  return variable != nullptr ? std::string_view(variable) : saved;
}

AfterPlay AfterPlayInUse(std::string_view saved, const char* variable) {
  const std::string_view choice = variable != nullptr ? std::string_view(variable) : saved;
  if (choice == "minimize") return AfterPlay::kMinimize;
  return choice == "close" ? AfterPlay::kClose : AfterPlay::kKeep;
}

bool ReopensAfterGame(AfterPlay after_play, std::string_view saved,
                      const char* variable) {
  const std::string_view reopen = variable != nullptr ? std::string_view(variable) : saved;
  return after_play != AfterPlay::kKeep && (reopen == "true" || reopen == "1");
}

void GameWatch::Launched(Time now) {
  starting_ = true;
  launched_ = now;
}

GameWatch::Event GameWatch::Update(bool lock_held, std::string_view state, Time now) {
  if (lock_held) {
    running_ = true;
    last_held_ = now;
    if (starting_ && state == mocktail::runtime::kNightcapInstanceShown) {
      starting_ = false;
      return Event::kShown;
    }
    return Event::kNone;
  }
  if (running_) {
    const bool restarting = state == mocktail::runtime::kNightcapInstanceRestarting;
    if (now - last_held_ < (restarting ? kStartTimeout : kQuiet)) return Event::kNone;
    running_ = false;
    starting_ = false;
    if (state == mocktail::runtime::kNightcapInstanceClosed) return Event::kClosed;
    // Without a window yet, it failed to start.
    return state.empty() || restarting ? Event::kNotStarted : Event::kCrashed;
  }
  if (starting_ && now - launched_ >= kStartTimeout) {
    starting_ = false;
    return Event::kNotStarted;
  }
  return Event::kNone;
}

int WindowOpacityInUse(std::string_view saved, const char* variable) {
  const std::string_view text = variable != nullptr ? std::string_view(variable) : saved;
  int percent = 0;
  const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), percent);
  if (text.empty() || error != std::errc() || end != text.data() + text.size() ||
      percent < kWindowOpacityMinimum || percent > 100) {
    return 100;
  }
  return percent;
}

HomeBackgroundChoice HomeBackgroundInUse(std::string_view saved, const char* variable,
                                         std::string_view saved_image,
                                         const char* image_variable) {
  const std::string_view kind = variable != nullptr ? std::string_view(variable) : saved;
  const std::string_view image =
      image_variable != nullptr ? std::string_view(image_variable) : saved_image;
  HomeBackgroundChoice choice;
  if (kind == "off") {
    choice.kind = HomeBackground::kOff;
  } else if (kind == "custom") {
    if (image.empty() || image.front() != '/') {
      choice.kind = HomeBackground::kOff;
    } else {
      choice.kind = HomeBackground::kCustom;
      choice.image = std::string(image);
    }
  }
  return choice;
}

std::vector<const Setting*> ChosenQuickSettings(std::string_view saved) {
  std::vector<std::string_view> keys;
  while (!saved.empty()) {
    const std::size_t comma = saved.find(',');
    keys.push_back(saved.substr(0, comma));
    saved.remove_prefix(comma == std::string_view::npos ? saved.size()
                                                        : comma + 1);
  }
  std::vector<const Setting*> chosen = Pick(keys);
  if (chosen.empty()) {
    chosen = Pick({kDefaultQuickSettings.begin(), kDefaultQuickSettings.end()});
  }
  return chosen;
}

std::string FormatQuickSettings(const std::vector<const Setting*>& settings) {
  std::string saved;
  for (const Setting* setting : settings) {
    if (!saved.empty()) saved += ',';
    saved += setting->key;
  }
  return saved;
}

std::vector<ServerDay> GroupServersByDay(const std::vector<PastServer>& servers,
                                         std::time_t now) {
  std::vector<ServerDay> days;
  for (PastServer& server : RejoinableNewestFirst(servers)) {
    std::string label =
        DayLabel(static_cast<std::time_t>(server.last_played), now);
    if (days.empty() || days.back().label != label) {
      days.push_back({std::move(label), {}});
    }
    days.back().servers.push_back(std::move(server));
  }
  return days;
}

std::vector<PastServer> RecentServers(const std::vector<PastServer>& servers,
                                      std::size_t count) {
  std::vector<PastServer> recent;
  std::set<std::int64_t> places;
  for (PastServer& server : RejoinableNewestFirst(servers)) {
    if (recent.size() == count) break;
    if (places.insert(server.place_id).second) {
      recent.push_back(std::move(server));
    }
  }
  return recent;
}

std::string NewestInviteLink(const std::vector<PastServer>& servers) {
  const auto newest = std::max_element(servers.begin(), servers.end(),
                                       [](const PastServer& a, const PastServer& b) {
                                         return a.last_played < b.last_played;
                                       });
  return newest == servers.end() ? std::string() : nightcap::session::InviteLink(*newest);
}

std::string ServerName(const PastServer& server) {
  return server.place_name.empty()
             ? "Place " + std::to_string(server.place_id)
             : server.place_name;
}

std::string ServerKind(const PastServer& server) {
  if (server.public_server) return "Public";
  return server.join_type == "reserved" ? "Reserved" : "Private";
}

bool InstallsRobloxNow(const UpdateStripFacts& facts, std::string_view tried) {
  // No installed Roblox means a first install, which waits for the user.
  return facts.roblox_automatic && !facts.roblox_updating &&
         !facts.game_running && !facts.nightcap_installing &&
         !facts.roblox_installed.empty() && !facts.roblox_newer.empty() &&
         facts.roblox_newer != tried;
}

std::string ReadAutoInstallTried(const std::filesystem::path& marker) {
  std::ifstream file(marker);
  std::string version;
  file >> version;
  return version;
}

bool RememberAutoInstallTried(const std::filesystem::path& marker,
                              std::string_view version) {
  std::error_code error;
  std::filesystem::create_directories(marker.parent_path(), error);
  std::ofstream file(marker);
  file << version << '\n';
  return file.flush().good();
}

UpdateStrip DescribeUpdateStrip(const UpdateStripFacts& facts) {
  UpdateStrip strip;
  constexpr std::string_view kWaits = " Update once the game closes.";
  if (facts.roblox_updating) {
    strip.title = "Updating Roblox…";
  } else if (!facts.roblox_newer.empty() && !facts.roblox_installed.empty()) {
    strip.urgent = facts.roblox_refused;
    strip.title = strip.urgent ? "Roblox " + facts.roblox_installed +
                                     " is too old to join games."
                               : "Roblox " + facts.roblox_newer + " is out.";
    if (facts.game_running) {
      strip.title += kWaits;
    } else {
      strip.title += strip.urgent ? " Roblox " + facts.roblox_newer + " is out."
                                  : " You have " + facts.roblox_installed + ".";
    }
    strip.button = "Update";
    strip.button_enabled = !facts.game_running;
    strip.action = UpdateStripAction::kRoblox;
  } else if (facts.nightcap_installing) {
    strip.title = "Updating Nightcap…";
  } else if (!facts.nightcap_latest.empty()) {
    strip.title = "Nightcap " + facts.nightcap_latest + " is out.";
    if (facts.nightcap_can_install) {
      strip.button = "Update";
      strip.button_enabled = !facts.game_running;
      strip.action = UpdateStripAction::kNightcap;
    } else {
      strip.button = "How to update";
      strip.action = UpdateStripAction::kNightcapHowTo;
    }
    strip.title += facts.nightcap_can_install && facts.game_running
                       ? std::string(kWaits)
                       : " You have " + facts.nightcap_version + ".";
  }
  return strip;
}

std::string DownloadSizeText(std::uint64_t bytes) {
  constexpr std::uint64_t kMegabyte = 1000 * 1000;
  constexpr std::uint64_t kGigabyte = 1000 * kMegabyte;
  if (bytes >= kGigabyte) {
    const std::uint64_t tenths = (bytes + kGigabyte / 20) / (kGigabyte / 10);
    return std::to_string(tenths / 10) + "." + std::to_string(tenths % 10) + " GB";
  }
  return std::to_string(std::max<std::uint64_t>(1, (bytes + kMegabyte / 2) / kMegabyte)) +
         " MB";
}

std::string HomeStatusText(bool game_starting, bool game_running,
                           std::string_view roblox_version,
                           std::uint64_t download_bytes) {
  if (game_starting) return "Starting Roblox…";
  if (game_running) return "Nightcap is running";
  if (!roblox_version.empty()) return "Ready · Roblox " + std::string(roblox_version);
  std::string text = "Roblox downloads when you play";
  if (download_bytes > 0) text += " · " + DownloadSizeText(download_bytes);
  return text;
}

std::string PlayedAgo(std::int64_t played, std::time_t now) {
  const std::time_t then = static_cast<std::time_t>(played);
  const long seconds = static_cast<long>(std::difftime(now, then));
  if (seconds < 60) return "Just now";
  if (seconds < 3600) return Count(seconds / 60, "minute");
  if (DaysBefore(then, now) == 0) return Count(seconds / 3600, "hour");
  return DayLabel(then, now);
}

}  // namespace nightcap::ui
