#ifndef NIGHTCAP_UI_PLUGIN_STARTER_H_
#define NIGHTCAP_UI_PLUGIN_STARTER_H_

#include <string_view>
#include <vector>

namespace mocktail {
namespace ui {

struct StarterFile {
  std::string_view name;
  std::string_view contents;
};

// docs/plugins/examples/typescript-starter, built in at configure time.
const std::vector<StarterFile>& PluginStarterFiles();

}
}

#endif
