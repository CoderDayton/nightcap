#ifndef MOCKTAIL_UPDATE_ROBLOX_UPDATE_OFFER_H_
#define MOCKTAIL_UPDATE_ROBLOX_UPDATE_OFFER_H_

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>

namespace mocktail::update {

struct RobloxUpdateOffer {
  std::string installed_name;
  std::uint64_t installed_code = 0;
  // The build an update would install. Empty when nothing newer is known, or
  // when the newest already failed with this Nightcap (`runtime_build_id`).
  std::string newer_name;
  std::uint64_t newer_code = 0;
  // What the pinned build downloads, while no Roblox is installed.
  std::uint64_t download_bytes = 0;
};

// The catalog the updater reads: an override variable, else the installed
// metadata beside `executable`, else `fallback` (the build's source tree).
std::filesystem::path RobloxCatalogPath(const std::filesystem::path& executable,
                                        const std::filesystem::path& fallback);

// `checked_name` and `checked_code` are a release just asked of the mirror,
// which the update state does not record.
RobloxUpdateOffer ReadRobloxUpdateOffer(const std::filesystem::path& data_root,
                                        const std::filesystem::path& catalog,
                                        std::string_view runtime_build_id,
                                        std::string_view checked_name = {},
                                        std::uint64_t checked_code = 0);

}

#endif
