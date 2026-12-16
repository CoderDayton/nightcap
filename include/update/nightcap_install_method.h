#ifndef MOCKTAIL_UPDATE_NIGHTCAP_INSTALL_METHOD_H_
#define MOCKTAIL_UPDATE_NIGHTCAP_INSTALL_METHOD_H_

#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

namespace mocktail::update {

enum class InstallKind { kAppImage, kArch, kDeb, kRpm, kFlatpak, kNix, kSource };

std::string_view InstallKindName(InstallKind kind);

struct InstallMethod {
  InstallKind kind = InstallKind::kSource;
  std::filesystem::path appimage;
  // The system package owning the executable; only "nightcap" is a release.
  std::string package;
  std::string distro_version;
  bool self_update = false;
  // What the user runs instead, when Nightcap cannot update itself.
  std::string command;
  std::string reason;
};

struct InstallProbe {
  std::filesystem::path executable;
  std::optional<std::string> appimage_variable;
  bool flatpak = false;
  std::string os_id;
  std::string os_version_id;
  // `manager` is pacman, dpkg or rpm; nullopt when it owns no package there.
  std::function<std::optional<std::string>(std::string_view manager,
                                           const std::filesystem::path& path)>
      owner;
  std::function<bool(std::string_view program)> has_program;
  std::function<bool(const std::filesystem::path& file)> writable_regular_file;
};

InstallMethod DetectInstallMethod(const InstallProbe& probe);

InstallProbe SystemInstallProbe();

}  // namespace mocktail::update

#endif  // MOCKTAIL_UPDATE_NIGHTCAP_INSTALL_METHOD_H_
