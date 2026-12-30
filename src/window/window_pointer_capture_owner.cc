#include "window/window_pointer_capture_owner.h"

#include <SDL3/SDL_events.h>
#include <SDL3/SDL_hints.h>
#include <SDL3/SDL_mouse.h>
#include <SDL3/SDL_video.h>
#include <dlfcn.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <tuple>

#include "window/host_surface_commit_gate.h"
#include "window/wayland_commit_wait.h"

namespace mocktail {
namespace window {

namespace {

// Ends when the queued frames do. 250 ms was too short for four 66 ms frames.
constexpr std::chrono::milliseconds kCenterWarpWait{500};

// ClearQuery may be called by teardown reached from the native query itself.
// Such a call owns the in-flight marker and must not wait for its own stack to
// unwind.
thread_local WindowPointerCaptureOwner* t_pointer_query_owner = nullptr;

struct X11GrabApi {
  int (*get_client_pointer)(void*, unsigned long, int*) = nullptr;
  int (*ungrab_device)(void*, int, unsigned long) = nullptr;
  int (*ungrab_pointer)(void*, unsigned long) = nullptr;
  int (*grab_pointer)(void*, unsigned long, int, unsigned int, int, int,
                      unsigned long, unsigned long, unsigned long) = nullptr;
  int (*sync)(void*, int) = nullptr;
  bool loaded = false;
};

const X11GrabApi& LoadX11GrabApi() {
  static const X11GrabApi api = [] {
    X11GrabApi loaded;
    void* x11 = dlopen("libX11.so.6", RTLD_NOW | RTLD_GLOBAL);
    void* xi = dlopen("libXi.so.6", RTLD_NOW | RTLD_GLOBAL);
    if (x11 == nullptr || xi == nullptr) {
      return loaded;
    }
    loaded.get_client_pointer =
        reinterpret_cast<decltype(loaded.get_client_pointer)>(
            dlsym(xi, "XIGetClientPointer"));
    loaded.ungrab_device = reinterpret_cast<decltype(loaded.ungrab_device)>(
        dlsym(xi, "XIUngrabDevice"));
    loaded.ungrab_pointer = reinterpret_cast<decltype(loaded.ungrab_pointer)>(
        dlsym(x11, "XUngrabPointer"));
    loaded.grab_pointer = reinterpret_cast<decltype(loaded.grab_pointer)>(
        dlsym(x11, "XGrabPointer"));
    loaded.sync =
        reinterpret_cast<decltype(loaded.sync)>(dlsym(x11, "XSync"));
    loaded.loaded = loaded.get_client_pointer != nullptr &&
                    loaded.ungrab_device != nullptr &&
                    loaded.ungrab_pointer != nullptr &&
                    loaded.grab_pointer != nullptr && loaded.sync != nullptr;
    return loaded;
  }();
  return api;
}

void GrabX11PointerWhileButtonHeld(SDL_Window* window) {
  const char* driver = SDL_GetCurrentVideoDriver();
  if (driver == nullptr || std::strcmp(driver, "x11") != 0 ||
      SDL_GetMouseState(nullptr, nullptr) == 0) {
    return;
  }
  const SDL_PropertiesID props = SDL_GetWindowProperties(window);
  void* display = SDL_GetPointerProperty(
      props, SDL_PROP_WINDOW_X11_DISPLAY_POINTER, nullptr);
  const auto x_window = static_cast<unsigned long>(
      SDL_GetNumberProperty(props, SDL_PROP_WINDOW_X11_WINDOW_NUMBER, 0));
  const X11GrabApi& api = LoadX11GrabApi();
  if (display == nullptr || x_window == 0 || !api.loaded) {
    return;
  }
  constexpr unsigned int kEvents =
      (1u << 2) | (1u << 3) | (1u << 6) | (1u << 21);
  constexpr int kGrabModeAsync = 1;
  int pointer = 0;
  if (!api.get_client_pointer(display, 0, &pointer)) {
    return;
  }
  api.ungrab_device(display, pointer, 0);
  api.ungrab_pointer(display, 0);
  const int result =
      api.grab_pointer(display, x_window, 0, kEvents, kGrabModeAsync,
                       kGrabModeAsync, x_window, 0, 0);
  api.sync(display, 0);
  if (result != 0) {
    std::fprintf(stderr, "[cursor] X11 drag grab refused: %d\n", result);
  }
}

}  // namespace

WindowPointerCaptureOwner::WindowPointerCaptureOwner(
    PointerCaptureBackend* backend, FrameCounter presented_frames,
    Clock now_ms)
    : backend_(backend), presented_frames_(presented_frames), now_ms_(now_ms) {}

std::uint64_t WindowPointerCaptureOwner::PresentedFrames() const {
  return presented_frames_ != nullptr ? presented_frames_() : 0;
}

std::uint64_t WindowPointerCaptureOwner::NowMs() const {
  if (now_ms_ != nullptr) {
    return now_ms_();
  }
  return static_cast<std::uint64_t>(
      std::chrono::duration_cast<std::chrono::milliseconds>(
          std::chrono::steady_clock::now().time_since_epoch())
          .count());
}

WindowPointerCaptureOwner::~WindowPointerCaptureOwner() { Shutdown(); }

bool WindowPointerCaptureOwner::RegisterQuery(MouseLockQueryCallback callback,
                                              void* context) {
  if (callback == nullptr || context == nullptr) {
    return false;
  }
  std::lock_guard<std::mutex> lock(mutex_);
  if (clearing_ || callback_ != nullptr) {
    return false;
  }
  callback_ = callback;
  context_ = context;
  return true;
}

void WindowPointerCaptureOwner::ClearQuery() {
  std::unique_lock<std::mutex> lock(mutex_);
  if (clearing_ && t_pointer_query_owner == this) {
    return;
  }
  condition_.wait(lock, [this] { return !clearing_; });
  clearing_ = true;
  callback_ = nullptr;
  context_ = nullptr;
  condition_.notify_all();
  condition_.wait(lock, [this] {
    return in_flight_ == 0 || t_pointer_query_owner == this;
  });
  clearing_ = false;
  lock.unlock();
  condition_.notify_all();
}

bool WindowPointerCaptureOwner::Pump(bool text_input_active) {
  if (!focused_ || vr_active_ || overlay_editing_) {
    // Edit mode's arrow stands in for Roblox's cursor, so there is only one.
    desktop_shows_roblox_cursor_.store(focused_ && !vr_active_,
                                       std::memory_order_relaxed);
    return Apply(false, CursorShape::kArrow, nullptr, false, false);
  }
  MouseLockQueryCallback callback = nullptr;
  void* context = nullptr;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!clearing_ && callback_ != nullptr) {
      callback = callback_;
      context = context_;
      ++in_flight_;
    }
  }

