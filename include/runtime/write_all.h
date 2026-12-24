#ifndef MOCKTAIL_RUNTIME_WRITE_ALL_H_
#define MOCKTAIL_RUNTIME_WRITE_ALL_H_

#include <unistd.h>

#include <cerrno>
#include <cstddef>
#include <string_view>

namespace mocktail {
namespace runtime {

// A zero-length write fails without setting errno.
inline bool WriteAll(int descriptor, std::string_view bytes) {
  std::size_t offset = 0;
  while (offset < bytes.size()) {
    const ssize_t written =
        write(descriptor, bytes.data() + offset, bytes.size() - offset);
    if (written < 0) {
      if (errno == EINTR) {
        continue;
      }
      return false;
    }
    if (written == 0) {
      return false;
    }
    offset += static_cast<std::size_t>(written);
  }
  return true;
}

}  // namespace runtime
}  // namespace mocktail

#endif
