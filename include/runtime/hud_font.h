#ifndef NIGHTCAP_RUNTIME_HUD_FONT_H_
#define NIGHTCAP_RUNTIME_HUD_FONT_H_

#include <mutex>
#include <string>

typedef struct TTF_Font TTF_Font;

namespace mocktail::runtime {

// `file` from Roblox's fonts in MOCKTAIL_ASSET_PATH, empty if it isn't there.
std::string RobloxFontPath(const char* file);

// RobloxFontPath, or else fontconfig's match for `family` at `weight` (an
// FC_WEIGHT_* value). Empty if neither.
std::string HudFontPath(const char* file, const char* family, int weight);

// HudFontPath, but `file` from the asset and Settings-font overlays first, the
// way Roblox's own text finds it. MOCKTAIL_ASSET_OVERLAY=0 skips them.
std::string OverlaidHudFontPath(const char* file, const char* family, int weight);

// SDL_ttf 3.2 locks FT_Open_Face but not TTF_CloseFont's FT_Done_Face, and
// FreeType needs both serialised across threads sharing its library. Every
// open and close in the process goes through these.
TTF_Font* OpenTtfFont(const char* path, float point_size);
void CloseTtfFont(TTF_Font* font);
// Held by the two above; exposed for tests.
std::mutex& TtfFaceLock();

}

#endif
