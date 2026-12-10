#include "runtime/place_cache.h"

#include <fcntl.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>
#include <system_error>

#include "runtime/json_file.h"
#include "runtime/place_metadata.h"

namespace nightcap::places {
namespace {

constexpr std::string_view kPngSignature("\x89PNG\r\n\x1a\n", 8);
constexpr std::size_t kMaximumNameBytes = 128;

std::filesystem::path EntryPath(const std::filesystem::path& dir,
                                std::int64_t place_id, const char* extension) {
  return dir / (std::to_string(place_id) + extension);
}

bool WriteBytesAtomically(const std::filesystem::path& path,
                          std::string_view bytes, std::string* error) {
  const std::filesystem::path temporary =
      path.parent_path() / (".icon-" + std::to_string(getpid()) + ".tmp");
  const int fd = open(temporary.c_str(),
                      O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC | O_NOFOLLOW, 0644);
  if (fd < 0) {
    *error = "cannot write " + temporary.string() + ": " + std::strerror(errno);
    return false;
  }
  std::size_t written = 0;
  while (written < bytes.size()) {
    const ssize_t count = write(fd, bytes.data() + written, bytes.size() - written);
    if (count < 0 && errno == EINTR) continue;
    if (count <= 0) {
      *error = "cannot write " + temporary.string() + ": " + std::strerror(errno);
      close(fd);
      unlink(temporary.c_str());
      return false;
    }
    written += static_cast<std::size_t>(count);
  }
  close(fd);
  if (rename(temporary.c_str(), path.c_str()) != 0) {
    *error = "cannot replace " + path.string() + ": " + std::strerror(errno);
    unlink(temporary.c_str());
    return false;
  }
  return true;
}

}  // namespace

std::filesystem::path PlaceCacheDir(const std::filesystem::path& cache_root) {
  return cache_root / "places";
}

std::optional<CachedPlace> ReadCachedPlace(const std::filesystem::path& dir,
                                           std::int64_t place_id) {
  if (place_id <= 0) return std::nullopt;
  const mocktail::runtime::JsonFileReadResult entry =
      mocktail::runtime::ReadJsonObjectFile(EntryPath(dir, place_id, ".json"),
                                            "place cache");
  if (entry.status != mocktail::runtime::JsonFileStatus::kReady) {
    return std::nullopt;
  }
  const nlohmann::json& value = entry.value;
  if (!value.contains("fetched") || !value["fetched"].is_number_integer()) {
    return std::nullopt;
  }
  CachedPlace place;
  place.fetched_at = value["fetched"].get<std::int64_t>();
  if (value.contains("name") && value["name"].is_string()) {
    place.name = TruncateUtf8(value["name"].get<std::string>(), kMaximumNameBytes);
  }
  const std::filesystem::path icon = EntryPath(dir, place_id, ".png");
  std::error_code ignored;
  if (std::filesystem::is_regular_file(icon, ignored)) place.icon = icon;
  return place;
}

bool NeedsRefresh(const std::optional<CachedPlace>& place, std::int64_t now) {
  if (!place) return true;
  const std::int64_t age = place->name.empty() ? kFailedLookupAge : kPlaceInfoAge;
  return now - place->fetched_at >= age;
}

bool StoreCachedPlace(const std::filesystem::path& dir, std::int64_t place_id,
                      std::string_view name, std::string_view icon,
                      std::int64_t now, std::string* error) {
  if (place_id <= 0) {
    *error = "not a place ID";
    return false;
  }
  std::error_code code;
  std::filesystem::create_directories(dir, code);
  if (code) {
    *error = "cannot create " + dir.string() + ": " + code.message();
    return false;
  }
  const bool png = icon.substr(0, kPngSignature.size()) == kPngSignature;
  if (png && !WriteBytesAtomically(EntryPath(dir, place_id, ".png"), icon, error)) {
    return false;
  }
  std::string kept(name);
  if (kept.empty()) {
    if (const auto cached = ReadCachedPlace(dir, place_id)) kept = cached->name;
  }
  // A lookup that lost the name or the icon keeps what was cached and is
  // tried again as soon as a failed one.
  const std::int64_t fetched = !kept.empty() && (name.empty() || !png)
                                   ? now - (kPlaceInfoAge - kFailedLookupAge)
                                   : now;
  const nlohmann::json entry = {
      {"name", TruncateUtf8(std::move(kept), kMaximumNameBytes)},
      {"fetched", fetched}};
  return mocktail::runtime::WriteJsonFileAtomically(
      EntryPath(dir, place_id, ".json"), entry,
      {"place cache", std::to_string(place_id) + ".json", ".place-"}, error);
}

}  // namespace nightcap::places
