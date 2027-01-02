#ifndef MOCKTAIL_WINDOW_NIGHTCAP_OVERLAY_INPUT_H_
#define MOCKTAIL_WINDOW_NIGHTCAP_OVERLAY_INPUT_H_

#include <SDL3/SDL.h>

#include <bitset>
#include <cstddef>
#include <optional>
#include <vector>

#include "mocktail/platform/platform_runtime.h"

namespace mocktail::window {

// Gives input to the keys overlay and to the overlays' edit mode before the
// game. SDL thread only.
class NightcapOverlayInput {
 public:
  // True when the game must not get the event. `typing` is a focused text box.
  bool Take(SDL_Window* window, const SDL_Event& event, bool typing);

  // Whether edit mode opened (true) or closed since the last call.
  std::optional<bool> TakeToggle();

  // Releases for what the game has held. Their real releases are kept from it,
  // even after edit mode closes.
  std::vector<platform::PlatformEvent> ReleaseHeld();

  static void ShowMotion(float x, float y);
  static void LetGo();
  static void NoteLetters();

 private:
  // Scancodes, then mouse buttons.
  static constexpr std::size_t kInputs = SDL_SCANCODE_COUNT + 32;

  std::bitset<kInputs> held_;
  std::bitset<kInputs> withheld_;
  bool open_ = false;
};

}  // namespace mocktail::window

#endif  // MOCKTAIL_WINDOW_NIGHTCAP_OVERLAY_INPUT_H_
