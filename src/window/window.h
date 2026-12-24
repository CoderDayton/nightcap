#ifndef MOCKTAIL_WINDOW_WINDOW_H_
#define MOCKTAIL_WINDOW_WINDOW_H_

#include <cstdint>
#include <filesystem>

#include "mocktail/platform/display_refresh_capabilities.h"
#include "mocktail/status.h"
#include "window/platform_event_observer.h"
#include "window/present_observer.h"
#include "window/window_pointer_capture_owner.h"
#include "window/window_surface_lifecycle.h"
#include "window/window_text_input_owner.h"

namespace mocktail {
namespace window {

using PreTextInputPumpCallback = bool (*)(void* context);
using FullscreenStateSyncCallback = bool (*)(void* context, bool fullscreen);

// Configures persistent geometry and fullscreen state before Init().
Status ConfigureWindowStatePersistence(const std::filesystem::path& path);

bool Init(int width, int height, const char* title);

// Returns false after the user requests quit.
bool PumpEvents();

// Paces SDL polling at 240 Hz without smoothing raw input. Returns the
// nanoseconds it asked to sleep (0 if the tick already
// missed the slot or SDL still has events).
uint64_t PaceInputPump();

// True when CachedPresentModePolicy() is unthrottled.
bool UnthrottledPresentationRequested();

// Queues supported GameActivity fullscreen flags for the SDL thread.
bool RequestFullscreenFromAndroidWindowFlags(int flags, int mask);

// Converts the Android fullscreen menu request into an SDL-thread toggle.
bool RequestFullscreenFromRobloxMenuLog(const char* tag, const char* message);

// Mirrors SDL fullscreen changes into UserGameSettings.InFullScreen().
bool SetFullscreenStateSyncCallback(FullscreenStateSyncCallback callback,
                                    void* context);
void ClearFullscreenStateSyncCallback();

// The initial mapped surface is generation 1 and has no synthetic Created
// event.
bool PollWindowSurfaceEvent(WindowSurfaceEvent* event);
WindowSurfaceSnapshot GetWindowSurfaceSnapshot();

// Records an event only after the GAME/JNI bridge commits it.
Status RecordResizeReadinessSurfaceCommit(const WindowSurfaceEvent& event);

// Completes the optional resize gate after Roblox reaches Stopped.
Status StopResizeReadiness();
Status ResizeReadinessCompletionStatus();
Status QuitFailureStatus();

struct WindowViewportSnapshot {
  int logical_width = 0;
  int logical_height = 0;
  int pixel_width = 0;
  int pixel_height = 0;
  float dpi_scale = 1.0f;

  bool valid() const {
    return logical_width > 0 && logical_height > 0 && pixel_width > 0 &&
           pixel_height > 0;
  }
};

// Keep logical input and pixel surface extents separate on high-DPI displays.
WindowViewportSnapshot GetWindowViewportSnapshot();

platform::DisplayRefreshCapabilities GetDisplayRefreshCapabilities();

// Called once, on the event-pump thread, after the first frame is presented.
using FirstPresentListener = void (*)(void* context);
void SetFirstPresentListener(FirstPresentListener listener, void* context);
void ClearFirstPresentListener();

// Called on the main thread when the window appears. Set it before Init.
void SetShownListener(void (*listener)(void* context), void* context);

// Registers the sole consumer of converted input and focus events.
bool SetPlatformEventObserver(PlatformEventObserver observer, void* context);
void ClearPlatformEventObserver();

// Applies MouseBehavior.LockCenter through SDL relative mouse mode.
bool SetMouseLockQueryCallback(MouseLockQueryCallback callback, void* context);
void ClearMouseLockQueryCallback();

// Gates the RMB camera-drag fallback, which only stands in for a camera and
// must not capture over the app surface's own UI.
void SetGameSessionActive(bool active);
bool GameSessionActive();

void RequestQuit();

// The system cursor that stands in for the one Roblox draws this frame, and
// for kCustom the game's picture. Called from Roblox's render thread.
void PublishRobloxCursor(CursorShape shape, CursorImagePtr image = nullptr);
// Whether the desktop would show such a cursor now. Called from Roblox's
// render thread.
bool DesktopShowsRobloxCursor();

// Clear waits for a pre-input callback already in flight.
bool SetPreTextInputPumpCallback(PreTextInputPumpCallback callback,
                                 void* context);
void ClearPreTextInputPumpCallback();

// Guest callbacks enqueue state; PumpEvents applies it on SDL's main thread.
void SetWindowTextInputOwnerEnabled(bool enabled);
bool RequestShowTextInput(uint64_t generation, const TextInputArea& area,
                          const TextInputOptions& options);
bool RequestHideTextInput(uint64_t generation);

// In-headset keyboard support. TextInputRequested reports whether Roblox
// currently wants an on-screen keyboard (between showKeyboard and the matching
// hideKeyboard). The Queue calls are safe from any thread; PumpEvents delivers
// them on the main thread as the same platform events a physical keyboard
// produces, so the focused TextBox edits them identically.
bool TextInputRequested();
void QueueVirtualTextInput(const char* utf8);
void QueueVirtualKeyPress(uint32_t scancode, bool ctrl = false);

void* GetEGLDisplay();

void* GetEGLSurface();

void* GetEGLContext();

void* GetEGLConfig();

// Raw Android surface returned by ANativeWindow_fromSurface().
void* GetNativeWindow();

// Host-only SDL_Window handle for Vulkan WSI.
void* GetBackendWindow();

bool UsesDirectVulkan();

// Returns nullptr before Init() or without a GL backend.
void* GetGLProcAddress(const char* name);

bool SwapBuffers();
bool SetSwapInterval(int interval);

bool HasPresentedFrame();
std::uint64_t PresentedFrameCount();

// Set once the window closes; graphics teardown then leaves host objects to
// process exit instead of destroying them.
void NoteAppExiting();

// Records a real vkQueuePresentKHR; tests must not fabricate readiness.
void NoteVulkanPresent();

// PumpEvents coalesces render-thread out-of-date reports into surface rebinds.
void NoteVulkanSurfaceOutOfDate();

// ClearPresentObserver waits for an in-flight host-present callback.
bool SetPresentObserver(PresentObserver observer, void* context);
void ClearPresentObserver();

class ScopedPresentObserver final {
 public:
  ScopedPresentObserver() = default;
  ~ScopedPresentObserver();

  ScopedPresentObserver(const ScopedPresentObserver&) = delete;
  ScopedPresentObserver& operator=(const ScopedPresentObserver&) = delete;

  bool Register(PresentObserver observer, void* context);
  void Reset();

 private:
  bool registered_ = false;
};

void ShowIfHidden();

// SDL's main thread only.
void SetTitle(const char* title);

// Saves the window state and hides the window once Roblox has stopped
// presenting, so the rest of shutdown runs without a window on screen.
void HideForShutdown();

// The render thread must bind EGL before GLdispatch initializes its TLS.
bool MakeCurrentOnThread();

bool ReleaseCurrentOnThread();

void Shutdown();

bool IsInitialised();

int GetWidth();
int GetHeight();

}  // namespace window
}  // namespace mocktail

#endif  // MOCKTAIL_WINDOW_WINDOW_H_
