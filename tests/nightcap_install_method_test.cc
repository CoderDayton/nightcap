#include <gtest/gtest.h>

#include <stdlib.h>

#include <filesystem>
#include <map>
#include <set>
#include <string>

#include "update/nightcap_install_method.h"

namespace mocktail::update {
namespace {

struct Machine {
  std::filesystem::path executable = "/usr/lib/mocktail/mocktail_updater";
  std::optional<std::string> appimage;
  bool flatpak = false;
  std::string os_id = "arch";
  std::string os_version_id;
  std::map<std::string, std::string> owners;
  std::set<std::string> programs = {"pkexec"};
  std::set<std::string> writable;

  InstallMethod Detect() const {
    InstallProbe probe;
    probe.executable = executable;
    probe.appimage_variable = appimage;
    probe.flatpak = flatpak;
    probe.os_id = os_id;
    probe.os_version_id = os_version_id;
    probe.owner = [this](std::string_view manager,
                         const std::filesystem::path&)
        -> std::optional<std::string> {
      const auto it = owners.find(std::string(manager));
      if (it == owners.end()) return std::nullopt;
      return it->second;
    };
    probe.has_program = [this](std::string_view program) {
      return programs.count(std::string(program)) != 0 ||
             owners.count(std::string(program)) != 0;
    };
    probe.writable_regular_file = [this](const std::filesystem::path& file) {
      return writable.count(file.string()) != 0;
    };
    return DetectInstallMethod(probe);
  }
};

TEST(NightcapInstallMethod, FlatpakIsUpdatedByFlatpak) {
  Machine machine;
  machine.flatpak = true;
  machine.executable = "/app/lib/mocktail/mocktail_updater";
  const InstallMethod method = machine.Detect();
  EXPECT_EQ(method.kind, InstallKind::kFlatpak);
  EXPECT_FALSE(method.self_update);
  EXPECT_EQ(method.command, "flatpak update io.github.CoderDayton.nightcap");
}

TEST(NightcapInstallMethod, WritableAppImageUpdatesItself) {
  Machine machine;
  machine.executable = "/tmp/.mount_NightcXYZ/usr/lib/mocktail/mocktail_updater";
  machine.appimage = "/home/u/Apps/Nightcap-x86_64.AppImage";
  machine.writable = {"/home/u/Apps/Nightcap-x86_64.AppImage"};
  const InstallMethod method = machine.Detect();
  EXPECT_EQ(method.kind, InstallKind::kAppImage);
  EXPECT_TRUE(method.self_update);
  EXPECT_EQ(method.appimage,
            std::filesystem::path("/home/u/Apps/Nightcap-x86_64.AppImage"));
}

TEST(NightcapInstallMethod, ReadOnlyAppImageSaysWhy) {
  Machine machine;
  machine.executable = "/tmp/.mount_NightcXYZ/usr/lib/mocktail/mocktail_updater";
  machine.appimage = "/opt/Nightcap-x86_64.AppImage";
  const InstallMethod method = machine.Detect();
  EXPECT_EQ(method.kind, InstallKind::kAppImage);
  EXPECT_FALSE(method.self_update);
  EXPECT_NE(method.reason.find("/opt/Nightcap-x86_64.AppImage"),
            std::string::npos);
}

// The release .pkg and the AUR source package are both "nightcap", so a
// pacman install never replaces itself; the AUR helper does it.
TEST(NightcapInstallMethod, ArchStaysWithTheAurHelper) {
  for (const char* name : {"nightcap", "nightcap-bin", "nightcap-git"}) {
    Machine machine;
    machine.owners = {{"pacman", name}};
    machine.programs = {"pkexec", "paru"};
    const InstallMethod method = machine.Detect();
    EXPECT_EQ(method.kind, InstallKind::kArch) << name;
    EXPECT_FALSE(method.self_update) << name;
    EXPECT_EQ(method.command, std::string("paru -S ") + name) << name;
  }
}

TEST(NightcapInstallMethod, ArchNamesTheAurHelperThatIsInstalled) {
  const std::pair<const char*, const char*> helpers[] = {
      {"yay", "yay -S nightcap-bin"},
      {"pikaur", "pikaur -S nightcap-bin"},
      {"aura", "aura -A nightcap-bin"},
      {"trizen", "trizen -S nightcap-bin"},
  };
  for (const auto& [helper, command] : helpers) {
    Machine machine;
    machine.owners = {{"pacman", "nightcap-bin"}};
    machine.programs = {"pkexec", helper};
    EXPECT_EQ(machine.Detect().command, command) << helper;
  }
  Machine both;
  both.owners = {{"pacman", "nightcap-bin"}};
  both.programs = {"yay", "paru"};
  EXPECT_EQ(both.Detect().command, "paru -S nightcap-bin");
}

TEST(NightcapInstallMethod, ArchWithoutAnAurHelperBuildsWithMakepkg) {
  Machine machine;
  machine.owners = {{"pacman", "nightcap-bin"}};
  machine.programs = {"pkexec"};
  const InstallMethod method = machine.Detect();
  EXPECT_EQ(method.command,
            "git clone https://aur.archlinux.org/nightcap-bin.git && "
            "cd nightcap-bin && makepkg -si");
  EXPECT_EQ(method.reason.find("AUR helper"), std::string::npos);
}

TEST(NightcapInstallMethod, DebAndFedoraRpmInstallThroughPkexec) {
  Machine deb;
  deb.os_id = "ubuntu";
  deb.owners = {{"dpkg", "nightcap"}};
  EXPECT_EQ(deb.Detect().kind, InstallKind::kDeb);
  EXPECT_TRUE(deb.Detect().self_update);

  Machine rpm;
  rpm.os_id = "fedora";
  rpm.os_version_id = "44";
  rpm.owners = {{"rpm", "nightcap"}};
  const InstallMethod method = rpm.Detect();
  EXPECT_EQ(method.kind, InstallKind::kRpm);
  EXPECT_TRUE(method.self_update);
  EXPECT_EQ(method.distro_version, "44");
}

TEST(NightcapInstallMethod, OtherPackagesAndRpmOutsideFedoraAreNotReplaced) {
  Machine suse;
  suse.os_id = "opensuse-tumbleweed";
  suse.owners = {{"rpm", "nightcap"}};
  EXPECT_EQ(suse.Detect().kind, InstallKind::kRpm);
  EXPECT_FALSE(suse.Detect().self_update);

  Machine distro;
  distro.os_id = "debian";
  distro.owners = {{"dpkg", "mocktail"}};
  EXPECT_FALSE(distro.Detect().self_update);
  EXPECT_NE(distro.Detect().reason.find("mocktail"), std::string::npos);
}

TEST(NightcapInstallMethod, PackagesNeedPkexec) {
  Machine machine;
  machine.os_id = "ubuntu";
  machine.programs.clear();
  machine.owners = {{"dpkg", "nightcap"}};
  const InstallMethod method = machine.Detect();
  EXPECT_EQ(method.kind, InstallKind::kDeb);
  EXPECT_FALSE(method.self_update);
  EXPECT_NE(method.reason.find("pkexec"), std::string::npos);
}

TEST(NightcapInstallMethod, NixAndSourceBuildsAreNotUpdated) {
  Machine nix;
  nix.executable = "/nix/store/abc-nightcap-0.6.0/lib/mocktail/mocktail_updater";
  EXPECT_EQ(nix.Detect().kind, InstallKind::kNix);
  EXPECT_FALSE(nix.Detect().self_update);

  Machine local;
  local.executable = "/home/u/.local/lib/mocktail/mocktail_updater";
  local.owners = {{"pacman", "nightcap"}};
  EXPECT_EQ(local.Detect().kind, InstallKind::kSource);
  EXPECT_FALSE(local.Detect().self_update);

  Machine unowned;
  EXPECT_EQ(unowned.Detect().kind, InstallKind::kSource);
}

TEST(NightcapInstallMethod, AppImageVariableCountsOnlyFromItsOwnMount) {
  std::error_code error;
  const std::filesystem::path self =
      std::filesystem::read_symlink("/proc/self/exe", error);
  ASSERT_FALSE(error);
  ::setenv("APPIMAGE", "/home/u/Other.AppImage", 1);
  ::setenv("APPDIR", "/tmp/.mount_Other", 1);
  EXPECT_FALSE(SystemInstallProbe().appimage_variable);
  ::unsetenv("APPDIR");
  EXPECT_FALSE(SystemInstallProbe().appimage_variable);
  ::setenv("APPDIR", (self.parent_path().string() + "/").c_str(), 1);
  EXPECT_EQ(SystemInstallProbe().appimage_variable,
            std::optional<std::string>("/home/u/Other.AppImage"));
  ::unsetenv("APPIMAGE");
  ::unsetenv("APPDIR");
}

}  // namespace
}  // namespace mocktail::update
