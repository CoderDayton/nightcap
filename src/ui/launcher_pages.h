// The launcher's Home and Servers pages and the Play bar under them.
#ifndef NIGHTCAP_UI_LAUNCHER_PAGES_H_
#define NIGHTCAP_UI_LAUNCHER_PAGES_H_

#include <gtk/gtk.h>

#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include "ui/game_shortcut.h"

namespace nightcap::ui {

// Shared by the launcher and settings pages, so content stays put between them.
inline constexpr int kPageMaxWidth = 900;
inline constexpr int kPageMargin = 14;
inline constexpr int kPageMarginTop = 24;

struct LauncherHost {
  std::filesystem::path servers_file;
  // Names and icons fetched for the places in the history.
  std::filesystem::path place_cache;
  GameShortcutPlaces shortcuts;
  std::string roblox_version;
  // What Play downloads while Roblox is missing.
  std::uint64_t roblox_download_bytes = 0;
  std::function<std::string(std::string_view key)> value;
  std::function<bool(std::string_view key)> active;
  // Saves through the settings row of `key`, so Undo and the notice work.
  std::function<void(std::string_view key, const std::string& value)> set;
  // Saves a key no row shows.
  std::function<void(std::string_view key, const std::string& value)> save;
  std::function<void(std::string_view page)> open_page;
  // An empty link plays without joining.
  std::function<void(const std::string& link)> launch;
  // Plays without joining, in VR.
  std::function<void()> play_vr;
  std::function<void(const std::string& text)> toast;
  // The Nightcap artwork at `size` pixels, or null.
  std::function<GtkWidget*(int size)> logo;
};

struct LauncherPages {
  GtkWidget* home = nullptr;
  GtkWidget* servers = nullptr;
  GtkWidget* bar = nullptr;
  // Beside Home's wordmark, for the window's version and update button.
  GtkWidget* version_slot = nullptr;
  // Flow boxes a narrow-window breakpoint sets to two tiles a line.
  std::vector<GtkWidget*> tile_rows;
  std::function<void()> refresh;
  // Grays Play while the game starts or is open.
  std::function<void(bool starting, bool running)> set_game_state;
  // Reads the server history again if a page showing it is open.
  std::function<void()> refresh_history;
  std::function<bool()> has_last_server;
  std::function<void()> rejoin_last_server;
  // Empty when others can't join the last server.
  std::function<std::string()> last_server_link;
  // Grays Play while Home's Update installs Roblox.
  std::function<void(bool updating)> set_updating;
  std::function<void(const std::string& version)> set_roblox_version;
};

LauncherPages BuildLauncherPages(LauncherHost host);

}  // namespace nightcap::ui

#endif  // NIGHTCAP_UI_LAUNCHER_PAGES_H_
