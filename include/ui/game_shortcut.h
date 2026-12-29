// Desktop and app menu entries that join one game. No GTK, so they are tested
// without a display.
#ifndef NIGHTCAP_UI_GAME_SHORTCUT_H_
#define NIGHTCAP_UI_GAME_SHORTCUT_H_

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>

#include "mocktail/status.h"
#include "runtime/environment.h"
#include "runtime/runtime_paths.h"

namespace nightcap::ui {

struct GameShortcutPlaces {
  std::filesystem::path applications;
  // Empty when there is no desktop folder to write to.
  std::filesystem::path desktop;
  // Own copies: the place cache drops a game that leaves the server list.
  std::filesystem::path icons;
  std::string command;
};

GameShortcutPlaces GameShortcutPlacesFor(
    const mocktail::runtime::Environment& environment,
    const mocktail::runtime::RuntimePaths& paths,
    const std::filesystem::path& program, const std::filesystem::path& desktop);

std::filesystem::path GameShortcutFile(const std::filesystem::path& folder,
                                       std::int64_t place_id);
bool HasGameShortcut(const std::filesystem::path& folder, std::int64_t place_id);
// `name` is Roblox's, so anyone can have written it.
mocktail::Status AddGameShortcut(const GameShortcutPlaces& places,
                                 const std::filesystem::path& folder,
                                 std::int64_t place_id, std::string_view name,
                                 const std::filesystem::path& icon);
mocktail::Status RemoveGameShortcut(const GameShortcutPlaces& places,
                                    const std::filesystem::path& folder,
                                    std::int64_t place_id);
// Never overwrites a hand-edited Exec.
std::size_t RefreshGameShortcuts(const GameShortcutPlaces& places);

}

#endif
