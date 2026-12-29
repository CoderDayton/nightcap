#include "ui/game_shortcut.h"

#include <gtest/gtest.h>
#include <stdlib.h>

#include <filesystem>
#include <fstream>
#include <map>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>

namespace nightcap::ui {
namespace {

namespace fs = std::filesystem;

constexpr char kEntry[] = "io.github.CoderDayton.nightcap.desktop";
constexpr char kLink[] = " \"roblox://experiences/start?placeId=7\"\n";

class FakeEnvironment final : public mocktail::runtime::Environment {
 public:
  std::optional<std::string> Get(std::string_view name) const override {
    const auto found = values.find(std::string(name));
    if (found == values.end()) return std::nullopt;
    return found->second;
  }

  std::map<std::string, std::string> values;
};

void Write(const fs::path& path, const std::string& text) {
  fs::create_directories(path.parent_path());
  std::ofstream(path) << text;
}

std::string Read(const fs::path& path) {
  std::ostringstream text;
  text << std::ifstream(path).rdbuf();
  return text.str();
}

bool Holds(const std::string& text, const std::string& part) {
  return text.find(part) != std::string::npos;
}

class GameShortcut : public ::testing::Test {
 protected:
  void SetUp() override {
    std::string pattern = (fs::temp_directory_path() / "shortcut-XXXXXX").string();
    ASSERT_NE(mkdtemp(pattern.data()), nullptr);
    root_ = pattern;
    environment_.values = {{"HOME", (root_ / "home").string()},
                           {"XDG_DATA_HOME", (root_ / "data").string()},
                           {"XDG_DATA_DIRS", (root_ / "usr").string()}};
    fs::create_directories(root_ / "home/Desktop");
    Write(root_ / "cache/7.png", "PNG");
  }
  void TearDown() override { fs::remove_all(root_); }

  GameShortcutPlaces Places(const fs::path& desktop) const {
    return GameShortcutPlacesFor(
        environment_,
        mocktail::runtime::RuntimePaths::FromEnvironment(environment_),
        root_ / "opt/mocktail", desktop);
  }
  GameShortcutPlaces Places() const { return Places(root_ / "home/Desktop"); }

  // An AppImage as RunningAppImage sees one.
  void RunFromAppImage(const std::string& name) {
    Write(root_ / name, "");
    fs::permissions(root_ / name, fs::perms::owner_all);
    Write(root_ / "appdir" / kEntry, "");
    environment_.values["APPIMAGE"] = (root_ / name).string();
    environment_.values["APPDIR"] = (root_ / "appdir").string();
  }

  mocktail::Status Add(const GameShortcutPlaces& places, const fs::path& folder,
                       const std::string& name = "A Game") const {
    return AddGameShortcut(places, folder, 7, name, root_ / "cache/7.png");
  }

  fs::path root_;
  FakeEnvironment environment_;
};

TEST_F(GameShortcut, StartsNightcapTheWayTheUsersOwnMenuEntryDoes) {
  Write(root_ / "usr/applications" / kEntry,
        "[Desktop Entry]\nExec=env A=1 mocktail %u\n");
  EXPECT_EQ(Places().command, "env A=1 mocktail");

  Write(root_ / "data/applications" / kEntry,
        "[Desktop Entry]\nExec=/usr/local/bin/vpn-run /opt/mocktail %u\n"
        "[Desktop Action x]\nExec=other\n");
  const GameShortcutPlaces places = Places();
  ASSERT_TRUE(Add(places, places.desktop).ok());

  const fs::path file = GameShortcutFile(places.desktop, 7);
  EXPECT_TRUE(Holds(Read(file), std::string("\nExec=/usr/local/bin/vpn-run "
                                            "/opt/mocktail") +
                                    kLink))
      << Read(file);
  EXPECT_TRUE(Holds(Read(file), "\nName=A Game\n")) << Read(file);
  EXPECT_EQ(fs::status(file).permissions(), fs::perms::owner_all);
}

TEST_F(GameShortcut, StartsTheProgramWhenNoEntryCanSay) {
  Write(root_ / "usr/applications" / kEntry,
        "[Desktop Entry]\nExec=flatpak run x @@u %u @@\n");
  EXPECT_EQ(Places().command, "env SDL_VIDEODRIVER=wayland,x11 \"" +
                                  (root_ / "opt/mocktail").string() + "\"");
}

TEST_F(GameShortcut, AGamesNameCannotAddAKey) {
  const GameShortcutPlaces places = Places();
  ASSERT_TRUE(Add(places, places.desktop, "Obby\nExec=evil\r\\n[x]").ok());
  const std::string entry = Read(GameShortcutFile(places.desktop, 7));
  EXPECT_TRUE(Holds(entry, "\nName=Obby Exec=evil \\\\n[x]\n")) << entry;
  EXPECT_FALSE(Holds(entry, "\nExec=evil")) << entry;
}

TEST_F(GameShortcut, KeepsItsOwnIconUntilTheLastShortcutGoes) {
  const GameShortcutPlaces places = Places();
  ASSERT_TRUE(Add(places, places.desktop).ok());
  ASSERT_TRUE(Add(places, places.applications).ok());
  fs::remove(root_ / "cache/7.png");
  const fs::path icon = places.icons / "place-7.png";
  EXPECT_TRUE(Holds(Read(GameShortcutFile(places.desktop, 7)),
                    "\nIcon=" + icon.string() + "\n"));

  ASSERT_TRUE(RemoveGameShortcut(places, places.desktop, 7).ok());
  EXPECT_FALSE(HasGameShortcut(places.desktop, 7));
  EXPECT_EQ(Read(icon), "PNG");
  ASSERT_TRUE(RemoveGameShortcut(places, places.applications, 7).ok());
  EXPECT_FALSE(fs::exists(icon));
}

TEST_F(GameShortcut, FollowsAnAppImageThatMoved) {
  RunFromAppImage("Old.AppImage");
  const GameShortcutPlaces old = Places();
  ASSERT_TRUE(Add(old, old.desktop).ok());

  RunFromAppImage("New.AppImage");
  const GameShortcutPlaces moved = Places();
  EXPECT_EQ(RefreshGameShortcuts(moved), 1u);
  EXPECT_EQ(RefreshGameShortcuts(moved), 0u);
  const std::string entry = Read(GameShortcutFile(moved.desktop, 7));
  EXPECT_TRUE(Holds(entry, "New.AppImage\"" + std::string(kLink))) << entry;
  EXPECT_FALSE(Holds(entry, "Old.AppImage")) << entry;
}

TEST_F(GameShortcut, LeavesTheUsersOwnCommandAlone) {
  const GameShortcutPlaces places = Places();
  Write(GameShortcutFile(places.desktop, 7),
        "[Desktop Entry]\nExec=mine\nX-Nightcap-Place=7\n"
        "X-Nightcap-Command=old\n");
  EXPECT_EQ(RefreshGameShortcuts(places), 0u);
  EXPECT_TRUE(Holds(Read(GameShortcutFile(places.desktop, 7)), "\nExec=mine\n"));
}

TEST_F(GameShortcut, OffersNoDesktopWithoutAFolderOfItsOwn) {
  EXPECT_TRUE(Places(root_ / "home").desktop.empty());
  EXPECT_TRUE(Places(root_ / "missing").desktop.empty());
  EXPECT_TRUE(Places(fs::path()).desktop.empty());
  EXPECT_FALSE(Places().desktop.empty());
}

}  // namespace
}  // namespace nightcap::ui