  MouseLock mouse_lock;
  const bool query_ok =
      callback != nullptr &&
      [&] {
        WindowPointerCaptureOwner* previous_query_owner =
            t_pointer_query_owner;
        t_pointer_query_owner = this;
        struct ResetCallbackMarker {
          WindowPointerCaptureOwner* previous_query_owner;
          ~ResetCallbackMarker() {
            t_pointer_query_owner = previous_query_owner;
          }
        } reset_callback_marker{previous_query_owner};
        return callback(context, &mouse_lock);
      }();
  if (callback != nullptr) {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      --in_flight_;
    }
    condition_.notify_all();
  }
  const bool native_lock_active = query_ok && mouse_lock.center;
  const bool client_active = query_ok;
  bool native_capture_active = client_active && native_lock_active;
  if (!native_capture_active && client_active && pointer_centered_ &&
      presented_frames_ != nullptr) {
    const std::uint64_t frames = PresentedFrames();
    const std::uint64_t now = NowMs();
    if (!native_unlock_pending_) {
      native_unlock_pending_ = true;
      native_unlock_frame_ = frames;
      native_unlock_ms_ = now;
    }
    native_capture_active =
        frames - native_unlock_frame_ < kNativeUnlockFrames &&
        now - native_unlock_ms_ < kNativeUnlockMs;
  }
  if (native_lock_active || !native_capture_active) {
    native_unlock_pending_ = false;
  }
  const bool roblox_pans = !query_ok || !mouse_lock.reports_current_position ||
                           mouse_lock.current_position;
  if (right_release_hold_ &&
      (right_button_held_ || NowMs() - right_release_ms_ >= kRightDragReleaseHoldMs)) {
    right_release_hold_ = false;
  }
  const bool right_drag_active = (right_button_held_ || right_release_hold_) &&
                                 game_session_active_ &&
                                 (roblox_pans || right_drag_panning_);
  right_drag_panning_ =
      right_drag_active && !text_input_active &&
      (right_drag_panning_ || (query_ok && mouse_lock.current_position));
  right_drag_capturing_ = right_drag_active && !text_input_active;
  // Roblox can keep Shift Lock active while chat has text focus. Honor that
  // native lock so camera motion stays relative and cannot leave the window.
  // Text editing only suppresses the host's fallback RMB camera capture.
  const bool position_lock_reported =
      query_ok && mouse_lock.reports_current_position &&
      mouse_lock.current_position && !mouse_lock.center &&
      game_session_active_ && !text_input_active;
  if (!position_lock_reported) {
    position_lock_pending_ = false;
    position_lock_active_ = false;
  } else if (!position_lock_active_) {
    if (right_button_held_ || presented_frames_ == nullptr) {
      position_lock_pending_ = false;
    } else {
      const std::uint64_t frames = PresentedFrames();
      const std::uint64_t now = NowMs();
      if (!position_lock_pending_) {
        position_lock_pending_ = true;
        position_lock_frame_ = frames;
        position_lock_ms_ = now;
      }
      position_lock_active_ =
          frames - position_lock_frame_ >= kPositionLockFrames &&
          now - position_lock_ms_ >= kPositionLockMs;
    }
  }
  const bool capture_requested =
      native_capture_active || position_lock_active_ ||
      (right_drag_active && !text_input_active);
  // When capture is released, Roblox still draws its own cursor. Show the
  // system pointer only when the native client cannot provide one, or when
  // Roblox reports a stock cursor the desktop has its own shape for.
  const std::pair<CursorShape, CursorImagePtr> uncaptured_cursor =
      client_active ? CurrentRobloxCursor()
                    : std::pair<CursorShape, CursorImagePtr>{
                          CursorShape::kArrow, nullptr};
  CursorShape cursor = CursorShape::kHidden;
  CursorImagePtr image;
  bool shows_roblox_cursor = false;
  bool center_pointer = false;
  if (!capture_requested) {
    std::tie(cursor, image) = uncaptured_cursor;
    shows_roblox_cursor = client_active;
  } else {
    center_pointer = native_capture_active;
    // Not cursor_, which is the unfocused arrow on a refocusing click.
    if (!captured_) {
      std::tie(capture_cursor_, capture_cursor_image_) = uncaptured_cursor;
    }
    if (backend_ != nullptr && backend_->ShowsCursorWhileCaptured()) {
      if (native_capture_active) {
        // First person and shift lock draw the cursor at the center, so the
        // desktop one goes there and follows what Roblox reports.
        std::tie(cursor, image) = uncaptured_cursor;
      } else {
        // An RMB drag keeps a desktop cursor that was already showing.
        cursor = capture_cursor_;
        image = capture_cursor_image_;
      }
      shows_roblox_cursor = client_active;
    }
  }
  desktop_shows_roblox_cursor_.store(shows_roblox_cursor,
                                     std::memory_order_relaxed);
  return Apply(capture_requested, cursor, std::move(image), center_pointer);
}

