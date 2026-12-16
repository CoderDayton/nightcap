#ifndef NIGHTCAP_RUNTIME_ROBLOX_UNIVERSE_H_
#define NIGHTCAP_RUNTIME_ROBLOX_UNIVERSE_H_

#include <atomic>
#include <cstdint>
#include <optional>

#include <nlohmann/json.hpp>

namespace mocktail::runtime {

// The universeId in apis.roblox.com's place → universe answer, if it is a
// positive 64-bit ID.
std::optional<std::int64_t> ParseUniverseId(const nlohmann::json& answer);

// The universe a place belongs to. Blocks for up to the HTTPS timeout.
std::optional<std::int64_t> LookUpUniverseId(std::int64_t place_id,
                                             const std::atomic<bool>* cancel);

}

#endif
