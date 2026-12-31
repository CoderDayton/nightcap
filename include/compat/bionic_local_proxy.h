#ifndef MOCKTAIL_COMPAT_BIONIC_LOCAL_PROXY_H
#define MOCKTAIL_COMPAT_BIONIC_LOCAL_PROXY_H

#include <sys/socket.h>

#include <cstdint>

namespace mocktail::compat {

void SetNightcapLocalProxy(std::uint16_t port) noexcept;

}  // namespace mocktail::compat

// connect(). The program listening on the local proxy may then read this
// process's memory, which Yama otherwise allows only to its parents.
extern "C" int nightcap_bionic_connect(int socket, const sockaddr* address,
                                       socklen_t length);

#endif
