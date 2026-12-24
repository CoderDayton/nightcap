#include "runtime/hud_font.h"

#include <SDL3_ttf/SDL_ttf.h>
#include <fontconfig/fontconfig.h>
#include <unistd.h>

#include <cstdlib>

namespace mocktail::runtime {
namespace {

std::string FindFont(const char* family, int weight) {
  FcPattern* pattern = FcPatternCreate();
  if (pattern == nullptr) {
    return {};
  }
  FcPatternAddString(pattern, FC_FAMILY,
                     reinterpret_cast<const FcChar8*>(family));
  FcPatternAddInteger(pattern, FC_WEIGHT, weight);
  FcConfigSubstitute(nullptr, pattern, FcMatchPattern);
  FcDefaultSubstitute(pattern);
  FcResult result = FcResultNoMatch;
  FcPattern* matched = FcFontMatch(nullptr, pattern, &result);
  FcPatternDestroy(pattern);
  std::string path;
  FcChar8* file = nullptr;
  if (matched != nullptr &&
      FcPatternGetString(matched, FC_FILE, 0, &file) == FcResultMatch &&
      file != nullptr) {
    path = reinterpret_cast<const char*>(file);
  }
  if (matched != nullptr) {
    FcPatternDestroy(matched);
  }
  return path;
}

}

std::string RobloxFontPath(const char* file) {
  const char* content = std::getenv("MOCKTAIL_ASSET_PATH");
  if (content != nullptr && content[0] != '\0') {
    const std::string path = std::string(content) + "/fonts/" + file;
    if (access(path.c_str(), R_OK) == 0) {
      return path;
    }
  }
  return {};
}

std::string HudFontPath(const char* file, const char* family, int weight) {
  const std::string path = RobloxFontPath(file);
  return path.empty() ? FindFont(family, weight) : path;
}

std::string OverlaidHudFontPath(const char* file, const char* family, int weight) {
  const char* overlay_switch = std::getenv("MOCKTAIL_ASSET_OVERLAY");
  if (overlay_switch == nullptr || std::string(overlay_switch) != "0") {
    for (const char* name : {"MOCKTAIL_ASSET_OVERLAY_DIR", "MOCKTAIL_FONT_OVERLAY_DIR"}) {
      const char* dir = std::getenv(name);
      if (dir == nullptr || dir[0] == '\0') continue;
      const std::string path = std::string(dir) + "/content/fonts/" + file;
      if (access(path.c_str(), R_OK) == 0) return path;
    }
  }
  return HudFontPath(file, family, weight);
}

std::mutex& TtfFaceLock() {
  static std::mutex lock;
  return lock;
}

TTF_Font* OpenTtfFont(const char* path, float point_size) {
  std::lock_guard<std::mutex> held(TtfFaceLock());
  return TTF_OpenFont(path, point_size);
}

void CloseTtfFont(TTF_Font* font) {
  if (font == nullptr) return;
  std::lock_guard<std::mutex> held(TtfFaceLock());
  TTF_CloseFont(font);
}

}
