#ifndef NIGHTCAP_PLUGINS_HELPER_SDK_SOURCE_H_
#define NIGHTCAP_PLUGINS_HELPER_SDK_SOURCE_H_

namespace nightcap::plugins::helper {

// nightcap:internal sets up console, timers and the call and event plumbing.
// nightcap:plugin is the module plugins import.
extern const char kInternalModule[];
extern const char kPluginModule[];

}

#endif
