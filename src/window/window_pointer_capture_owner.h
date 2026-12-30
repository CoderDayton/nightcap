#ifndef MOCKTAIL_WINDOW_WINDOW_POINTER_CAPTURE_OWNER_H_
#define MOCKTAIL_WINDOW_WINDOW_POINTER_CAPTURE_OWNER_H_

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <utility>
#include <vector>

#include "mocktail/cursor_image.h"

namespace mocktail {
namespace window {

struct MouseLock {
  bool center = false;
  bool current_position = false;
  bool reports_current_position = false;
};

using MouseLockQueryCallback = bool (*)(void* context, MouseLock* lock);

// The desktop cursor shown over the window. kHidden leaves the pointer to
// Roblox, which draws its own. kCustom shows a game's own cursor picture.
enum class CursorShape : std::uint8_t {
  kHidden,
  kArrow,
  kPointer,
  kText,
  kCustom,
};

using CursorImagePtr = std::shared_ptr<const CursorImage>;

struct PointerPosition {
  float x = 0.0f;
  float y = 0.0f;
};

class PointerCaptureBackend {
 public:
  virtual ~PointerCaptureBackend() = default;
  // `image` is set for kCustom only.
  // `center_pointer` moves the pointer to the middle of the window as
  // relative mode starts, where Roblox draws its cursor under its own lock.
  // `restore_pointer` puts the pointer back where the capture began as it
  // ends; false once focus has moved to another window.
  virtual bool Apply(bool relative_mode, CursorShape cursor,
                     const CursorImagePtr& image, bool center_pointer,
                     bool restore_pointer) = 0;
  // True when a cursor shown during relative mode stays where the capture
  // began, instead of following the hidden pointer.
  virtual bool ShowsCursorWhileCaptured() const { return false; }
  // Set only while an RMB press is handled: the anchor if it starts a capture.
  virtual void SetPressAnchor(std::optional<PointerPosition> /*anchor*/) {}
};

class WindowPointerCaptureOwner final {
 public:
  // Counts the frames presented to the window. Without one, Roblox's
  // reports never go stale.
  using FrameCounter = std::uint64_t (*)();
  using Clock = std::uint64_t (*)();

  explicit WindowPointerCaptureOwner(PointerCaptureBackend* backend,
                                     FrameCounter presented_frames = nullptr,
                                     Clock now_ms = nullptr);
  ~WindowPointerCaptureOwner();

  WindowPointerCaptureOwner(const WindowPointerCaptureOwner&) = delete;
  WindowPointerCaptureOwner& operator=(const WindowPointerCaptureOwner&) =
      delete;

  bool RegisterQuery(MouseLockQueryCallback callback, void* context);
  void ClearQuery();
  bool Pump(bool text_input_active);
  // Android's lock-center query does not represent desktop RMB camera drag,
  // so the SDL owner tracks that transient capture source independently.
  // `position` is the press point in window coordinates, from the event.
  bool OnRightButton(bool pressed, bool text_input_active,
                     std::optional<PointerPosition> position = std::nullopt);
  // The RMB fallback only stands in for a camera. Outside an experience there
  // is none, and capturing there freezes the cursor over Roblox's own UI.
  // Starts false: the app surface is what the client shows first.
  void SetGameSessionActive(bool active);
  // In VR the controllers aim and the desktop window only mirrors the left
  // eye, so neither Roblox's mouse lock nor RMB drag may trap the pointer.
  void SetVrActive(bool active);
  // The overlays' edit mode needs a free, visible pointer. SDL thread only.
  bool SetOverlayEditing(bool editing, bool text_input_active);
  // Shift can enable Roblox's persistent mouse lock while a transient RMB
  // camera drag is active. Refresh the native state after dispatching that
  // key so the subsequent RMB release preserves the intentional lock.
  bool OnShiftKeyPressed(bool text_input_active);
  // A capture's end warps the pointer to its anchor, and SDL reports that as
  // motion whose delta must not reach Roblox. True once, for the first moving
  // event stamped (on the owner's clock) at or after the release.
  bool TakeCaptureReleaseMotion(std::uint64_t event_ms, bool moved) {
    if (!capture_release_motion_pending_ || !moved ||
        event_ms < capture_release_ms_) {
      return false;
    }
    capture_release_motion_pending_ = false;
    return true;
  }
  // Focus loss reveals the system cursor. Regaining focus must re-apply the
  // pointer state immediately: Pump() runs at the top of the frame, before
  // SDL_PollEvent delivers the focus event, so deferring the re-apply leaves
  // the desktop arrow on screen for at least one whole frame.
  bool OnFocusGained(bool text_input_active);
  bool OnFocusLost();
  bool Shutdown();

  // The stock cursor Roblox would draw this frame, as its system-cursor
  // equivalent, or kHidden when it draws a custom one or none. Called from
  // Roblox's render thread each time it draws the cursor. While these keep
  // arriving, Pump shows that desktop cursor instead of hiding the pointer.
  void PublishRobloxCursor(CursorShape shape, CursorImagePtr image = nullptr);
  // True while a cursor Roblox reports would be shown by the desktop. When
  // false, as under shift lock or first person, Roblox must keep drawing its
  // cursor, such as a game's crosshair. Read from Roblox's render thread.
  bool DesktopShowsRobloxCursor() const {
    return desktop_shows_roblox_cursor_.load(std::memory_order_relaxed);
  }

