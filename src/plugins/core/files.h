#ifndef NIGHTCAP_PLUGINS_CORE_FILES_H_
#define NIGHTCAP_PLUGINS_CORE_FILES_H_

#include <sys/types.h>

#include <chrono>
#include <cstddef>
#include <filesystem>
#include <string>
#include <string_view>

namespace nightcap::plugins::files {

enum class ReadStatus { kOk, kMissing, kError };

struct ReadResult {
  ReadStatus status = ReadStatus::kMissing;
  std::string contents;
  std::string error;
};

// Refuses links, anything but a regular file, and files over `max_bytes`.
ReadResult ReadRegularFile(const std::filesystem::path& path,
                           std::size_t max_bytes);

// Temp file, fsync, rename, then fsync of the directory. Not `durable`, both
// fsyncs are skipped, for a file that is rewritten from memory anyway.
bool WriteFileAtomically(const std::filesystem::path& path,
                         std::string_view contents, mode_t mode,
                         std::string* error, bool durable = true);

class ExclusiveLock {
 public:
  ExclusiveLock() = default;
  ExclusiveLock(const ExclusiveLock&) = delete;
  ExclusiveLock& operator=(const ExclusiveLock&) = delete;
  ~ExclusiveLock();

  bool Acquire(const std::filesystem::path& path,
               std::chrono::milliseconds wait, std::string* error);

 private:
  int descriptor_ = -1;
};

}

#endif
