#ifndef MOCKTAIL_RUNTIME_ROBLOX_SMALL_TEXTURE_HOOK_H_
#define MOCKTAIL_RUNTIME_ROBLOX_SMALL_TEXTURE_HOOK_H_

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "runtime/roblox_code_patch.h"

namespace mocktail {
namespace runtime {

// Roblox fetches sharp mips only after its renderer reports a drawn size.
// Cursors and some interface images are never reported, so they stay blurry.
// The hook reports full size for the small ones.

// A 256x256 level at 8 bits per pixel.
inline constexpr std::uint32_t kNightcapSmallTextureBytes = 64U * 1024U;

std::optional<std::uintptr_t> LocateNightcapWantedMipFunction(
    const std::vector<CursorHookSegment>& segments, std::string* error);

bool RequestNightcapSmallTexture(std::uint8_t* texture);

bool InstallNightcapSmallTextureHook(std::uintptr_t image_base,
                                     std::string* error);

}  // namespace runtime
}  // namespace mocktail

#endif