void WindowPointerCaptureOwner::PublishRobloxCursor(CursorShape shape,
                                                    CursorImagePtr image) {
  if (shape == CursorShape::kCustom && image == nullptr) {
    shape = CursorShape::kHidden;
  }
  if (shape != CursorShape::kCustom) {
    image.reset();
  }
  const std::uint64_t frame = PresentedFrames();
  std::lock_guard<std::mutex> lock(roblox_cursor_mutex_);
  roblox_cursor_ = shape;
  roblox_cursor_image_ = std::move(image);
  roblox_cursor_reported_ = true;
  roblox_cursor_frame_ = frame;
}

std::pair<CursorShape, CursorImagePtr>
WindowPointerCaptureOwner::CurrentRobloxCursor() {
  const std::uint64_t frame = PresentedFrames();
  std::lock_guard<std::mutex> lock(roblox_cursor_mutex_);
  if (!roblox_cursor_reported_ ||
      frame - roblox_cursor_frame_ > kRobloxCursorLifetimeFrames) {
    return {CursorShape::kHidden, nullptr};
  }
  return {roblox_cursor_, roblox_cursor_image_};
}

bool WindowPointerCaptureOwner::OnRightButton(
    bool pressed, bool text_input_active,
    std::optional<PointerPosition> position) {
  if (pressed) {
    focused_ = true;
  }
  // A capture that starts later in the hold anchors where the pointer is then.
  const bool anchor =
      pressed && backend_ != nullptr && !right_button_held_ && !captured_;
  if (anchor) backend_->SetPressAnchor(position);
  if (!pressed && right_button_held_ && right_drag_capturing_) {
    right_release_hold_ = true;
    right_release_ms_ = NowMs();
  }
  right_button_held_ = pressed;
  const bool applied = Pump(text_input_active);
  if (anchor) backend_->SetPressAnchor(std::nullopt);
  return applied;
}

