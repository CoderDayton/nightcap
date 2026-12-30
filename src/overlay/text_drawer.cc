#include "overlay/text_drawer.h"

#include <SDL3/SDL.h>
#include <SDL3_ttf/SDL_ttf.h>
#include <fontconfig/fontconfig.h>

#include <memory>
#include <optional>
#include <string>

#include "runtime/hud_font.h"

namespace nightcap::overlay {
namespace {

struct FreeSurface {
  void operator()(SDL_Surface* surface) const { SDL_DestroySurface(surface); }
};
using Surface = std::unique_ptr<SDL_Surface, FreeSurface>;

class Font {
 public:
  Font() = default;
  ~Font() {
    mocktail::runtime::CloseTtfFont(font_);
    if (ready_) TTF_Quit();
  }
  Font(const Font&) = delete;
  Font& operator=(const Font&) = delete;

  std::optional<TextMask> Draw(const std::string& text, float size) {
    if (!Open(size) || !TTF_SetFontSize(font_, size)) return std::nullopt;
    const Surface drawn(TTF_RenderText_Blended(font_, text.c_str(), 0,
                                               SDL_Color{255, 255, 255, 255}));
    if (drawn == nullptr) return std::nullopt;
    const Surface rgba(SDL_ConvertSurface(drawn.get(), SDL_PIXELFORMAT_RGBA32));
    if (rgba == nullptr) return std::nullopt;
    TextMask mask;
    mask.width = static_cast<std::uint32_t>(rgba->w);
    mask.height = static_cast<std::uint32_t>(rgba->h);
    mask.alpha.reserve(static_cast<std::size_t>(mask.width) * mask.height);
    for (int y = 0; y < rgba->h; ++y) {
      const auto* row = static_cast<const std::uint8_t*>(rgba->pixels) +
                        static_cast<std::size_t>(y) * rgba->pitch;
      for (int x = 0; x < rgba->w; ++x) mask.alpha.push_back(row[x * 4 + 3]);
    }
    return mask;
  }

 private:
  bool Open(float size) {
    if (tried_) return font_ != nullptr;
    tried_ = true;
    ready_ = TTF_Init();
    if (!ready_) return false;
    const std::string file = mocktail::runtime::HudFontPath(
        "BuilderSans-Bold.otf", "sans-serif", FC_WEIGHT_BOLD);
    if (!file.empty()) {
      font_ = mocktail::runtime::OpenTtfFont(file.c_str(), size);
    }
    return font_ != nullptr;
  }

  bool tried_ = false;
  bool ready_ = false;
  TTF_Font* font_ = nullptr;
};

}  // namespace

TextDrawer MakeTextDrawer() {
  return
      [font = std::make_shared<Font>()](const std::string& text, float size) {
        return font->Draw(text, size);
      };
}

}  // namespace nightcap::overlay
