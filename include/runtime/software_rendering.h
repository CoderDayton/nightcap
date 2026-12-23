#ifndef NIGHTCAP_RUNTIME_SOFTWARE_RENDERING_H_
#define NIGHTCAP_RUNTIME_SOFTWARE_RENDERING_H_

#include <string>

namespace nightcap {

struct SoftwareRendering {
  bool applied = false;
  std::string user_gdk_disable;
};

// Makes GTK draw this program on the CPU unless GSK_RENDERER is set. GTK's
// Vulkan crashes the window on some Intel and wlroots setups, and its GL
// aborts on others. Cairo alone isn't enough: GTK still sets up GL with it.
// Call before GTK starts.
SoftwareRendering UseSoftwareRendering();

}  // namespace nightcap

#endif  // NIGHTCAP_RUNTIME_SOFTWARE_RENDERING_H_