void WindowPointerCaptureOwner::SetGameSessionActive(bool active) {
  game_session_active_ = active;
}

void WindowPointerCaptureOwner::SetVrActive(bool active) {
  vr_active_ = active;
}

bool WindowPointerCaptureOwner::SetOverlayEditing(bool editing,
                                                  bool text_input_active) {
  overlay_editing_ = editing;
  if (editing) {
    // Its release does not arrive here.
    right_button_held_ = false;
    right_release_hold_ = false;
    position_lock_pending_ = false;
    position_lock_active_ = false;
  }
  return Pump(text_input_active);
}

bool WindowPointerCaptureOwner::OnShiftKeyPressed(bool text_input_active) {
  focused_ = true;
  return Pump(text_input_active);
}

bool WindowPointerCaptureOwner::OnFocusGained(bool text_input_active) {
  focused_ = true;
  return Pump(text_input_active);
}

bool WindowPointerCaptureOwner::OnFocusLost() {
  focused_ = false;
  desktop_shows_roblox_cursor_.store(false, std::memory_order_relaxed);
  right_button_held_ = false;
  right_release_hold_ = false;
  position_lock_pending_ = false;
  position_lock_active_ = false;
  // The pointer now belongs to whichever window took focus.
  return Apply(false, CursorShape::kArrow, nullptr, false, false);
}

bool WindowPointerCaptureOwner::Shutdown() {
  ClearQuery();
  focused_ = false;
  desktop_shows_roblox_cursor_.store(false, std::memory_order_relaxed);
  right_button_held_ = false;
  right_release_hold_ = false;
  position_lock_pending_ = false;
  position_lock_active_ = false;
  return Apply(false, CursorShape::kArrow);
}

bool WindowPointerCaptureOwner::Apply(bool capture, CursorShape cursor,
                                      CursorImagePtr image,
                                      bool center_pointer,
                                      bool restore_pointer) {
  center_pointer = center_pointer && capture;
  if (capture == captured_ && cursor == cursor_ &&
      image.get() == cursor_image_.get() &&
      center_pointer == pointer_centered_) {
    return true;
  }
  if (backend_ == nullptr) {
    captured_ = false;
    cursor_ = CursorShape::kArrow;
    cursor_image_.reset();
    return !capture && cursor == CursorShape::kArrow;
  }
  // Read before the backend warps, so the warp's event is not older.
  const std::uint64_t applied_ms = NowMs();
  if (backend_->Apply(capture, cursor, image, center_pointer,
                      restore_pointer)) {
    const bool capture_changed = capture != captured_;
    const bool visibility_changed =
        (cursor == CursorShape::kHidden) != (cursor_ == CursorShape::kHidden);
    captured_ = capture;
    if (capture_changed) {
      capture_release_motion_pending_ = !capture;
      capture_release_ms_ = applied_ms;
    }
    cursor_ = cursor;
    cursor_image_ = std::move(image);
    if (center_pointer && !pointer_centered_) {
      pointer_recenter_pending_ = true;
    }
    pointer_centered_ = center_pointer;
    if (capture_changed && capture) {
      std::fprintf(stderr, "  [input] SDL relative pointer capture enabled\n");
    } else if (capture_changed) {
      std::fprintf(stderr, "  [input] SDL relative pointer capture released\n");
    }
    // Shape changes follow every hover, so only visibility is logged.
    if (visibility_changed) {
      std::fprintf(stderr, "  [input] SDL system cursor %s\n",
                   cursor != CursorShape::kHidden ? "shown" : "hidden");
    }
    return true;
  }
  backend_->Apply(false, CursorShape::kArrow, nullptr, false, restore_pointer);
  if (captured_) {
    capture_release_motion_pending_ = true;
    capture_release_ms_ = applied_ms;
  }
  captured_ = false;
  cursor_ = CursorShape::kArrow;
  cursor_image_.reset();
  pointer_centered_ = false;
  return false;
}

