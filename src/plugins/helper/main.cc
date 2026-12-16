// nightcap_plugins: runs plugin JavaScript for the game. The game passes one
// end of a socketpair as fd 0; stderr goes to the session log.
#include <poll.h>
#include <signal.h>
#include <sys/prctl.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <map>
#include <memory>
#include <string>
#include <type_traits>

#include "plugins/helper/lockdown.h"
#include "plugins/helper/runner.h"
#include "plugins/wire.h"

namespace {

using nightcap::plugins::DecodeMessage;
using nightcap::plugins::FrameReader;
using nightcap::plugins::Message;
using nightcap::plugins::helper::Outbox;
using nightcap::plugins::helper::PluginRunner;

constexpr int kSocket = 0;

}

int main(int argc, char** argv) {
  // `--probe` lets the game check that this binary starts at all, e.g. under
  // bwrap, before it hands over any plugin.
  if (argc > 1 && std::strcmp(argv[1], "--probe") == 0) {
    std::puts("ok");
    return 0;
  }
  prctl(PR_SET_PDEATHSIG, SIGKILL, 0, 0, 0);
  signal(SIGPIPE, SIG_IGN);
  // Before any plugin thread exists, so every one of them inherits it.
  std::string lockdown_error;
  if (!nightcap::plugins::helper::LockDown(&lockdown_error)) {
    std::fprintf(stderr, "[plugins] helper: no seccomp filter: %s\n",
                 lockdown_error.c_str());
    return 3;
  }

  Outbox outbox(kSocket);
  FrameReader reader;
  std::map<std::string, std::unique_ptr<PluginRunner>> runners;
  char buffer[64 * 1024];

  for (;;) {
    for (auto it = runners.begin(); it != runners.end();) {
      it = it->second->finished() ? runners.erase(it) : std::next(it);
    }
    pollfd socket{kSocket, POLLIN, 0};
    const int ready = poll(&socket, 1, 500);
    if (ready < 0 && errno == EINTR) continue;
    if (ready == 0) continue;
    const ssize_t got = ready > 0 ? read(kSocket, buffer, sizeof(buffer)) : -1;
    if (got < 0 && errno == EINTR) continue;
    if (got <= 0) break;
    reader.Append(buffer, static_cast<std::size_t>(got));
    while (auto frame = reader.Next()) {
      std::string error;
      auto message = DecodeMessage(*frame, &error);
      if (!message) {
        std::fprintf(stderr, "[plugins] helper: bad message: %s\n",
                     error.c_str());
        continue;
      }
      std::visit(
          [&](auto& value) {
            using T = std::decay_t<decltype(value)>;
            if constexpr (std::is_same_v<T, nightcap::plugins::Start>) {
              const std::string id = value.plugin;
              runners.erase(id);
              runners[id] = std::make_unique<PluginRunner>(std::move(value),
                                                           outbox);
            } else if constexpr (std::is_same_v<T, nightcap::plugins::Stop>) {
              const auto found = runners.find(value.plugin);
              if (found != runners.end()) found->second->RequestStop();
            } else if constexpr (std::is_same_v<T, nightcap::plugins::Event> ||
                                 std::is_same_v<T,
                                                nightcap::plugins::Response>) {
              const auto found = runners.find(value.plugin);
              if (found != runners.end()) {
                found->second->Deliver(std::move(value));
              }
            }
          },
          *message);
    }
    if (reader.failed()) {
      std::fprintf(stderr, "[plugins] helper: oversized frame, closing\n");
      break;
    }
  }
  // Destructors stop and join every plugin.
  runners.clear();
  return 0;
}
