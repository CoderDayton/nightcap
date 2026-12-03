#ifndef NIGHTCAP_PLUGINS_HOST_PLUGIN_FILES_H_
#define NIGHTCAP_PLUGINS_HOST_PLUGIN_FILES_H_

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// A plugin's own files and storage. Every directory below the root is opened
// with O_NOFOLLOW, so no link in a path is ever followed.
namespace nightcap::plugins::host {

// Relative, without "..", "." or empty parts, at most 512 bytes.
bool IsInsidePath(std::string_view path);

struct FileRead {
  bool ok = false;
  bool missing = false;
  std::string contents;
  std::string error;
};

FileRead ReadInside(const std::filesystem::path& root, std::string_view path,
                    std::size_t max_bytes);

// Creates the root (0700) and the directories on the way. Temp file, fsync,
// rename.
bool WriteInside(const std::filesystem::path& root, std::string_view path,
                 std::string_view contents, std::string* error);

// A file, a link, or a directory with everything in it.
bool DeleteInside(const std::filesystem::path& root, std::string_view path,
                  std::string* error);

struct Entry {
  std::string name;
  bool directory = false;
  std::uint64_t size = 0;
};

// `path` empty lists the root. A missing root lists nothing.
std::optional<std::vector<Entry>> ListInside(const std::filesystem::path& root,
                                             std::string_view path,
                                             std::string* error);

struct Usage {
  std::uint64_t bytes = 0;
  std::uint64_t entries = 0;
};

// Bytes in regular files, and every file, folder and link, below `root`,
// without following links.
Usage UsageOf(const std::filesystem::path& root);

}

#endif
