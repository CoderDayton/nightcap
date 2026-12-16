#ifndef NIGHTCAP_PLUGINS_HOST_LAUNCH_H_
#define NIGHTCAP_PLUGINS_HOST_LAUNCH_H_

#include <sys/types.h>

#include <chrono>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace nightcap::plugins::host {

std::optional<std::filesystem::path> FindOnPath(
    const std::string& name, const std::vector<std::string>& environment);

bool InFlatpak(const std::vector<std::string>& environment);

// The bwrap command around `helper`, without the helper's own arguments.
std::vector<std::string> BwrapCommand(const std::filesystem::path& bwrap,
                                      const std::filesystem::path& helper);

struct Child {
  pid_t pid = -1;
  int socket = -1;
};

// Starts `command` with one end of a socketpair as its fd 0.
std::optional<Child> Spawn(const std::vector<std::string>& command,
                           const std::vector<std::string>& environment,
                           std::string* error);

// When `fd` is readable, the probe drains it and asks `requested`.
struct ProbeCancel {
  int fd = -1;
  std::function<bool()> requested;
};

// Runs `command --probe` and waits up to `timeout` for it to print "ok".
bool Probe(std::vector<std::string> command,
           const std::vector<std::string>& environment,
           std::chrono::milliseconds timeout, std::string* error,
           const ProbeCancel& cancel = {});

// SIGKILL after `grace` if the child has not exited, then reaps it.
void EndChild(pid_t pid, std::chrono::milliseconds grace);

}

#endif
