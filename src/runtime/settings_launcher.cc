#include "runtime/settings_launcher.h"

#include <unistd.h>

#include <cerrno>
#include <cstring>
#include <string>

#include "runtime/helper_program.h"

namespace mocktail {
namespace runtime {

std::filesystem::path FindSettingsWindow(const Environment& environment) {
  return FindHelperProgram(environment, "MOCKTAIL_SETTINGS_HELPER",
                           "mocktail_settings");
}

bool ExecSettingsWindow(const Environment& environment, bool settings_page,
                        const std::vector<std::string>& game_arguments,
                        std::string* error) {
  const std::filesystem::path helper = FindSettingsWindow(environment);
  if (helper.empty()) {
    *error = "the settings window program (mocktail_settings) is not "
             "installed";
    return false;
  }
  std::vector<std::string> strings = {helper.string()};
  if (settings_page) {
    strings.push_back("--page");
    strings.push_back("settings");
  }
  if (!game_arguments.empty()) {
    strings.push_back("--");
    strings.insert(strings.end(), game_arguments.begin(), game_arguments.end());
  }
  std::vector<char*> arguments;
  for (std::string& argument : strings) arguments.push_back(argument.data());
  arguments.push_back(nullptr);
  execv(helper.c_str(), arguments.data());
  *error = "cannot start the settings window: " +
           std::string(std::strerror(errno));
  return false;
}

}  // namespace runtime
}  // namespace mocktail
