#include "runtime/incompatible_software.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <fstream>
#include <string_view>
#include <system_error>

namespace mocktail::runtime {
namespace {

// Process names as /proc/<pid>/stat gives them, 15 characters at most.
constexpr std::array<std::string_view, 2> kProcessNames = {"linusware",
                                                           "lwlauncher"};
constexpr std::array<std::string_view, 1> kInstallFolders = {"linusware"};

std::string ProcessName(const std::filesystem::path& stat_file) {
  std::ifstream input(stat_file);
  std::string stat;
  std::getline(input, stat);
  const std::size_t open = stat.find('(');
  const std::size_t close = stat.rfind(')');
  if (open == std::string::npos || close == std::string::npos || close < open) {
    return {};
  }
  return stat.substr(open + 1, close - open - 1);
}

}  // namespace

std::string FindIncompatibleSoftware(const std::filesystem::path& proc_root,
                                     const std::filesystem::path& data_home) {
  std::error_code error;
  for (const std::string_view folder : kInstallFolders) {
    if (!data_home.empty() &&
        std::filesystem::exists(data_home / folder, error)) {
      return (data_home / folder).string() + " is installed";
    }
  }
  for (std::filesystem::directory_iterator entry(proc_root, error), end;
       !error && entry != end; entry.increment(error)) {
    const std::string pid = entry->path().filename().string();
    if (pid.empty() || !std::all_of(pid.begin(), pid.end(), [](char c) {
          return std::isdigit(static_cast<unsigned char>(c)) != 0;
        })) {
      continue;
    }
    const std::string name = ProcessName(entry->path() / "stat");
    if (std::find(kProcessNames.begin(), kProcessNames.end(), name) !=
        kProcessNames.end()) {
      return name + " is running";
    }
  }
  return {};
}

}  // namespace mocktail::runtime
