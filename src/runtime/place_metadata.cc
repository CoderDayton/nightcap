#include "runtime/place_metadata.h"

#include <algorithm>
#include <optional>

#include <nlohmann/json.hpp>

#include "runtime/https_json.h"
#include "runtime/roblox_universe.h"

namespace nightcap::places {

using Json = nlohmann::json;

std::string TruncateUtf8(std::string value, std::size_t maximum) {
  if (value.size() <= maximum) {
    return value;
  }
  std::size_t boundary = maximum;
  while (boundary != 0 &&
         (static_cast<unsigned char>(value[boundary]) & 0xc0U) == 0x80U) {
    --boundary;
  }
  value.resize(boundary);
  return value;
}

bool IsSafeExternalImageUrl(std::string_view url) {
  return url.size() <= 512 && url.substr(0, 8) == "https://" &&
         std::none_of(url.begin(), url.end(), [](unsigned char byte) {
           return byte < 0x20U || byte == 0x7fU;
         });
}

PlaceMetadata ResolvePlaceMetadata(std::int64_t place_id,
                                   const std::atomic<bool>* cancel,
                                   std::string_view icon_size) {
  PlaceMetadata metadata;
  if (place_id <= 0) {
    return metadata;
  }
  const std::optional<std::int64_t> universe =
      mocktail::runtime::LookUpUniverseId(place_id, cancel);
  if (!universe.has_value()) {
    return metadata;
  }
  const std::string universe_id = std::to_string(*universe);
  const std::optional<Json> game = mocktail::runtime::GetHttpsJson(
      "https://games.roblox.com/v1/games?universeIds=" + universe_id, cancel);
  if (game.has_value() && game->contains("data") &&
      (*game)["data"].is_array() && !(*game)["data"].empty()) {
    const Json& first = (*game)["data"][0];
    if (first.contains("name") && first["name"].is_string()) {
      metadata.name = TruncateUtf8(first["name"].get<std::string>(), 128);
    }
    if (first.contains("creator") && first["creator"].is_object()) {
      const Json& creator = first["creator"];
      if (creator.contains("name") && creator["name"].is_string()) {
        metadata.creator_name =
            TruncateUtf8(creator["name"].get<std::string>(), 128);
      }
    }
  }

  const std::optional<Json> thumbnail = mocktail::runtime::GetHttpsJson(
      "https://thumbnails.roblox.com/v1/games/icons?universeIds=" +
          universe_id + "&returnPolicy=PlaceHolder&size=" +
          std::string(icon_size) + "&format=Png&isCircular=false",
      cancel);
  if (thumbnail.has_value() && thumbnail->contains("data") &&
      (*thumbnail)["data"].is_array() && !(*thumbnail)["data"].empty()) {
    const Json& first = (*thumbnail)["data"][0];
    if (first.contains("imageUrl") && first["imageUrl"].is_string()) {
      std::string icon_url = first["imageUrl"].get<std::string>();
      if (IsSafeExternalImageUrl(icon_url)) {
        metadata.icon_url = std::move(icon_url);
      }
    }
  }
  return metadata;
}

}  // namespace nightcap::places
