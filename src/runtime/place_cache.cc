#include "runtime/place_cache.h"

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
  // A stamp from the future is read from a bad file or a clock that stepped.
  if (!place || place->fetched_at > now) return true;
  const std::int64_t age = place->name.empty() ? kFailedLookupAge : kPlaceInfoAge;
  return place->fetched_at <= now - age;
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
  if (png && !mocktail::runtime::WriteFileAtomically(
                 EntryPath(dir, place_id, ".png"), icon,
                 {"place icon", std::to_string(place_id) + ".png", ".icon-"}, error)) {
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
