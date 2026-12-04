#include "plugins/host/plugin_files.h"

#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstring>

namespace nightcap::plugins::host {
namespace {

constexpr std::size_t kMaxPathBytes = 512;
constexpr int kDirFlags = O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC;

class Fd {
 public:
  explicit Fd(int fd = -1) : fd_(fd) {}
  Fd(Fd&& other) noexcept : fd_(other.fd_) { other.fd_ = -1; }
  Fd& operator=(Fd&& other) noexcept {
    if (this != &other) {
      Reset();
      fd_ = other.fd_;
      other.fd_ = -1;
    }
    return *this;
  }
  Fd(const Fd&) = delete;
  Fd& operator=(const Fd&) = delete;
  ~Fd() { Reset(); }
  int get() const { return fd_; }
  explicit operator bool() const { return fd_ >= 0; }

 private:
  void Reset() {
    if (fd_ >= 0) close(fd_);
    fd_ = -1;
  }
  int fd_;
};

std::string Errno(const std::string& what) {
  return what + ": " + std::strerror(errno);
}

std::vector<std::string> Split(std::string_view path) {
  std::vector<std::string> parts;
  std::size_t start = 0;
  while (start <= path.size()) {
    const std::size_t slash = path.find('/', start);
    const std::size_t end = slash == std::string_view::npos ? path.size() : slash;
    parts.emplace_back(path.substr(start, end - start));
    if (slash == std::string_view::npos) break;
    start = slash + 1;
  }
  return parts;
}

// fdopendir takes the copy only when it succeeds.
DIR* OpenListing(int fd) {
  const int copy = dup(fd);
  if (copy < 0) return nullptr;
  DIR* dir = fdopendir(copy);
  if (dir == nullptr) close(copy);
  return dir;
}

// Opens the root, creating it (0700) when asked. Links above the root are the
// user's own layout and are followed.
Fd OpenRoot(const std::filesystem::path& root, bool create, std::string* error) {
  if (create) {
    std::error_code made;
    std::filesystem::create_directories(root.parent_path(), made);
    if (mkdir(root.c_str(), 0700) != 0 && errno != EEXIST) {
      if (error) *error = Errno("cannot create the folder");
      return Fd();
    }
  }
  Fd fd(open(root.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC));
  if (!fd && error) *error = Errno("cannot open the folder");
  return fd;
}

// Opens each of `parts`, refusing links.
Fd WalkDirs(Fd from, const std::vector<std::string>& parts, std::size_t count,
            bool create, std::string* error) {
  for (std::size_t index = 0; index < count && from; ++index) {
    if (create && mkdirat(from.get(), parts[index].c_str(), 0700) != 0 &&
        errno != EEXIST) {
      if (error) *error = Errno(parts[index]);
      return Fd();
    }
    Fd next(openat(from.get(), parts[index].c_str(), kDirFlags));
    if (!next) {
      if (error) {
        *error = errno == ELOOP || errno == ENOTDIR
                     ? parts[index] + " is not a folder"
                     : Errno(parts[index]);
      }
      return Fd();
    }
    from = std::move(next);
  }
  return from;
}

bool RemoveTree(int parent, const char* name, std::string* error) {
  Fd fd(openat(parent, name, kDirFlags));
  if (!fd) {
    if (error) *error = Errno(name);
    return false;
  }
  DIR* dir = OpenListing(fd.get());
  if (dir == nullptr) {
    if (error) *error = Errno(name);
    return false;
  }
  bool ok = true;
  while (dirent* entry = readdir(dir)) {
    if (std::strcmp(entry->d_name, ".") == 0 ||
        std::strcmp(entry->d_name, "..") == 0) {
      continue;
    }
    struct stat info {};
    if (fstatat(fd.get(), entry->d_name, &info, AT_SYMLINK_NOFOLLOW) != 0) {
      continue;
    }
    if (S_ISDIR(info.st_mode)) {
      ok = RemoveTree(fd.get(), entry->d_name, error) && ok;
    } else if (unlinkat(fd.get(), entry->d_name, 0) != 0) {
      if (error) *error = Errno(entry->d_name);
      ok = false;
    }
  }
  closedir(dir);
  if (ok && unlinkat(parent, name, AT_REMOVEDIR) != 0) {
    if (error) *error = Errno(name);
    ok = false;
  }
  return ok;
}

void AddUsageBelow(int fd, Usage* total) {
  DIR* dir = OpenListing(fd);
  if (dir == nullptr) return;
  while (dirent* entry = readdir(dir)) {
    if (std::strcmp(entry->d_name, ".") == 0 ||
        std::strcmp(entry->d_name, "..") == 0) {
      continue;
    }
    ++total->entries;
    struct stat info {};
    if (fstatat(fd, entry->d_name, &info, AT_SYMLINK_NOFOLLOW) != 0) continue;
    if (S_ISREG(info.st_mode)) {
      total->bytes += static_cast<std::uint64_t>(info.st_size);
    } else if (S_ISDIR(info.st_mode)) {
      Fd child(openat(fd, entry->d_name, kDirFlags));
      if (child) AddUsageBelow(child.get(), total);
    }
  }
  closedir(dir);
}

}

bool IsInsidePath(std::string_view path) {
  if (path.empty() || path.size() > kMaxPathBytes) return false;
  for (const unsigned char c : path) {
    if (c < 0x20 || c == 0x7f || c == '\\') return false;
  }
  for (const std::string& part : Split(path)) {
    if (part.empty() || part == "." || part == ".." || part.size() > 255) {
      return false;
    }
  }
  return true;
}

FileRead ReadInside(const std::filesystem::path& root, std::string_view path,
                    std::size_t max_bytes) {
  FileRead result;
  if (!IsInsidePath(path)) {
    result.error = "the path must be relative, without \"..\"";
    return result;
  }
  const std::vector<std::string> parts = Split(path);
  Fd dir = WalkDirs(OpenRoot(root, false, &result.error), parts,
                    parts.size() - 1, false, &result.error);
  if (!dir) {
    result.missing = errno == ENOENT;
    return result;
  }
  Fd file(openat(dir.get(), parts.back().c_str(),
                 O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK));
  if (!file) {
    result.missing = errno == ENOENT;
    result.error = errno == ELOOP ? parts.back() + " is a link"
                                  : Errno(std::string(path));
    return result;
  }
  struct stat info {};
  if (fstat(file.get(), &info) != 0 || !S_ISREG(info.st_mode)) {
    result.error = std::string(path) + " is not a file";
    return result;
  }
  if (static_cast<std::uint64_t>(info.st_size) > max_bytes) {
    result.error = std::string(path) + " is over the limit of " +
                   std::to_string(max_bytes) + " bytes";
    return result;
  }
  result.contents.resize(static_cast<std::size_t>(info.st_size));
  std::size_t done = 0;
  while (done < result.contents.size()) {
    const ssize_t got =
        read(file.get(), result.contents.data() + done, result.contents.size() - done);
    if (got < 0 && errno == EINTR) continue;
    if (got <= 0) break;
    done += static_cast<std::size_t>(got);
  }
  result.contents.resize(done);
  result.ok = true;
  return result;
}

bool WriteInside(const std::filesystem::path& root, std::string_view path,
                 std::string_view contents, std::string* error) {
  if (!IsInsidePath(path)) {
    *error = "the path must be relative, without \"..\"";
    return false;
  }
  const std::vector<std::string> parts = Split(path);
  Fd dir = WalkDirs(OpenRoot(root, true, error), parts, parts.size() - 1, true,
                    error);
  if (!dir) return false;
  static std::atomic<unsigned> counter{0};
  const std::string temp = "." + parts.back().substr(0, 200) + ".tmp" +
                           std::to_string(getpid()) + "-" +
                           std::to_string(counter++);
  Fd file(openat(dir.get(), temp.c_str(),
                 O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600));
  if (!file) {
    *error = Errno(std::string(path));
    return false;
  }
  std::size_t done = 0;
  while (done < contents.size()) {
    const ssize_t wrote =
        write(file.get(), contents.data() + done, contents.size() - done);
    if (wrote < 0 && errno == EINTR) continue;
    if (wrote <= 0) break;
    done += static_cast<std::size_t>(wrote);
  }
  if (done != contents.size() || fsync(file.get()) != 0 ||
      renameat(dir.get(), temp.c_str(), dir.get(), parts.back().c_str()) != 0) {
    *error = Errno(std::string(path));
    unlinkat(dir.get(), temp.c_str(), 0);
    return false;
  }
  fsync(dir.get());
  return true;
}

bool DeleteInside(const std::filesystem::path& root, std::string_view path,
                  std::string* error) {
  if (!IsInsidePath(path)) {
    *error = "the path must be relative, without \"..\"";
    return false;
  }
  const std::vector<std::string> parts = Split(path);
  std::string walk_error;
  Fd dir = WalkDirs(OpenRoot(root, false, &walk_error), parts, parts.size() - 1,
                    false, &walk_error);
  if (!dir) {
    if (errno == ENOENT) return true;
    *error = walk_error;
    return false;
  }
  struct stat info {};
  if (fstatat(dir.get(), parts.back().c_str(), &info, AT_SYMLINK_NOFOLLOW) != 0) {
    if (errno == ENOENT) return true;
    *error = Errno(std::string(path));
    return false;
  }
  if (S_ISDIR(info.st_mode)) {
    return RemoveTree(dir.get(), parts.back().c_str(), error);
  }
  if (unlinkat(dir.get(), parts.back().c_str(), 0) != 0) {
    *error = Errno(std::string(path));
    return false;
  }
  return true;
}

std::optional<std::vector<Entry>> ListInside(const std::filesystem::path& root,
                                             std::string_view path,
                                             std::string* error) {
  std::vector<Entry> entries;
  Fd dir = OpenRoot(root, false, error);
  if (!dir) {
    if (errno == ENOENT && path.empty()) return entries;
    return std::nullopt;
  }
  if (!path.empty()) {
    if (!IsInsidePath(path)) {
      *error = "the path must be relative, without \"..\"";
      return std::nullopt;
    }
    const std::vector<std::string> parts = Split(path);
    dir = WalkDirs(std::move(dir), parts, parts.size(), false, error);
    if (!dir) return std::nullopt;
  }
  DIR* listing = OpenListing(dir.get());
  if (listing == nullptr) {
    *error = Errno(std::string(path));
    return std::nullopt;
  }
  while (dirent* item = readdir(listing)) {
    if (item->d_name[0] == '.' &&
        (item->d_name[1] == '\0' ||
         (item->d_name[1] == '.' && item->d_name[2] == '\0'))) {
      continue;
    }
    struct stat info {};
    if (fstatat(dir.get(), item->d_name, &info, AT_SYMLINK_NOFOLLOW) != 0) {
      continue;
    }
    if (!S_ISREG(info.st_mode) && !S_ISDIR(info.st_mode)) continue;
    entries.push_back({item->d_name, S_ISDIR(info.st_mode),
                       S_ISREG(info.st_mode)
                           ? static_cast<std::uint64_t>(info.st_size)
                           : 0});
  }
  closedir(listing);
  std::sort(entries.begin(), entries.end(),
            [](const Entry& a, const Entry& b) { return a.name < b.name; });
  return entries;
}

Usage UsageOf(const std::filesystem::path& root) {
  Fd dir(open(root.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC));
  Usage usage;
  if (dir) AddUsageBelow(dir.get(), &usage);
  return usage;
}

}