bool SdlPointerCaptureBackend::ShowsCursorWhileCaptured() const {
  // Wayland locks the pointer in place for relative mode. Other drivers
  // confine it to the window center, where a shown cursor would jump.
  const char* driver = SDL_GetCurrentVideoDriver();
  return driver != nullptr && std::strcmp(driver, "wayland") == 0;
}

void* SdlPointerCaptureBackend::CursorFor(CursorShape cursor,
                                         const CursorImagePtr& image) {
  if (cursor == CursorShape::kCustom) {
    if (image == nullptr) {
      return nullptr;
    }
    for (const auto& [cached, sdl_cursor] : custom_cursors_) {
      if (cached == image) {
        return sdl_cursor;
      }
    }
    SDL_Surface* surface = SDL_CreateSurfaceFrom(
        static_cast<int>(image->width), static_cast<int>(image->height),
        SDL_PIXELFORMAT_RGBA32, const_cast<std::uint8_t*>(image->rgba.data()),
        static_cast<int>(image->width * 4));
    if (surface == nullptr) {
      return nullptr;
    }
    SDL_Cursor* created =
        SDL_CreateColorCursor(surface, static_cast<int>(image->hot_x),
                              static_cast<int>(image->hot_y));
    SDL_DestroySurface(surface);
    if (created == nullptr) {
      return nullptr;
    }
    // Games that animate their cursor swap pictures every few frames.
    constexpr std::size_t kMaxCustomCursors = 16;
    if (custom_cursors_.size() >= kMaxCustomCursors) {
      const auto oldest = std::find_if(
          custom_cursors_.begin(), custom_cursors_.end(),
          [this](const auto& entry) { return entry.second != current_cursor_; });
      SDL_DestroyCursor(static_cast<SDL_Cursor*>(oldest->second));
      custom_cursors_.erase(oldest);
    }
    custom_cursors_.emplace_back(image, created);
    return created;
  }
  const auto index = static_cast<std::size_t>(cursor);
  if (system_cursors_[index] == nullptr) {
    const SDL_SystemCursor id =
        cursor == CursorShape::kPointer ? SDL_SYSTEM_CURSOR_POINTER
        : cursor == CursorShape::kText  ? SDL_SYSTEM_CURSOR_TEXT
                                        : SDL_SYSTEM_CURSOR_DEFAULT;
    system_cursors_[index] = SDL_CreateSystemCursor(id);
  }
  return system_cursors_[index];
}

