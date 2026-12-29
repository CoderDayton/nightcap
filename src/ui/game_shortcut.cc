#include "ui/game_shortcut.h"

#include <fstream>
#include <system_error>
#include <vector>

#include "runtime/appimage_menu_entry.h"
#include "runtime/json_file.h"
#include "ui/link_handler.h"

namespace nightcap::ui {
namespace {

namespace fs = std::filesystem;

constexpr std::string_view kFilePrefix = "io.github.CoderDayton.nightcap.place-";
constexpr std::string_view kFileSuffix = ".desktop";
// An Exec that differs from this key's command was edited by hand.
constexpr std::string_view kCommandKey = "X-Nightcap-Command";
constexpr std::string_view kPlaceKey = "X-Nightcap-Place";

std::vector<std::string> ReadLines(const fs::path& file) {
  std::vector<std::string> lines;
  std::ifstream input(file);
  for (std::string line; std::getline(input, line);) lines.push_back(line);
  return lines;
}

std::string Value(const std::vector<std::string>& lines, std::string_view key) {
  const std::string start = std::string(key) + "=";
  bool inside = false;
  for (const std::string& line : lines) {
    if (line.rfind('[', 0) == 0) {
      inside = line == "[Desktop Entry]";
    } else if (inside && line.rfind(start, 0) == 0) {
      return line.substr(start.size());
    }
  }
  return {};
}

// Empty when a link field sits mid-command, as in a Flatpak's export.
std::string WithoutLink(std::string command) {
  for (const std::string_view field : {" %u", " %U"}) {
    if (command.size() > field.size() &&
        command.compare(command.size() - field.size(), field.size(), field) ==
            0) {
      command.resize(command.size() - field.size());
    }
  }
  if (command.find(" %u") != std::string::npos ||
      command.find(" %U") != std::string::npos) {
    return {};
  }
  return command;
}

std::string StartCommand(const mocktail::runtime::Environment& environment,
                         const mocktail::runtime::RuntimePaths& paths,
                         const fs::path& program) {
  const fs::path app_image = mocktail::runtime::RunningAppImage(environment);
  if (app_image.empty()) {
    for (const fs::path& dir :
         mocktail::runtime::AppImageMenuPathsFor(environment, paths)
             .installed_entry_dirs) {
      std::string command =
          WithoutLink(Value(ReadLines(dir / kDesktopEntry), "Exec"));
      if (!command.empty()) return command;
    }
  }
  const std::string entry = mocktail::runtime::AppImageDesktopEntry(
      app_image.empty() ? program : app_image, "nightcap");
  std::vector<std::string> lines;
  for (std::size_t start = 0; start < entry.size();) {
    const std::size_t end = entry.find('\n', start);
    lines.push_back(entry.substr(start, end - start));
    start = end == std::string::npos ? entry.size() : end + 1;
  }
  return WithoutLink(Value(lines, "Exec"));
}

// A line break in `text` would start a key of its own.
std::string OneLine(std::string_view text) {
  std::string value;
  for (const char c : text) {
    const auto byte = static_cast<unsigned char>(c);
    if (c == '\\') value += '\\';
    value += byte < 0x20 || byte == 0x7f ? ' ' : c;
  }
  return value;
}

std::string ExecLine(const std::string& command, const std::string& place) {
  return command + " \"roblox://experiences/start?placeId=" + place + "\"";
}

mocktail::Status Unavailable(std::string message) {
  return mocktail::Status::Error(mocktail::StatusCode::kUnavailable,
                                 std::move(message));
}

// Plasma asks before it starts a desktop file that isn't executable.
mocktail::Status WriteShortcut(const fs::path& file, const std::string& text) {
  std::string failure;
  if (!mocktail::runtime::WriteFileAtomically(
          file, text, {"shortcut", "the shortcut", ".nightcap-shortcut-"},
          &failure)) {
    return Unavailable("Couldn't add the shortcut: " + failure);
  }
  std::error_code error;
  fs::permissions(file, fs::perms::owner_all, error);
  if (error) {
    return Unavailable("Couldn't make the shortcut runnable: " +
                       error.message());
  }
  return mocktail::Status::Ok();
}

fs::path IconFile(const GameShortcutPlaces& places, std::int64_t place_id) {
  return places.icons / ("place-" + std::to_string(place_id) + ".png");
}

}  // namespace

GameShortcutPlaces GameShortcutPlacesFor(
    const mocktail::runtime::Environment& environment,
    const mocktail::runtime::RuntimePaths& paths, const fs::path& program,
    const fs::path& desktop) {
  GameShortcutPlaces places;
  // A Flatpak can't write either folder.
  if (!CanChangeLinkHandler()) return places;
  places.applications =
      mocktail::runtime::AppImageMenuPathsFor(environment, paths)
          .applications_dir;
  std::error_code error;
  if (fs::is_directory(desktop, error) &&
      !fs::equivalent(desktop, paths.home(), error)) {
    places.desktop = desktop;
  }
  places.icons = paths.data_root() / "shortcuts";
  places.command = StartCommand(environment, paths, program);
  return places;
}

fs::path GameShortcutFile(const fs::path& folder, std::int64_t place_id) {
  return folder / (std::string(kFilePrefix) + std::to_string(place_id) +
                   std::string(kFileSuffix));
}

bool HasGameShortcut(const fs::path& folder, std::int64_t place_id) {
  std::error_code error;
  return !folder.empty() &&
         fs::exists(GameShortcutFile(folder, place_id), error);
}

mocktail::Status AddGameShortcut(const GameShortcutPlaces& places,
                                 const fs::path& folder, std::int64_t place_id,
                                 std::string_view name, const fs::path& icon) {
  if (folder.empty() || places.command.empty() || place_id <= 0) {
    return Unavailable("Nightcap can't add a shortcut here.");
  }
  std::string shown_icon = "io.github.CoderDayton.nightcap";
  std::error_code error;
  if (!icon.empty()) {
    fs::create_directories(places.icons, error);
    fs::copy_file(icon, IconFile(places, place_id),
                  fs::copy_options::overwrite_existing, error);
    if (!error) shown_icon = OneLine(IconFile(places, place_id).string());
  }
  const std::string place = std::to_string(place_id);
  return WriteShortcut(
      GameShortcutFile(folder, place_id),
      "[Desktop Entry]\nType=Application\nName=" + OneLine(name) +
          "\nComment=Play on Roblox\nIcon=" + shown_icon +
          "\nExec=" + ExecLine(places.command, place) +
          "\nTerminal=false\nCategories=Game;\n" + std::string(kPlaceKey) +
          "=" + place + "\n" + std::string(kCommandKey) + "=" + places.command +
          "\n");
}

mocktail::Status RemoveGameShortcut(const GameShortcutPlaces& places,
                                    const fs::path& folder,
                                    std::int64_t place_id) {
  std::error_code error;
  fs::remove(GameShortcutFile(folder, place_id), error);
  if (error) {
    return Unavailable("Couldn't remove the shortcut: " + error.message());
  }
  // The desktop and the app menu share the icon.
  if (!HasGameShortcut(places.applications, place_id) &&
      !HasGameShortcut(places.desktop, place_id)) {
    fs::remove(IconFile(places, place_id), error);
  }
  return mocktail::Status::Ok();
}

std::size_t RefreshGameShortcuts(const GameShortcutPlaces& places) {
  if (places.command.empty()) return 0;
  std::size_t rewritten = 0;
  for (const fs::path& folder : {places.applications, places.desktop}) {
    if (folder.empty()) continue;
    std::error_code error;
    for (fs::directory_iterator it(folder, error);
         !error && it != fs::directory_iterator(); it.increment(error)) {
      const std::string name = it->path().filename().string();
      if (name.rfind(kFilePrefix, 0) != 0 ||
          it->path().extension() != kFileSuffix) {
        continue;
      }
      const std::vector<std::string> lines = ReadLines(it->path());
      const std::string written = Value(lines, kCommandKey);
      const std::string place = Value(lines, kPlaceKey);
      if (written.empty() || written == places.command || place.empty()) {
        continue;
      }
      std::string text;
      bool edited = true;
      for (const std::string& line : lines) {
        if (line == "Exec=" + ExecLine(written, place)) {
          text += "Exec=" + ExecLine(places.command, place);
          edited = false;
        } else if (line == std::string(kCommandKey) + "=" + written) {
          text += std::string(kCommandKey) + "=" + places.command;
        } else {
          text += line;
        }
        text += '\n';
      }
      if (!edited && WriteShortcut(it->path(), text).ok()) ++rewritten;
    }
  }
  return rewritten;
}

}  // namespace nightcap::ui
