#ifndef NIGHTCAP_RUNTIME_PLACE_CACHE_H_
#define NIGHTCAP_RUNTIME_PLACE_CACHE_H_

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

namespace nightcap::places {

// Names and icons of places in the server history, so the launcher asks
// Roblox once a week per place instead of on every start.
inline constexpr std::int64_t kPlaceInfoAge = 7 * 24 * 60 * 60;
inline constexpr std::int64_t kFailedLookupAge = 60 * 60;

struct CachedPlace {
  std::string name;
  std::filesystem::path icon;  // Empty when there is none.
  std::int64_t fetched_at = 0;
};

std::filesystem::path PlaceCacheDir(const std::filesystem::path& cache_root);
std::optional<CachedPlace> ReadCachedPlace(const std::filesystem::path& dir,
                                           std::int64_t place_id);
bool NeedsRefresh(const std::optional<CachedPlace>& place, std::int64_t now);
// An empty name records a failed lookup, keeping a name already cached.
// `icon` is kept only if it is a PNG. Either one missing is retried after
// kFailedLookupAge.
bool StoreCachedPlace(const std::filesystem::path& dir, std::int64_t place_id,
                      std::string_view name, std::string_view icon,
                      std::int64_t now, std::string* error);

}  // namespace nightcap::places

#endif  // NIGHTCAP_RUNTIME_PLACE_CACHE_H_
