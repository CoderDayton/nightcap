#include "window/nightcap_overlay_input.h"

#include <algorithm>
#include <cstdint>
#include <memory>

#include "overlay/editor.h"
#include "overlay/input/feed.h"
#include "overlay/input/keys.h"

namespace mocktail::window {
namespace {

using nightcap::overlay::CurrentEditor;
using nightcap::overlay::CurrentFeed;
using nightcap::overlay::Editor;
using nightcap::overlay::kMouseKeys;
using nightcap::overlay::PointerInput;

static_assert(kMouseKeys == SDL_SCANCODE_COUNT);

bool IsKey(const SDL_Event& event) {
  return event.type == SDL_EVENT_KEY_DOWN || event.type == SDL_EVENT_KEY_UP;
}

bool IsButton(const SDL_Event& event) {
  return event.type == SDL_EVENT_MOUSE_BUTTON_DOWN ||
         event.type == SDL_EVENT_MOUSE_BUTTON_UP;
}

bool IsText(const SDL_Event& event) {
  return event.type == SDL_EVENT_TEXT_INPUT ||
         event.type == SDL_EVENT_TEXT_EDITING;
}

// The keys overlay also follows what edit mode keeps from the game, to show how
// it looks in use.
void Show(const SDL_Event& event, bool typing, bool editing) {
  const auto feed = CurrentFeed();
  if (feed == nullptr || !feed->watching()) return;
  if (IsKey(event)) {
    if (!event.key.repeat) {
      feed->Press(static_cast<std::uint32_t>(event.key.scancode),
                  event.key.down, typing);
    }
  } else if (IsButton(event)) {
    feed->Click(event.button.button, event.button.down);
  } else if (event.type == SDL_EVENT_MOUSE_WHEEL) {
    feed->Scroll();
  } else if (editing) {
    feed->Move(event.motion.xrel, event.motion.yrel);
  }
}

bool SendPointer(SDL_Window* window, Editor& editor, const SDL_Event& event) {
  using Kind = PointerInput::Kind;
  int width = 0;
  int height = 0;
  if (!SDL_GetWindowSize(window, &width, &height) || width <= 0 ||
      height <= 0) {
    return true;
  }
  PointerInput pointer;
  pointer.shift = (SDL_GetModState() & SDL_KMOD_SHIFT) != 0;
  float x = 0.0F;
  float y = 0.0F;
  if (event.type == SDL_EVENT_MOUSE_WHEEL) {
    pointer.kind = Kind::kScroll;
    pointer.scroll = event.wheel.direction == SDL_MOUSEWHEEL_FLIPPED
                         ? -event.wheel.y
                         : event.wheel.y;
    x = event.wheel.mouse_x;
    y = event.wheel.mouse_y;
  } else if (IsButton(event)) {
    pointer.kind = event.button.down ? Kind::kPress : Kind::kRelease;
    pointer.left = event.button.button == SDL_BUTTON_LEFT;
    x = event.button.x;
    y = event.button.y;
  } else {
    pointer.left = (event.motion.state & SDL_BUTTON_LMASK) != 0;
    x = event.motion.x;
    y = event.motion.y;
  }
  pointer.x = x / static_cast<float>(width);
  pointer.y = y / static_cast<float>(height);
  return editor.OnPointer(pointer);
}

bool SendKey(SDL_Window* window, Editor& editor, const SDL_Event& event,
             std::uint32_t code, bool typing) {
  const bool key = IsKey(event);
  const SDL_Keymod mods = key ? event.key.mod : SDL_GetModState();
  int width = 0;
  int pixel_width = 0;
  int pixel_height = 0;
  SDL_GetWindowSize(window, &width, nullptr);
  SDL_GetWindowSizeInPixels(window, &pixel_width, &pixel_height);
  nightcap::overlay::KeyInput input;
  input.scancode = code;
  input.pressed = key ? event.key.down : event.button.down;
  input.repeat = key && event.key.repeat;
  input.modified =
      key && (mods & (SDL_KMOD_CTRL | SDL_KMOD_ALT | SDL_KMOD_GUI)) != 0;
  input.typing = typing;
  input.shift = (mods & SDL_KMOD_SHIFT) != 0;
  if (width > 0 && pixel_width > 0) {
    input.scale = static_cast<float>(pixel_width) / static_cast<float>(width);
  }
  input.height = static_cast<std::uint32_t>(std::max(pixel_height, 0));
  return editor.OnKey(input);
}

}  // namespace

bool NightcapOverlayInput::Take(SDL_Window* window, const SDL_Event& event,
                                bool typing) {
  const auto editor = CurrentEditor();
  const bool open = editor != nullptr && editor->open();
  if (IsText(event)) return open;
  const bool key = IsKey(event);
  const bool button = IsButton(event);
  if (!key && !button && event.type != SDL_EVENT_MOUSE_MOTION &&
      event.type != SDL_EVENT_MOUSE_WHEEL) {
    return false;
  }
  Show(event, typing, open);

  const std::uint32_t code =
      key      ? static_cast<std::uint32_t>(event.key.scancode)
      : button ? kMouseKeys + event.button.button
               : 0;
  bool taken = false;
  if (editor != nullptr) {
    const bool bound = code != 0 && code == editor->key();
    // F11 stays the fullscreen key.
    if (bound || (key && code != SDL_SCANCODE_F11)) {
      taken = SendKey(window, *editor, event, code, typing);
    } else if (open && !key) {
      taken = SendPointer(window, *editor, event);
    }
  }

  if (code == 0 || code >= kInputs) return taken;
  if (key ? event.key.down : event.button.down) {
    // A key held since before edit mode closed keeps repeating.
    if (key && event.key.repeat && withheld_[code]) return true;
    (taken ? withheld_ : held_).set(code);
    return taken;
  }
  taken = taken || withheld_[code];
  withheld_.reset(code);
  held_.reset(code);
  return taken;
}

std::optional<bool> NightcapOverlayInput::TakeToggle() {
  const auto editor = CurrentEditor();
  const bool open = editor != nullptr && editor->open();
  if (open == open_) return std::nullopt;
  open_ = open;
  return open;
}

std::vector<platform::PlatformEvent> NightcapOverlayInput::ReleaseHeld() {
  std::vector<platform::PlatformEvent> releases;
  if (held_.none()) return releases;
  float x = 0.0F;
  float y = 0.0F;
  SDL_GetMouseState(&x, &y);
  for (std::size_t code = 0; code < kInputs; ++code) {
    if (!held_[code]) continue;
    platform::PlatformEvent event;
    event.timestamp_ns = SDL_GetTicksNS();
    if (code >= kMouseKeys) {
      platform::MouseButtonEvent button;
      button.button = static_cast<std::uint8_t>(code - kMouseKeys);
      button.clicks = 1;
      button.x = x;
      button.y = y;
      event.payload = button;
    } else {
      platform::KeyEvent key;
      key.scancode = static_cast<std::uint32_t>(code);
      key.keycode = static_cast<std::uint32_t>(SDL_GetKeyFromScancode(
          static_cast<SDL_Scancode>(code), SDL_KMOD_NONE, false));
      event.payload = key;
    }
    releases.push_back(std::move(event));
  }
  withheld_ |= held_;
  held_.reset();
  return releases;
}

void NightcapOverlayInput::ShowMotion(float x, float y) {
  const auto feed = CurrentFeed();
  if (feed != nullptr && feed->watching()) feed->Move(x, y);
}

void NightcapOverlayInput::LetGo() {
  if (const auto feed = CurrentFeed()) feed->ReleaseAll();
}

void NightcapOverlayInput::NoteLetters() {
  nightcap::overlay::Letters letters{};
  for (std::size_t i = 0; i < letters.size(); ++i) {
    const SDL_Keycode key = SDL_GetKeyFromScancode(
        static_cast<SDL_Scancode>(nightcap::overlay::kLetterScancodes[i]),
        SDL_KMOD_NONE, false);
    letters[i] = key < 0x80 ? static_cast<char>(key) : '\0';
  }
  if (const auto feed = CurrentFeed()) {
    feed->Relabel(letters);
  } else {
    nightcap::overlay::SetLetters(letters);
  }
}

}  // namespace mocktail::window
