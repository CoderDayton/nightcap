// The launcher's Home and Servers pages and the Play bar under them.
#ifndef NIGHTCAP_UI_LAUNCHER_PAGES_H_
#define NIGHTCAP_UI_LAUNCHER_PAGES_H_

#include <gtk/gtk.h>

#include <filesystem>
#include <functional>
#include <string>
#include <string_view>

namespace mocktail::ui {

struct LauncherHost {
  std::filesystem::path servers_file;
  std::string roblox_version;
  std::string nightcap_version;
  std::function<std::string(std::string_view key)> value;
  std::function<bool(std::string_view key)> active;
  // Saves through the settings row of `key`, so Undo and the notice work.
  std::function<void(std::string_view key, const std::string& value)> set;
  // Saves a key no row shows.
  std::function<void(std::string_view key, const std::string& value)> save;
  std::function<void(std::string_view page)> open_page;
  // An empty link plays without joining.
  std::function<void(const std::string& link)> launch;
  std::function<void()> open_release_notes;
  std::function<void(const std::string& text)> toast;
};

struct LauncherPages {
  GtkWidget* home = nullptr;
  GtkWidget* servers = nullptr;
  GtkWidget* bar = nullptr;
  std::function<void()> refresh;
};

LauncherPages BuildLauncherPages(LauncherHost host);

}

#endif
