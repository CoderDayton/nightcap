#include "compat/bionic_local_proxy.h"

#include <arpa/inet.h>
#include <dirent.h>
#include <netinet/in.h>
#include <sys/prctl.h>
#include <unistd.h>

#include <atomic>
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>

namespace mocktail::compat {
namespace {

struct CloseFolder {
  void operator()(DIR* folder) const { ::closedir(folder); }
};
using Folder = std::unique_ptr<DIR, CloseFolder>;

std::atomic<std::uint16_t> proxy_port{0};

// The socket this user has listening on 127.0.0.1:`port`, or on every
// address; 0 without one.
std::uint64_t Listener(std::uint16_t port) {
  constexpr unsigned kListening = 0x0a;
  std::ifstream table("/proc/net/tcp");
  std::string line;
  while (std::getline(table, line)) {
    std::uint32_t address = 0;
    unsigned local_port = 0, state = 0, user = 0;
    std::uint64_t inode = 0;
    if (std::sscanf(line.c_str(),
                    " %*u: %" SCNx32 ":%x %*x:%*x %x %*x:%*x %*x:%*x %*x %u "
                    "%*u %" SCNu64,
                    &address, &local_port, &state, &user, &inode) == 5 &&
        state == kListening && local_port == port && user == ::getuid() &&
        (address == htonl(INADDR_LOOPBACK) || address == INADDR_ANY)) {
      return inode;
    }
  }
  return 0;
}

bool Holds(const std::string& process, const std::string& socket) {
  const std::string path = "/proc/" + process + "/fd";
  const Folder files(::opendir(path.c_str()));
  if (!files) return false;
  while (const dirent* file = ::readdir(files.get())) {
    char target[64];
    const ssize_t length = ::readlinkat(::dirfd(files.get()), file->d_name,
                                        target, sizeof(target));
    if (length > 0 && std::string_view(target, static_cast<std::size_t>(
                                                   length)) == socket) {
      return true;
    }
  }
  return false;
}

pid_t Owner(std::uint64_t inode) {
  const std::string socket = "socket:[" + std::to_string(inode) + ']';
  const Folder processes(::opendir("/proc"));
  if (!processes) return 0;
  while (const dirent* process = ::readdir(processes.get())) {
    const pid_t pid = std::atoi(process->d_name);
    if (pid > 0 && pid != ::getpid() && Holds(process->d_name, socket)) {
      return pid;
    }
  }
  return 0;
}

void AllowLocalProxy(const sockaddr* address, socklen_t length) {
  const std::uint16_t port = proxy_port.load(std::memory_order_relaxed);
  if (port == 0 || address == nullptr || length < sizeof(sockaddr_in)) return;
  sockaddr_in peer;
  std::memcpy(&peer, address, sizeof(peer));
  if (peer.sin_family != AF_INET || peer.sin_port != htons(port) ||
      peer.sin_addr.s_addr != htonl(INADDR_LOOPBACK)) {
    return;
  }
  static std::mutex mutex;
  static std::uint64_t seen = 0;
  const std::lock_guard<std::mutex> lock(mutex);
  // A proxy that starts again listens on a new socket.
  const std::uint64_t socket = Listener(port);
  if (socket == 0 || socket == seen) return;
  seen = socket;
  if (const pid_t pid = Owner(socket)) ::prctl(PR_SET_PTRACER, pid, 0, 0, 0);
}

}  // namespace

void SetNightcapLocalProxy(std::uint16_t port) noexcept {
  proxy_port.store(port, std::memory_order_relaxed);
}

}  // namespace mocktail::compat

extern "C" int nightcap_bionic_connect(int socket, const sockaddr* address,
                                       socklen_t length) {
  mocktail::compat::AllowLocalProxy(address, length);
  return ::connect(socket, address, length);
}
