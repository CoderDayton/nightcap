#ifndef MOCKTAIL_PLATFORM_PLATFORM_RUNTIME_H_
#define MOCKTAIL_PLATFORM_PLATFORM_RUNTIME_H_

#include <cmath>
#include <cstdint>
#include <string>
#include <variant>

namespace mocktail {
namespace platform {

struct QuitEvent {};

// Android exposes pointer and TextBox geometry in density-independent surface
// coordinates. SDL exposes pointer positions in logical window coordinates,
// while Vulkan presents to the pixel-sized drawable. Keep all three spaces in
// one value so input, IME placement and same-surface overlays use exact inverse
// transforms.
struct SurfaceCoordinateTransform {
  int32_t logical_width = 0;
  int32_t logical_height = 0;
  int32_t pixel_width = 0;
  int32_t pixel_height = 0;
  float density_scale = 1.0F;

  bool valid() const {
    return logical_width > 0 && logical_height > 0 && pixel_width > 0 &&
           pixel_height > 0 && std::isfinite(density_scale) &&
           density_scale > 0.0F;
  }

  float guest_width() const {
    return valid() ? static_cast<float>(pixel_width) / density_scale : 0.0F;
  }
  float guest_height() const {
    return valid() ? static_cast<float>(pixel_height) / density_scale : 0.0F;
  }
  int32_t rounded_guest_width() const {
    return valid() ? static_cast<int32_t>(std::lround(guest_width())) : 0;
  }
  int32_t rounded_guest_height() const {
    return valid() ? static_cast<int32_t>(std::lround(guest_height())) : 0;
  }

  float HostLogicalToGuestX(float coordinate) const {
    return valid() ? coordinate * static_cast<float>(pixel_width) /
                         static_cast<float>(logical_width) / density_scale
                   : coordinate;
  }
  float HostLogicalToGuestY(float coordinate) const {
    return valid() ? coordinate * static_cast<float>(pixel_height) /
                         static_cast<float>(logical_height) / density_scale
                   : coordinate;
  }
  float GuestToHostLogicalX(float coordinate) const {
    return valid() ? coordinate * density_scale *
                         static_cast<float>(logical_width) /
                         static_cast<float>(pixel_width)
                   : coordinate;
  }
  float GuestToHostLogicalY(float coordinate) const {
    return valid() ? coordinate * density_scale *
                         static_cast<float>(logical_height) /
                         static_cast<float>(pixel_height)
                   : coordinate;
  }
};

struct WindowResizedEvent {
  int logical_width = 0;
  int logical_height = 0;
  int pixel_width = 0;
  int pixel_height = 0;
  // Android DisplayMetrics.density equivalent. This is independent of the
  // logical-to-pixel drawable ratio on X11/XWayland.
  float density_scale = 1.0F;
};

struct WindowFocusEvent {
  bool focused = false;
};

struct KeyEvent {
  bool pressed = false;
  bool repeat = false;
  std::uint32_t scancode = 0;
  std::uint32_t keycode = 0;
  std::uint32_t modifiers = 0;
};

struct TextInputEvent {
  std::string text;
};

struct TextEditingEvent {
  std::string text;
  int start = 0;
  int length = 0;
};

struct MouseMotionEvent {
  float x = 0.0f;
  float y = 0.0f;
  float delta_x = 0.0f;
  float delta_y = 0.0f;
  std::uint32_t buttons = 0;
  // True while the window holds relative mouse mode. The absolute coordinates
  // are meaningless then: X11 reports zeroes, Wayland reports a position that
  // accumulates the deltas and can leave the window entirely.
  bool relative = false;
  // SDL mouse instance. SDL_TOUCH_MOUSEID and SDL_PEN_MOUSEID mark events SDL
  // synthesized from a touch or a pen.
  std::uint32_t source_id = 0;
};

struct MouseButtonEvent {
  bool pressed = false;
  std::uint8_t button = 0;
  std::uint8_t clicks = 0;
  float x = 0.0f;
  float y = 0.0f;
  // See MouseMotionEvent::relative.
  bool relative = false;
  std::uint32_t source_id = 0;
};

struct MouseWheelEvent {
  float delta_x = 0.0f;
  float delta_y = 0.0f;
  float mouse_x = 0.0f;
  float mouse_y = 0.0f;
  // See MouseMotionEvent::relative.
  bool relative = false;
};

struct TouchEvent {
  enum class Action {
    kDown = 0,
    kMove,
    kUp,
    kCancelled,
  };
  // A touchpad reports indirect touches; a touchscreen reports direct ones.
  enum class DeviceKind {
    kUnknown = 0,
    kDirect,
    kIndirectAbsolute,
    kIndirectRelative,
  };

  Action action = Action::kMove;
  std::int64_t touch_id = 0;
  std::int64_t finger_id = 0;
  float x = 0.0f;
  float y = 0.0f;
  float delta_x = 0.0f;
  float delta_y = 0.0f;
  float pressure = 0.0f;
  DeviceKind device_kind = DeviceKind::kUnknown;
};

enum class GamepadFamily {
  kUnknown,
  kXbox,
  kPlayStation4,
  kPlayStation5,
  kNintendoSwitch,
};

struct GamepadDescriptor {
  GamepadFamily family = GamepadFamily::kUnknown;
  std::string name;
  // Bit positions are SDL's standardized gamepad buttons and axes, not raw
  // joystick indices or Android key codes.
  std::uint32_t buttons = 0;
  std::uint32_t axes = 0;
  bool ignores_window_focus = false;
};

struct GamepadConnectionEvent {
  std::int64_t instance_id = 0;
  bool connected = false;
  GamepadDescriptor descriptor{};
  bool remapped = false;
};

struct GamepadAxisEvent {
  std::int64_t instance_id = 0;
  std::uint8_t axis = 0;
  std::int16_t value = 0;
};

struct GamepadButtonEvent {
  std::int64_t instance_id = 0;
  std::uint8_t button = 0;
  bool pressed = false;
};

using PlatformEventPayload =
    std::variant<QuitEvent, WindowResizedEvent, WindowFocusEvent, KeyEvent,
                 TextInputEvent, TextEditingEvent, MouseMotionEvent,
                 MouseButtonEvent, MouseWheelEvent, TouchEvent,
                 GamepadConnectionEvent, GamepadAxisEvent, GamepadButtonEvent>;

struct PlatformEvent {
  std::uint64_t timestamp_ns = 0;
  PlatformEventPayload payload = QuitEvent{};
};

}  // namespace platform
}  // namespace mocktail

#endif  // MOCKTAIL_PLATFORM_PLATFORM_RUNTIME_H_
