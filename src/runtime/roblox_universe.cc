#include "runtime/roblox_universe.h"

#include <limits>
#include <mutex>
#include <string>
#include <unordered_map>

#include "runtime/https_json.h"

namespace mocktail::runtime {

std::optional<std::int64_t> ParseUniverseId(const nlohmann::json& answer) {
  if (!answer.is_object() || !answer.contains("universeId")) return std::nullopt;
  const nlohmann::json& id = answer["universeId"];
  std::int64_t universe = 0;
  if (id.is_number_unsigned()) {
    const auto value = id.get<std::uint64_t>();
    if (value > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())) {
      return std::nullopt;
    }
    universe = static_cast<std::int64_t>(value);
  } else if (id.is_number_integer()) {
    universe = id.get<std::int64_t>();
  } else {
    return std::nullopt;
  }
  if (universe <= 0) return std::nullopt;
  return universe;
}

std::optional<std::int64_t> LookUpUniverseId(std::int64_t place_id,
                                             const std::atomic<bool>* cancel) {
  if (place_id <= 0) return std::nullopt;
  // Shared by Discord's status and plugins, so a join costs one request.
  static std::mutex mutex;
  static std::unordered_map<std::int64_t, std::int64_t> known;
  {
    std::lock_guard<std::mutex> lock(mutex);
    if (const auto found = known.find(place_id); found != known.end()) {
      return found->second;
    }
  }
  const auto answer = GetHttpsJson("https://apis.roblox.com/universes/v1/places/" +
                                       std::to_string(place_id) + "/universe",
                                   cancel);
  if (!answer) return std::nullopt;
  const auto universe = ParseUniverseId(*answer);
  if (universe) {
    std::lock_guard<std::mutex> lock(mutex);
    // A session visits few places; the cap only guards a runaway.
    if (known.size() >= 256) known.clear();
    known.emplace(place_id, *universe);
  }
  return universe;
}

}