bool SdlPointerCaptureBackend::Apply(bool relative_mode, CursorShape cursor,
                                     const CursorImagePtr& image,
                                     bool center_pointer,
                                     bool restore_pointer) {
  auto* window = static_cast<SDL_Window*>(window_);
  if (window == nullptr) {
    return false;
  }

  // Only for centering: any other warp goes where the locked pointer already is.
  const bool wait_to_center = relative_mode && center_pointer &&
                              !pointer_centered_ && !center_wait_spent_ &&
                              ShowsCursorWhileCaptured() &&
                              NightcapRunsOnNiri();
  const auto wait_deadline = std::chrono::steady_clock::now() + kCenterWarpWait;
  // Leaving relative mode makes SDL warp the pointer, which commits the
  // window surface on Wayland compositors without wp_pointer_warp_v1.
  HostSurfaceCommitGate::MainThreadScope commit_scope(
      ProcessHostSurfaceCommitGate(),
      wait_to_center ? kCenterWarpWait
                     : HostSurfaceCommitGate::kMainThreadWait);
  // Read whenever relative mode or the cursor changes, so it is set first.
  SDL_SetHint(SDL_HINT_MOUSE_RELATIVE_CURSOR_VISIBLE,
              relative_mode && cursor != CursorShape::kHidden ? "1" : "0");
  if (wait_to_center) {
    // A refused lock is retried on every pump; those retries must not wait.
    center_wait_spent_ = true;
    if (commit_scope.owns_lock()) {
      NightcapWaitForSurfaceCommits(
          window, std::chrono::duration_cast<std::chrono::milliseconds>(
                      wait_deadline - std::chrono::steady_clock::now()));
    } else {
      std::fprintf(stderr, "[cursor] centering without waiting: present stuck\n");
    }
  }
  if (relative_mode && !relative_mode_) {
    // The press point, not the current state: later motion in the same event
    // batch has already moved SDL's pointer.
    if (press_anchor_) {
      capture_anchor_x_ = press_anchor_->x;
      capture_anchor_y_ = press_anchor_->y;
    } else {
      SDL_GetMouseState(&capture_anchor_x_, &capture_anchor_y_);
    }
    capture_anchor_valid_ = true;
    anchor_centered_ = false;
    // KWin keeps the last warp as the place to drop the pointer when a lock
    // ends, and ends this lock before the release warp counts. Warp to the
    // anchor now, where the pointer already is, so that place is this one.
    if (ShowsCursorWhileCaptured()) {
      SDL_WarpMouseInWindow(window, capture_anchor_x_, capture_anchor_y_);
    }
    SDL_SetWindowMouseGrab(window, true);
    GrabX11PointerWhileButtonHeld(window);
  }
  // Before relative mode starts: Wayland then locks the pointer where it is.
  if (relative_mode && center_pointer && !pointer_centered_) {
    int width = 0;
    int height = 0;
    if (SDL_GetWindowSize(window, &width, &height)) {
      SDL_WarpMouseInWindow(window, width / 2.0f, height / 2.0f);
      // Shift lock or first person can start during an RMB camera drag.
      // SDL only records a warp made in relative mode, and moves the pointer
      // to it as relative mode ends, so leave and re-enter to relock there.
      if (relative_mode_ && SDL_SetWindowRelativeMouseMode(window, false) &&
          !SDL_SetWindowRelativeMouseMode(window, true)) {
        relative_mode_ = false;
        capture_anchor_valid_ = false;
        SDL_SetWindowMouseGrab(window, false);
        return false;
      }
    }
  }
  if (pointer_centered_ && !(relative_mode && center_pointer)) {
    int width = 0;
    int height = 0;
    if (SDL_GetWindowSize(window, &width, &height)) {
      capture_anchor_x_ = width / 2.0f;
      capture_anchor_y_ = height / 2.0f;
      capture_anchor_valid_ = true;
      anchor_centered_ = true;
    }
  }
  pointer_centered_ = relative_mode && center_pointer;
  const bool restore = restore_pointer && !relative_mode && relative_mode_ &&
                       capture_anchor_valid_;
  if (restore) {
    // SDL requires the warp before relative mode is disabled. This preserves
    // the desktop pointer position across Roblox's transient RMB camera drag.
    int width = 0;
    int height = 0;
    if (SDL_GetWindowSize(window, &width, &height) && width > 0 &&
        height > 0) {
      capture_anchor_x_ = std::clamp(capture_anchor_x_, 0.0f,
                                     static_cast<float>(width - 1));
      capture_anchor_y_ = std::clamp(capture_anchor_y_, 0.0f,
                                     static_cast<float>(height - 1));
    }
    SDL_WarpMouseInWindow(window, capture_anchor_x_, capture_anchor_y_);
  }
  if (!relative_mode && relative_mode_) {
    SDL_SetWindowMouseGrab(window, false);
  }
  if (relative_mode != relative_mode_ &&
      !SDL_SetWindowRelativeMouseMode(window, relative_mode)) {
    if (relative_mode) {
      capture_anchor_valid_ = false;
      SDL_SetWindowMouseGrab(window, false);
    }
    return false;
  }
  if (restore && anchor_centered_) {
    SDL_Event motion{};
    motion.type = SDL_EVENT_MOUSE_MOTION;
    motion.motion.windowID = SDL_GetWindowID(window);
    motion.motion.state = SDL_GetMouseState(nullptr, nullptr);
    motion.motion.x = capture_anchor_x_;
    motion.motion.y = capture_anchor_y_;
    SDL_PushEvent(&motion);
  }
  relative_mode_ = relative_mode;
  if (relative_mode_) {
    center_wait_spent_ = false;
  } else {
    capture_anchor_valid_ = false;
  }
  if (cursor == CursorShape::kHidden) {
    return SDL_HideCursor();
  }
  void* wanted = CursorFor(cursor, image);
  if (wanted == nullptr && cursor == CursorShape::kCustom) {
    wanted = CursorFor(CursorShape::kArrow, nullptr);
  }
  // A desktop without the shape keeps the cursor SDL already shows.
  if (wanted != nullptr && wanted != current_cursor_ &&
      SDL_SetCursor(static_cast<SDL_Cursor*>(wanted))) {
    current_cursor_ = wanted;
  }
  return SDL_ShowCursor();
}

}  // namespace window
}  // namespace mocktail