  bool TakePointerRecenter() {
    const bool pending = pointer_recenter_pending_;
    pointer_recenter_pending_ = false;
    return pending;
  }

  bool captured() const { return captured_; }
  bool cursor_visible() const { return cursor_ != CursorShape::kHidden; }
  CursorShape cursor() const { return cursor_; }
  const CursorImagePtr& cursor_image() const { return cursor_image_; }

 private:
  friend class WindowPointerCaptureOwnerTestPeer;

  // Roblox stops reporting when it stops drawing a cursor, such as on a
  // loading screen: frames still reach the window, without a report. A
  // Roblox that presents nothing, as when the screen sits still, leaves the
  // last frame and its cursor on screen, so the report holds.
  static constexpr std::uint64_t kRobloxCursorLifetimeFrames = 8;
  static constexpr std::uint64_t kNativeUnlockFrames = 3;
  static constexpr std::uint64_t kNativeUnlockMs = 250;
  static constexpr std::uint64_t kPositionLockFrames = 10;
  static constexpr std::uint64_t kPositionLockMs = 150;
  // A camera drag stays captured this long after the release, so a flick that
  // ends mid-motion does not throw the cursor across the window.
  static constexpr std::uint64_t kRightDragReleaseHoldMs = 50;

  std::uint64_t PresentedFrames() const;
  std::uint64_t NowMs() const;

  bool Apply(bool capture, CursorShape cursor, CursorImagePtr image = nullptr,
             bool center_pointer = false, bool restore_pointer = true);
  std::pair<CursorShape, CursorImagePtr> CurrentRobloxCursor();

  PointerCaptureBackend* backend_ = nullptr;
  std::mutex mutex_;
  std::condition_variable condition_;
  MouseLockQueryCallback callback_ = nullptr;
  void* context_ = nullptr;
  std::size_t in_flight_ = 0;
  bool clearing_ = false;
  bool focused_ = true;
  bool overlay_editing_ = false;
  bool right_button_held_ = false;
  bool right_drag_panning_ = false;
  bool right_drag_capturing_ = false;
  bool right_release_hold_ = false;
  std::uint64_t right_release_ms_ = 0;
  // Written by the experience composition, read on the SDL thread.
  std::atomic<bool> game_session_active_{false};
  std::atomic<bool> vr_active_{false};
  bool capture_release_motion_pending_ = false;
  std::uint64_t capture_release_ms_ = 0;
  bool native_unlock_pending_ = false;
  std::uint64_t native_unlock_frame_ = 0;
  std::uint64_t native_unlock_ms_ = 0;
  bool position_lock_pending_ = false;
  bool position_lock_active_ = false;
  std::uint64_t position_lock_frame_ = 0;
  std::uint64_t position_lock_ms_ = 0;
  bool captured_ = false;
  CursorShape cursor_ = CursorShape::kArrow;
  CursorImagePtr cursor_image_;
  bool pointer_centered_ = false;
  bool pointer_recenter_pending_ = false;
  // What showed when the current capture began. An RMB camera drag keeps it
  // on screen at the press point; kHidden leaves the drag to Roblox.
  CursorShape capture_cursor_ = CursorShape::kHidden;
  CursorImagePtr capture_cursor_image_;
  FrameCounter presented_frames_ = nullptr;
  Clock now_ms_ = nullptr;
  // Written on Roblox's render thread, read on the SDL thread.
  std::mutex roblox_cursor_mutex_;
  CursorShape roblox_cursor_ = CursorShape::kHidden;
  CursorImagePtr roblox_cursor_image_;
  bool roblox_cursor_reported_ = false;
  std::atomic<bool> desktop_shows_roblox_cursor_{false};
  // PresentedFrames() at the last report.
  std::uint64_t roblox_cursor_frame_ = 0;
};

class SdlPointerCaptureBackend final : public PointerCaptureBackend {
 public:
  explicit SdlPointerCaptureBackend(void* window) : window_(window) {}

  bool Apply(bool relative_mode, CursorShape cursor,
             const CursorImagePtr& image, bool center_pointer,
             bool restore_pointer) override;
  bool ShowsCursorWhileCaptured() const override;
  void SetPressAnchor(std::optional<PointerPosition> anchor) override {
    press_anchor_ = anchor;
  }

 private:
  // The SDL cursor for a shape, or for a game's picture; null when the
  // desktop cannot make it.
  void* CursorFor(CursorShape cursor, const CursorImagePtr& image);

  void* window_ = nullptr;
  // Created on first use and freed by SDL when the video subsystem quits.
  void* system_cursors_[4] = {};
  // Recent game cursors, oldest first.
  std::vector<std::pair<CursorImagePtr, void*>> custom_cursors_;
  void* current_cursor_ = nullptr;
  float capture_anchor_x_ = 0.0f;
  float capture_anchor_y_ = 0.0f;
  std::optional<PointerPosition> press_anchor_;
  bool relative_mode_ = false;
  bool center_wait_spent_ = false;
  bool pointer_centered_ = false;
  bool capture_anchor_valid_ = false;
  bool anchor_centered_ = false;
};

}  // namespace window
}  // namespace mocktail

#endif  // MOCKTAIL_WINDOW_WINDOW_POINTER_CAPTURE_OWNER_H_
