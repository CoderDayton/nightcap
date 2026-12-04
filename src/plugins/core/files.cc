#include "plugins/core/files.h"

#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <cstring>
#include <thread>
#include <vector>

namespace nightcap::plugins::files {
namespace {

std::string Describe(const std::filesystem::path& path, const char* what) {
  return path.string() + ": " + what + ": " + std::strerror(errno);
}

}  // namespace

ReadResult ReadRegularFile(const std::filesystem::path& path,
                           std::size_t max_bytes) {
  ReadResult result;
  const int descriptor =
      open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
  if (descriptor < 0) {
    if (errno == ENOENT) return result;
    result.status = ReadStatus::kError;
    result.error = errno == ELOOP ? path.string() + ": is a link"
                                  : Describe(path, "open");
    return result;
  }
  result.status = ReadStatus::kError;
  struct stat status {};
  if (fstat(descriptor, &status) != 0 || !S_ISREG(status.st_mode)) {
    result.error = path.string() + ": not a regular file";
  } else if (static_cast<std::size_t>(status.st_size) > max_bytes) {
    result.error = path.string() + ": " + std::to_string(status.st_size) +
                   " bytes; the limit is " + std::to_string(max_bytes) +
                   " bytes";
  } else {
    std::array<char, 8192> buffer{};
    for (;;) {
      const ssize_t size = read(descriptor, buffer.data(), buffer.size());
      if (size < 0 && errno == EINTR) continue;
      if (size < 0) {
        result.error = Describe(path, "read");
        break;
      }
      if (size == 0) {
        result.status = ReadStatus::kOk;
        break;
      }
      if (result.contents.size() + static_cast<std::size_t>(size) > max_bytes) {
        result.error = path.string() + ": grew past " +
                       std::to_string(max_bytes) + " bytes while reading";
        break;
      }
      result.contents.append(buffer.data(), static_cast<std::size_t>(size));
    }
  }
  close(descriptor);
  if (result.status != ReadStatus::kOk) result.contents.clear();
  return result;
}

bool WriteFileAtomically(const std::filesystem::path& path,
                         std::string_view contents, mode_t mode,
                         std::string* error, bool durable) {
  std::error_code code;
  std::filesystem::create_directories(path.parent_path(), code);
  if (code) {
    *error = path.parent_path().string() + ": " + code.message();
    return false;
  }
  std::string pattern = path.string() + ".XXXXXX";
  std::vector<char> temporary(pattern.begin(), pattern.end());
  temporary.push_back('\0');
  const int descriptor = mkostemp(temporary.data(), O_CLOEXEC);
  if (descriptor < 0) {
    *error = Describe(path, "create temporary file");
    return false;
  }
  bool written = fchmod(descriptor, mode) == 0;
  std::size_t offset = 0;
  while (written && offset < contents.size()) {
    const ssize_t size =
        write(descriptor, contents.data() + offset, contents.size() - offset);
    if (size < 0 && errno == EINTR) continue;
    if (size <= 0) {
      written = false;
      break;
    }
    offset += static_cast<std::size_t>(size);
  }
  written = written && (!durable || fsync(descriptor) == 0);
  if (!written) *error = Describe(path, "write");
  close(descriptor);
  if (written && rename(temporary.data(), path.c_str()) != 0) {
    *error = Describe(path, "rename");
    written = false;
  }
  if (!written) {
    unlink(temporary.data());
    return false;
  }
  if (!durable) return true;
  const int directory =
      open(path.parent_path().c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
  const bool synced = directory >= 0 && fsync(directory) == 0;
  if (!synced) *error = Describe(path.parent_path(), "fsync");
  if (directory >= 0) close(directory);
  return synced;
}

ExclusiveLock::~ExclusiveLock() {
  if (descriptor_ >= 0) close(descriptor_);
}

bool ExclusiveLock::Acquire(const std::filesystem::path& path,
                            std::chrono::milliseconds wait,
                            std::string* error) {
  std::error_code code;
  std::filesystem::create_directories(path.parent_path(), code);
  descriptor_ =
      open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
  if (descriptor_ < 0) {
    *error = Describe(path, "open lock");
    return false;
  }
  const auto deadline = std::chrono::steady_clock::now() + wait;
  for (;;) {
    if (flock(descriptor_, LOCK_EX | LOCK_NB) == 0) return true;
    if (errno != EWOULDBLOCK && errno != EINTR) {
      *error = Describe(path, "lock");
      return false;
    }
    if (std::chrono::steady_clock::now() >= deadline) {
      *error = path.string() + ": still locked after " +
               std::to_string(wait.count()) + " ms";
      return false;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
}

}  // namespace nightcap::plugins::files
