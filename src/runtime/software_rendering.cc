#include "runtime/software_rendering.h"

#include <cstdlib>

namespace nightcap {

SoftwareRendering UseSoftwareRendering() {
  const char* chosen = std::getenv("GSK_RENDERER");
  if (chosen != nullptr && *chosen != '\0') return {};
  const char* disabled = std::getenv("GDK_DISABLE");
  SoftwareRendering rendering{true, disabled != nullptr ? disabled : ""};
  std::string disable = rendering.user_gdk_disable;
  if (!disable.empty()) disable += ',';
  disable += "gl,vulkan";
  setenv("GSK_RENDERER", "cairo", 1);
  setenv("GDK_DISABLE", disable.c_str(), 1);
  return rendering;
}

}  // namespace nightcap
