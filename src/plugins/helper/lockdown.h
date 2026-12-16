#ifndef NIGHTCAP_PLUGINS_HELPER_LOCKDOWN_H_
#define NIGHTCAP_PLUGINS_HELPER_LOCKDOWN_H_

#include <string>

namespace nightcap::plugins::helper {

// Closes every descriptor above stderr, then installs a seccomp filter on the
// calling thread and every thread it starts afterwards: opening or changing
// files, making sockets, exec, fork and ptrace fail with EPERM. Call it before
// starting any thread.
bool LockDown(std::string* error);

}

#endif
