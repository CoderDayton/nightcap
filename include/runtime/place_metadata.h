#ifndef NIGHTCAP_RUNTIME_PLACE_METADATA_H_
#define NIGHTCAP_RUNTIME_PLACE_METADATA_H_

#include <atomic>
#include <cstdint>
#include <string>
#include <string_view>

namespace nightcap::places {

struct PlaceMetadata {
  std::string name;
  std::string creator_name;
  std::string icon_url;
};

// Cuts at a UTF-8 character boundary.
std::string TruncateUtf8(std::string value, std::size_t maximum);
bool IsSafeExternalImageUrl(std::string_view url);

// Asks Roblox for the place's game name, creator and icon. Empty fields when
// a lookup fails. `icon_size` is one of Roblox's icon sizes, such as 256x256.
PlaceMetadata ResolvePlaceMetadata(std::int64_t place_id,
                                   const std::atomic<bool>* cancel,
                                   std::string_view icon_size = "512x512");

}  // namespace nightcap::places

#endif  // NIGHTCAP_RUNTIME_PLACE_METADATA_H_
