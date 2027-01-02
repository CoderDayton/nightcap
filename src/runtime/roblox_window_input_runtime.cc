#include "runtime/roblox_window_input_runtime.h"

#include <SDL3/SDL_video.h>

#include <cstdio>
#include <string>
#include <utility>
#include <variant>

#include "window/window.h"

namespace mocktail {
namespace runtime {

RobloxWindowInputRuntime::RobloxWindowInputRuntime(
    JniEnvironmentProvider environment, RobloxInputSymbols symbols)
    : text_clipboard_(platform::CreateSdlTextClipboard()),
      runtime_(environment, symbols, text_surface_overlay_.sink(),
               text_clipboard_.get()) {}

RobloxWindowInputRuntime::~RobloxWindowInputRuntime() { Shutdown(); }

Status RobloxWindowInputRuntime::Initialize() {
  if (observer_registered_) {
    return Status::Error(StatusCode::kFailedPrecondition,
                         "window input runtime is already initialized");
  }
  const window::WindowViewportSnapshot window_viewport =
      window::GetWindowViewportSnapshot();
  if (!window_viewport.valid()) {
    return Status::Error(StatusCode::kUnavailable,
                         "SDL input viewport is unavailable");
  }
  auto* sdl_window = static_cast<SDL_Window*>(window::GetBackendWindow());
  if (sdl_window == nullptr) {
    return Status::Error(StatusCode::kUnavailable,
                         "SDL input window is unavailable");
  }
  Status status = text_surface_overlay_.Initialize(
      {window_viewport.pixel_width, window_viewport.pixel_height,
       window_viewport.dpi_scale});
  if (!status.ok()) {
    return status;
  }
  const bool initially_focused =
      (SDL_GetWindowFlags(sdl_window) & SDL_WINDOW_INPUT_FOCUS) != 0;
  status = runtime_.Initialize(
      {window_viewport.logical_width, window_viewport.logical_height,
       window_viewport.pixel_width, window_viewport.pixel_height,
       window_viewport.dpi_scale},
      initially_focused);
  if (!status.ok()) {
    (void)text_surface_overlay_.Shutdown();
    return status;
  }
  if (!window::SetPlatformEventObserver(
          &RobloxWindowInputRuntime::PlatformEventCallback, this)) {
    runtime_.Deactivate();
    (void)text_surface_overlay_.Shutdown();
    return Status::Error(StatusCode::kFailedPrecondition,
                         "SDL platform event observer is unavailable");
  }
  observer_registered_ = true;
  if (!window::SetMouseLockQueryCallback(
          &RobloxWindowInputRuntime::MouseLockQueryCallback, this)) {
    window::ClearPlatformEventObserver();
    observer_registered_ = false;
    runtime_.Deactivate();
    (void)text_surface_overlay_.Shutdown();
    return Status::Error(StatusCode::kFailedPrecondition,
                         "SDL mouse lock query owner is unavailable");
  }
  mouse_lock_query_registered_ = true;
  initialized_ = true;
  if (runtime_.SupportsGamepads()) {
    const Status gamepad_status = gamepads_.Initialize(
        this, &RobloxWindowInputRuntime::GamepadEventCallback);
    if (!gamepad_status.ok()) {
      std::fprintf(stderr, "  [gamepad] unavailable: %s\n",
                   gamepad_status.message().c_str());
    }
  }
  // XR tracked controllers join the same authoritative route. Initialize is a
  // no-op (false) in non-VR builds or without an armed OpenXR backend; that is
  // the normal state, not an error.
  xr_controllers_initialized_ = xr_controllers_.Initialize(
      &RobloxWindowInputRuntime::XrControllerEventCallback, this);
  if (xr_controllers_initialized_) {
    std::fprintf(stderr, "  [vr-input] XR controller delivery armed\n");
  }
  return Status::Ok();
}

void RobloxWindowInputRuntime::GamepadEventCallback(
    void* context, const platform::PlatformEvent& event) {
  auto* self = static_cast<RobloxWindowInputRuntime*>(context);
  (void)self->runtime_.HandleEvent(event);
  self->pad_shown_.Handle(event, self->pad_deadzone_);
}

void RobloxWindowInputRuntime::PlatformEventCallback(
    void* context, const platform::PlatformEvent& event) {
  if (context == nullptr) {
    return;
  }
  auto* self = static_cast<RobloxWindowInputRuntime*>(context);
  if (self->gamepads_.HandleEvent(event)) {
    return;
  }
  if (const auto* resized =
          std::get_if<platform::WindowResizedEvent>(&event.payload)) {
    (void)self->text_surface_overlay_.UpdateViewport(
        {resized->pixel_width, resized->pixel_height, resized->density_scale});
  }
  (void)self->runtime_.HandleEvent(event);
  if (const auto* focus =
          std::get_if<platform::WindowFocusEvent>(&event.payload)) {
    if (focus->focused) {
      self->gamepads_.ResendState();
      self->xr_controllers_.ResendState();
    }
  }
}

Status RobloxWindowInputRuntime::Shutdown() {
  if (!initialized_) {
    return Status::Ok();
  }
  if (observer_registered_) {
    window::ClearPlatformEventObserver();
    observer_registered_ = false;
  }
  if (mouse_lock_query_registered_) {
    window::ClearMouseLockQueryCallback();
    mouse_lock_query_registered_ = false;
  }
  // Disconnect the synthetic XR controller while the router still processes
  // events, so its release path runs through the normal route.
  xr_controllers_.Shutdown();
  xr_controllers_initialized_ = false;
  gamepads_.Shutdown();
  const RobloxInputSnapshot snapshot = runtime_.Snapshot();
  Status status = runtime_.Deactivate();
  Status overlay_status = text_surface_overlay_.Shutdown();
  initialized_ = false;
  if (!status.ok()) {
    return status;
  }
  if (!overlay_status.ok()) {
    return overlay_status;
  }
  if (snapshot.native_errors != 0) {
    return Status::Error(StatusCode::kPlatformError,
                         "Roblox native input reported " +
                             std::to_string(snapshot.native_errors) +
                             " dispatch error(s)");
  }
  std::fprintf(stderr,
               "  [input] typed production input stopped after observer "
               "clear\n");
  return Status::Ok();
}

Status RobloxWindowInputRuntime::BeginTextFocusSession(
    RobloxTextFocusSession session) {
  if (!initialized_) {
    return Status::Error(StatusCode::kFailedPrecondition,
                         "window input runtime is not initialized");
  }
  return runtime_.BeginTextFocusSession(std::move(session));
}

Status RobloxWindowInputRuntime::EndTextFocusSession(int64_t textbox_handle,
                                                     uint64_t generation,
                                                     bool notify_native) {
  if (!initialized_) {
    return Status::Error(StatusCode::kFailedPrecondition,
                         "window input runtime is not initialized");
  }
  return runtime_.EndTextFocusSession(textbox_handle, generation,
                                      notify_native);
}

Status RobloxWindowInputRuntime::ReplaceFocusedTextFromEngine(
    uint64_t generation, std::string authoritative_utf8) {
  if (!initialized_) {
    return Status::Error(StatusCode::kFailedPrecondition,
                         "window input runtime is not initialized");
  }
  return runtime_.ReplaceFocusedTextFromEngine(generation,
                                               std::move(authoritative_utf8));
}

Status RobloxWindowInputRuntime::QueryCurrentTextBoxInfo(
    RobloxNativeTextBoxInfoQueryResult* result) {
  if (!initialized_) {
    return Status::Error(StatusCode::kFailedPrecondition,
                         "window input runtime is not initialized");
  }
  return runtime_.QueryCurrentTextBoxInfo(result);
}

Status RobloxWindowInputRuntime::UpdateTextFocusProperties(
    uint64_t generation, const RobloxTextFocusProperties& properties) {
  if (!initialized_) {
    return Status::Error(StatusCode::kFailedPrecondition,
                         "window input runtime is not initialized");
  }
  return runtime_.UpdateTextFocusProperties(generation, properties);
}

void RobloxWindowInputRuntime::SetRawMouseEnabled(bool enabled) {
  runtime_.SetRawMouseEnabled(enabled);
}

void RobloxWindowInputRuntime::SetGamepadStickDeadzone(float fraction) {
  pad_deadzone_ = fraction;
  runtime_.SetGamepadStickDeadzone(fraction);
}

void RobloxWindowInputRuntime::SetAntiAfk(bool enabled) {
  runtime_.SetAntiAfk(enabled);
}

void RobloxWindowInputRuntime::KeepActive() {
  if (runtime_.NudgeIfIdle(std::chrono::steady_clock::now())) {
    std::fprintf(stderr,
                 "  [input] anti-AFK: tapped Scroll Lock after 10 minutes "
                 "without input\n");
  }
}

RobloxInputSnapshot RobloxWindowInputRuntime::Snapshot() const {
  return runtime_.Snapshot();
}

void RobloxWindowInputRuntime::InjectPlatformEvent(
    const platform::PlatformEvent& event) {
  // Same router and same thread as SDL delivery: the XR controller path is a
  // producer of platform events, not a parallel input stack.
  (void)runtime_.HandleEvent(event);
}

void RobloxWindowInputRuntime::XrControllerEventCallback(
    void* context, const platform::PlatformEvent& event) {
  auto* self = static_cast<RobloxWindowInputRuntime*>(context);
  if (self != nullptr) {
    self->InjectPlatformEvent(event);
  }
}

void RobloxWindowInputRuntime::DrainXrControllers() {
  if (!xr_controllers_initialized_) {
    return;
  }
  xr_controllers_.Drain();
}

void RobloxWindowInputRuntime::RequestXrControllerHaptics(
    int hand, float amplitude, std::uint64_t duration_ns, float frequency_hz) {
  xr_controllers_.RequestHaptics(hand, amplitude, duration_ns, frequency_hz);
}

void RobloxWindowInputRuntime::StopXrControllerHaptics(int hand) {
  xr_controllers_.StopHaptics(hand);
}

bool RobloxWindowInputRuntime::MouseLockQueryCallback(void* context,
                                                      window::MouseLock* lock) {
  if (context == nullptr || lock == nullptr) {
    return false;
  }
  RobloxMouseLock roblox_lock;
  if (!static_cast<RobloxWindowInputRuntime*>(context)
           ->runtime_.GetMainWindowMouseLock(&roblox_lock)
           .ok()) {
    return false;
  }
  lock->center = roblox_lock.center;
  lock->current_position = roblox_lock.current_position;
  lock->reports_current_position = roblox_lock.reports_current_position;
  return true;
}

}  // namespace runtime
}  // namespace mocktail
