#include "window/window.h"

#include <SDL3/SDL.h>
#include <SDL3/SDL_video.h>
#include <SDL3/SDL_vulkan.h>
#include <dlfcn.h>
#include <pthread.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <mutex>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "mocktail/graphics/angle_probe.h"
#include "mocktail/graphics/gles_text_overlay_compositor.h"
#include "mocktail/graphics/present_mode_policy.h"
#include "mocktail/platform/display_refresh_capabilities.h"
#include "mocktail/platform/sdl_application_metadata.h"
#include "mocktail/platform/sdl_event_converter.h"
#include "mocktail/platform/sdl_window_icon.h"
#include "runtime/memory_limit.h"
#include "runtime/owned_pthread.h"
#include "window/host_surface_commit_gate.h"
#include "window/input_pump_pacer.h"
#include "window/main_thread_command_gate.h"
#include "window/nightcap_overlay_input.h"
#include "window/nightcap_stall_report.h"
#include "window/right_drag_motion_trace.h"
#include "window/roblox_fullscreen_menu_request_gate.h"
#include "window/video_driver_policy.h"
#include "window/vulkan_present_progress_gate.h"
#include "window/vulkan_surface_recovery_gate.h"
#include "window/window_fullscreen_request_gate.h"
#include "window/window_fullscreen_state_sync.h"
#include "window/window_creation_policy.h"
#include "window/window_pointer_capture_owner.h"
#include "window/window_resize_readiness_gate.h"
#include "window/window_state_store.h"
#include "window/window_text_input_owner.h"

namespace mocktail {
namespace window {
namespace {
bool AttachVrEgl();
}

// Local EGL declarations avoid conflicts with the stub headers.

using EGLDisplay = void*;
using EGLConfig = void*;
using EGLContext = void*;
using EGLSurface = void*;
using EGLBoolean = unsigned int;
using EGLint = int;
using EGLenum = unsigned int;
using EGLNativeDisplayType = void*;
using EGLNativeWindowType = void*;
using __eglMustCastFP = void (*)();

static constexpr EGLint EGL_NONE_VAL = 0x3038;
static constexpr EGLint EGL_SURFACE_TYPE_VAL = 0x3033;
static constexpr EGLint EGL_WINDOW_BIT_VAL = 0x0004;
static constexpr EGLint EGL_RENDERABLE_TYPE_VAL = 0x3040;
static constexpr EGLint EGL_OPENGL_ES2_BIT_VAL = 0x0004;
static constexpr EGLint EGL_BLUE_SIZE_VAL = 0x3022;
static constexpr EGLint EGL_GREEN_SIZE_VAL = 0x3023;
static constexpr EGLint EGL_RED_SIZE_VAL = 0x3024;
static constexpr EGLint EGL_ALPHA_SIZE_VAL = 0x3021;
static constexpr EGLint EGL_DEPTH_SIZE_VAL = 0x3025;
static constexpr EGLint EGL_STENCIL_SIZE_VAL = 0x3026;
static constexpr EGLint EGL_CONTEXT_CLIENT_VERSION_VAL = 0x3098;
static constexpr EGLint EGL_EXTENSIONS_VAL = 0x3055;
static constexpr EGLint EGL_MIN_SWAP_INTERVAL_VAL = 0x303B;
static constexpr EGLint EGL_MAX_SWAP_INTERVAL_VAL = 0x303C;
static constexpr EGLint EGL_DEBUG_MSG_CRITICAL_KHR_VAL = 0x33B9;
static constexpr EGLint EGL_DEBUG_MSG_ERROR_KHR_VAL = 0x33BA;
static constexpr EGLint EGL_DEBUG_MSG_WARN_KHR_VAL = 0x33BB;
static constexpr EGLint EGL_DEBUG_MSG_INFO_KHR_VAL = 0x33BC;
static constexpr EGLint EGL_PLATFORM_ANGLE_ANGLE_VAL = 0x3202;
static constexpr EGLint EGL_PLATFORM_ANGLE_TYPE_ANGLE_VAL = 0x3203;
static constexpr EGLint EGL_PLATFORM_ANGLE_DEVICE_TYPE_ANGLE_VAL = 0x3209;
static constexpr EGLint EGL_PLATFORM_ANGLE_DEVICE_TYPE_HARDWARE_ANGLE_VAL =
    0x320a;
static constexpr EGLint EGL_PLATFORM_ANGLE_DEBUG_LAYERS_ENABLED_ANGLE_VAL =
    0x3451;
static constexpr EGLint EGL_PLATFORM_ANGLE_TYPE_VULKAN_ANGLE_VAL = 0x3450;
static constexpr EGLint EGL_PLATFORM_ANGLE_DEVICE_TYPE_SWIFTSHADER_ANGLE_VAL =
    0x3487;
static constexpr EGLint EGL_PLATFORM_ANGLE_NATIVE_PLATFORM_TYPE_ANGLE_VAL =
    0x348F;
static constexpr EGLint EGL_PLATFORM_X11_EXT_VAL = 0x31D5;
static constexpr EGLint EGL_PLATFORM_WAYLAND_EXT_VAL = 0x31D8;
static constexpr EGLint EGL_TRUE_VAL = 1;
static constexpr EGLint EGL_FALSE_VAL = 0;
static constexpr EGLBoolean EGL_TRUE_B = 1;
static constexpr EGLBoolean EGL_FALSE_B = 0;
static constexpr EGLDisplay EGL_NO_DISPLAY = nullptr;
static constexpr EGLContext EGL_NO_CONTEXT = nullptr;
static constexpr EGLSurface EGL_NO_SURFACE = nullptr;

using PFN_eglGetDisplay = EGLDisplay (*)(EGLNativeDisplayType);
using PFN_eglInitialize = EGLBoolean (*)(EGLDisplay, EGLint*, EGLint*);
using PFN_eglBindAPI = EGLBoolean (*)(EGLenum);
using PFN_eglChooseConfig = EGLBoolean (*)(EGLDisplay, const EGLint*,
                                           EGLConfig*, EGLint, EGLint*);
using PFN_eglCreateWindowSurface = EGLSurface (*)(EGLDisplay, EGLConfig,
                                                  EGLNativeWindowType,
                                                  const EGLint*);
using PFN_eglCreatePbufferSurface = EGLSurface (*)(EGLDisplay, EGLConfig,
                                                   const EGLint*);
using PFN_eglCreateContext = EGLContext (*)(EGLDisplay, EGLConfig, EGLContext,
                                            const EGLint*);
using PFN_eglMakeCurrent = EGLBoolean (*)(EGLDisplay, EGLSurface, EGLSurface,
                                          EGLContext);
using PFN_eglSwapBuffers = EGLBoolean (*)(EGLDisplay, EGLSurface);
using PFN_eglSwapInterval = EGLBoolean (*)(EGLDisplay, EGLint);
using PFN_eglGetConfigAttrib = EGLBoolean (*)(EGLDisplay, EGLConfig, EGLint,
                                              EGLint*);
using PFN_eglGetError = EGLint (*)();
using PFN_eglDestroyContext = EGLBoolean (*)(EGLDisplay, EGLContext);
using PFN_eglDestroySurface = EGLBoolean (*)(EGLDisplay, EGLSurface);
using PFN_eglTerminate = EGLBoolean (*)(EGLDisplay);
using PFN_eglGetProcAddress = __eglMustCastFP (*)(const char*);

struct WindowState {
  SDL_Window* sdl_window = nullptr;
  EGLDisplay egl_display = nullptr;
  EGLConfig egl_config = nullptr;
  EGLSurface egl_surface = nullptr;
  EGLContext egl_context = nullptr;
  PFN_eglSwapInterval egl_swap_interval = nullptr;
  int min_swap_interval = 1;
  int max_swap_interval = 1;
  void* native_window = nullptr;
  int width = 1280;
  int height = 720;
  bool initialised = false;
  bool quit_requested = false;
  std::string quit_failure;
  // Written on the main thread. The render thread reads it to decide whether
  // to ask for the window to be shown.
  std::atomic<bool> visible{false};
  bool direct_vulkan = false;
  bool input_test_sequence_queued = false;
  bool fullscreen_readiness_requested = false;
  bool fullscreen_readiness_return_requested = false;
  bool restored_fullscreen_sync_pending = false;
  int fullscreen_readiness_present_baseline = 0;
  bool state_persistence_active = false;
  bool hidden_for_shutdown = false;
  bool state_persistence_dirty = false;
  uint64_t state_persistence_change_ticks_ns = 0;
  PersistedWindowState persisted_window;
  platform::DisplayRefreshCapabilities display_refresh;
  int resize_target_logical_width = 0;
  int resize_target_logical_height = 0;
};

static WindowState g_state;

static void QuitBecause(std::string reason) {
  if (g_state.quit_failure.empty()) {
    g_state.quit_failure = std::move(reason);
  }
  g_state.quit_requested = true;
}
static std::atomic<int> g_real_swap_count{0};
// Set by the render thread at its first frame; the main thread shows the
// window, because SDL window calls belong to the main thread.
static std::atomic<bool> g_show_window_requested{false};
static std::atomic<uint64_t> g_first_present_ticks_ns{0};
// Event-pump thread only.
static bool g_first_present_announced = false;
static std::mutex g_first_present_listener_mutex;
static FirstPresentListener g_first_present_listener = nullptr;
static void* g_first_present_listener_context = nullptr;
// Main thread only.
static void (*g_shown_listener)(void*) = nullptr;
static void* g_shown_listener_context = nullptr;
static InputPumpPacer g_input_pump_pacer;
static PresentLifecycleGate g_present_lifecycle;
static VulkanPresentProgressGate g_vulkan_present_progress_gate;
static thread_local uint64_t g_vulkan_host_present_sequence = 0;
static VulkanSurfaceRecoveryGate g_vulkan_surface_recovery_gate;
static WindowSurfaceLifecycle g_window_surface_lifecycle;
static PlatformEventObserverGate g_platform_event_observer;
static MainThreadCommandGate g_pre_text_input_pump_gate;
static WindowFullscreenRequestGate g_fullscreen_request_gate;
static RobloxFullscreenMenuRequestGate g_fullscreen_menu_request_gate;
static WindowFullscreenStateSync g_fullscreen_state_sync;
static std::unique_ptr<WindowResizeReadinessGate> g_resize_readiness_gate;
static std::unique_ptr<SdlTextInputBackend> g_text_input_backend;
static std::unique_ptr<WindowTextInputOwner> g_text_input_owner;
// Generation of the showKeyboard request still awaiting its hideKeyboard;
// 0 when Roblox wants no keyboard.
static std::atomic<uint64_t> g_text_input_requested_generation{0};
struct VirtualInput {
  std::string text;      // committed text when non-empty
  uint32_t scancode = 0; // otherwise one key press
  bool ctrl = false;     // with Ctrl held, for Ctrl+A and Ctrl+V
};
static std::mutex g_virtual_input_mutex;
static std::deque<VirtualInput> g_virtual_input;
// Set while the queue may hold input, so a pump with none takes no lock.
static std::atomic<bool> g_virtual_input_pending{false};
static std::unique_ptr<SdlPointerCaptureBackend> g_pointer_capture_backend;
// The owner is created and destroyed on the SDL thread, but the experience
// composition reaches it from its own thread. The mutex guards the pointer
// only; a caller off the SDL thread holds a strong reference for its call.
static NightcapOverlayInput g_overlay_input;
static std::mutex g_pointer_capture_owner_mutex;
static std::shared_ptr<WindowPointerCaptureOwner> g_pointer_capture_owner;
static std::unique_ptr<graphics::GlesTextOverlayCompositor> g_gles_text_overlay;
static bool g_auto_angle_retry_attempted = false;
static std::filesystem::path g_window_state_path;

// Keeps the owner alive past a concurrent Shutdown on the SDL thread.
static std::shared_ptr<WindowPointerCaptureOwner> SharedPointerCaptureOwner() {
  std::lock_guard<std::mutex> lock(g_pointer_capture_owner_mutex);
  return g_pointer_capture_owner;
}

// Drops the reference under the lock and destroys the owner outside it, so a
// concurrent caller finishing its call cannot block the lock.
static void ResetPointerCaptureOwner() {
  std::shared_ptr<WindowPointerCaptureOwner> owner;
  {
    std::lock_guard<std::mutex> lock(g_pointer_capture_owner_mutex);
    owner.swap(g_pointer_capture_owner);
  }
}

WindowStartupPresentationPlan RestoredWindowPresentationPlan() {
  if (!g_state.state_persistence_active) {
    return {};
  }
  return PlanWindowStartupPresentation(g_state.persisted_window);
}

// Floors the live window at the size a restored geometry already has to clear.
void ApplyMinimumWindowSize(SDL_Window* window) {
  if (window == nullptr) {
    return;
  }
  if (!SDL_SetWindowMinimumSize(window, kMinimumWindowWidth,
                                kMinimumWindowHeight)) {
    std::fprintf(stderr, "  [window] SDL minimum size rejected: %s\n",
                 SDL_GetError());
  }
}

void ApplyRestoredWindowMaximization(
    SDL_Window* window, const WindowStartupPresentationPlan& plan) {
  if (window == nullptr || !plan.maximize_after_constraints) {
    return;
  }
  if (!SDL_MaximizeWindow(window)) {
    std::fprintf(stderr, "  [window-state] SDL maximize restore failed: %s\n",
                 SDL_GetError());
  }
}

void ApplyWindowIcon(SDL_Window* window) {
  const Status status = platform::ApplySdlWindowIcon(window);
  if (!status.ok()) {
    std::fprintf(stderr, "  [window] SDL window icon unavailable: %s\n",
                 status.message().c_str());
  }
}

const char* GetEnvNonEmpty(const char* name) {
  if (name == nullptr) {
    return nullptr;
  }
  const char* raw = std::getenv(name);
  return raw != nullptr && raw[0] != '\0' ? raw : nullptr;
}

bool IsEnabledEnv(const char* name) {
  const char* value = GetEnvNonEmpty(name);
  return value != nullptr && std::strcmp(value, "0") != 0;
}

bool WindowTraceEnabled() {
  static const bool enabled = IsEnabledEnv("MOCKTAIL_WINDOW_TRACE") ||
                              IsEnabledEnv("MOCKTAIL_TRACE_ALL") ||
                              IsEnabledEnv("MOCKTAIL_FULL_TRACE");
  return enabled;
}

bool SdlEventTraceEnabled() {
  static const bool enabled = IsEnabledEnv("MOCKTAIL_SDL_EVENT_TRACE") ||
                              IsEnabledEnv("MOCKTAIL_TRACE_ALL") ||
                              IsEnabledEnv("MOCKTAIL_FULL_TRACE");
  return enabled;
}
bool IsDisabledEnv(const char* name) {
  const char* value = GetEnvNonEmpty(name);
  return value != nullptr &&
         (std::strcmp(value, "0") == 0 || std::strcmp(value, "false") == 0 ||
          std::strcmp(value, "FALSE") == 0);
}

bool WindowStatePersistenceSuppressed() {
  return IsEnabledEnv("MOCKTAIL_RESIZE_READINESS") ||
         IsEnabledEnv("MOCKTAIL_FULLSCREEN_READINESS") ||
         IsEnabledEnv("MOCKTAIL_INPUT_READINESS") ||
         IsEnabledEnv("MOCKTAIL_AUTO_EXIT_AFTER_PRESENT_MS");
}

bool IsWaylandVideoDriver() {
  const char* driver = SDL_GetCurrentVideoDriver();
  return driver != nullptr && std::strcmp(driver, "wayland") == 0;
}

bool SavedPositionIntersectsDisplay(const PersistedWindowState& state) {
  if (!state.has_position) {
    return false;
  }
  int display_count = 0;
  SDL_DisplayID* displays = SDL_GetDisplays(&display_count);
  if (displays == nullptr || display_count <= 0) {
    SDL_free(displays);
    return false;
  }
  const SDL_Rect saved = {state.x, state.y, state.width, state.height};
  bool visible = false;
  for (int index = 0; index < display_count && !visible; ++index) {
    SDL_Rect bounds{};
    SDL_Rect intersection{};
    visible = SDL_GetDisplayBounds(displays[index], &bounds) &&
              SDL_GetRectIntersection(&saved, &bounds, &intersection) &&
              intersection.w >= 64 && intersection.h >= 64;
  }
  SDL_free(displays);
  return visible;
}

void ApplyRestoredWindowPosition() {
  if (g_state.sdl_window == nullptr || !g_state.persisted_window.has_position ||
      IsWaylandVideoDriver()) {
    return;
  }
  if (!SavedPositionIntersectsDisplay(g_state.persisted_window)) {
    std::fprintf(stderr,
                 "  [window-state] saved position is outside active "
                 "displays; using compositor placement\n");
    return;
  }
  if (!SDL_SetWindowPosition(g_state.sdl_window, g_state.persisted_window.x,
                             g_state.persisted_window.y)) {
    std::fprintf(stderr, "  [window-state] SDL position restore failed: %s\n",
                 SDL_GetError());
  }
}

void CaptureWindowState() {
  if (!g_state.state_persistence_active || g_state.sdl_window == nullptr) {
    return;
  }
  const SDL_WindowFlags flags = SDL_GetWindowFlags(g_state.sdl_window);
  g_state.persisted_window.fullscreen = (flags & SDL_WINDOW_FULLSCREEN) != 0;
  g_state.persisted_window.maximized = (flags & SDL_WINDOW_MAXIMIZED) != 0;
  if (g_state.persisted_window.fullscreen ||
      g_state.persisted_window.maximized) {
    return;
  }
  int width = 0;
  int height = 0;
  if (SDL_GetWindowSize(g_state.sdl_window, &width, &height) && width >= 160 &&
      height >= 120) {
    g_state.persisted_window.width = width;
    g_state.persisted_window.height = height;
  }
  if (!IsWaylandVideoDriver()) {
    int x = 0;
    int y = 0;
    if (SDL_GetWindowPosition(g_state.sdl_window, &x, &y)) {
      g_state.persisted_window.x = x;
      g_state.persisted_window.y = y;
      g_state.persisted_window.has_position = true;
    }
  }
}

bool PersistWindowState() {
  if (!g_state.state_persistence_active || g_window_state_path.empty()) {
    return true;
  }
  CaptureWindowState();
  const Status status =
      StoreWindowState(g_window_state_path, g_state.persisted_window);
  if (!status.ok()) {
    std::fprintf(stderr, "  [window-state] save failed: %s\n",
                 status.message().c_str());
    return false;
  }
  g_state.state_persistence_dirty = false;
  return true;
}

void MarkWindowStateDirty(bool flush_immediately) {
  if (!g_state.state_persistence_active) {
    return;
  }
  g_state.state_persistence_dirty = true;
  g_state.state_persistence_change_ticks_ns = SDL_GetTicksNS();
  if (flush_immediately) {
    (void)PersistWindowState();
  }
}

void MaybePersistWindowState() {
  constexpr uint64_t kSaveQuietPeriodNs = 250000000ULL;
  if (!g_state.state_persistence_dirty ||
      SDL_GetTicksNS() - g_state.state_persistence_change_ticks_ns <
          kSaveQuietPeriodNs) {
    return;
  }
  (void)PersistWindowState();
}

void MaybeSynchronizeRestoredFullscreenState() {
  if (!g_state.restored_fullscreen_sync_pending || !HasPresentedFrame()) {
    return;
  }
  const bool fullscreen =
      g_state.sdl_window != nullptr &&
      (SDL_GetWindowFlags(g_state.sdl_window) & SDL_WINDOW_FULLSCREEN) != 0;
  if (g_fullscreen_state_sync.Notify(fullscreen)) {
    g_state.restored_fullscreen_sync_pending = false;
  }
}

bool StringEquals(const char* value, const char* expected) {
  return value != nullptr && expected != nullptr &&
         std::strcmp(value, expected) == 0;
}

bool ParsePositiveInt(const char* name, int fallback, int* value) {
  if (value == nullptr) {
    return false;
  }
  const char* text = GetEnvNonEmpty(name);
  if (text == nullptr) {
    *value = fallback;
    return fallback > 0;
  }
  char* end = nullptr;
  errno = 0;
  const long parsed = std::strtol(text, &end, 10);
  if (errno != 0 || end == text || *end != '\0' || parsed <= 0 ||
      parsed > 16384) {
    return false;
  }
  *value = static_cast<int>(parsed);
  return true;
}

bool IsAutoGraphicsBackend(const char* backend) {
  return backend == nullptr || StringEquals(backend, "auto");
}

bool StartsWith(const char* value, const char* prefix) {
  if (value == nullptr || prefix == nullptr) {
    return false;
  }
  return std::strncmp(value, prefix, std::strlen(prefix)) == 0;
}

bool FileExists(const char* path) {
  return path != nullptr && path[0] != '\0' && access(path, R_OK) == 0;
}

bool ShouldUseAngleBackend() {
  const char* backend = GetEnvNonEmpty("MOCKTAIL_GRAPHICS_BACKEND");
  return StartsWith(backend, "angle") ||
         GetEnvNonEmpty("MOCKTAIL_ANGLE_LIB_DIR") != nullptr;
}

bool ShouldUseNativeVulkanBackend() {
  const char* backend = GetEnvNonEmpty("MOCKTAIL_GRAPHICS_BACKEND");
  return StringEquals(backend, "vulkan") ||
         StringEquals(backend, "native-vulkan") ||
         StringEquals(backend, "direct-vulkan");
}

bool ShouldUseAngleVulkanBackend() {
  const char* backend = GetEnvNonEmpty("MOCKTAIL_GRAPHICS_BACKEND");
  return StringEquals(backend, "angle-vulkan") ||
         StringEquals(backend, "angle-swiftshader");
}

bool ShouldUseAngleSwiftShader() {
  return StringEquals(GetEnvNonEmpty("MOCKTAIL_GRAPHICS_BACKEND"),
                      "angle-swiftshader");
}

bool HasWaylandSession() {
  return GetEnvNonEmpty("WAYLAND_DISPLAY") != nullptr &&
         GetEnvNonEmpty("XDG_RUNTIME_DIR") != nullptr;
}

VideoDriverChoice ResolveConfiguredVideoDriverChoice() {
  VideoDriverPolicyInput input;
  input.has_explicit_sdl_driver =
      GetEnvNonEmpty("SDL_VIDEODRIVER") != nullptr ||
      GetEnvNonEmpty("SDL_VIDEO_DRIVER") != nullptr;
  input.force_wayland = IsEnabledEnv("MOCKTAIL_FORCE_WAYLAND");
  input.force_x11 = IsEnabledEnv("MOCKTAIL_FORCE_X11") ||
                    IsEnabledEnv("MOCKTAIL_ANGLE_FORCE_X11");
  input.prefer_wayland =
      !IsDisabledEnv("MOCKTAIL_PREFER_WAYLAND") &&
      !StringEquals(GetEnvNonEmpty("MOCKTAIL_FORCE_WAYLAND"), "0");
  input.has_wayland_session = HasWaylandSession();
  input.has_x11_display = GetEnvNonEmpty("DISPLAY") != nullptr;
  return ResolveVideoDriverChoice(input);
}

std::vector<std::string_view> AvailableSdlVideoDrivers() {
  std::vector<std::string_view> drivers;
  const int count = SDL_GetNumVideoDrivers();
  if (count > 0) {
    drivers.reserve(static_cast<std::size_t>(count));
  }
  for (int index = 0; index < count; ++index) {
    const char* driver = SDL_GetVideoDriver(index);
    if (driver != nullptr && driver[0] != '\0') {
      drivers.emplace_back(driver);
    }
  }
  return drivers;
}

bool DropUnavailableSdlVideoDriverOverride(
    const char* variable,
    const std::vector<std::string_view>& available_drivers) {
  const char* requested = std::getenv(variable);
  if (requested == nullptr || requested[0] == '\0' ||
      HasAvailableVideoDriverCandidate(requested, available_drivers)) {
    return false;
  }
  if (unsetenv(variable) != 0) {
    std::fprintf(stderr,
                 "  [window] cannot clear unavailable %s override: %s\n",
                 variable, std::strerror(errno));
    return false;
  }
  std::fprintf(stderr,
               "  [window] ignoring unavailable %s override; using SDL "
               "automatic video-driver detection\n",
               variable);
  return true;
}

void SanitizeSdlVideoDriverOverrides() {
  const std::vector<std::string_view> available_drivers =
      AvailableSdlVideoDrivers();
  if (available_drivers.empty()) {
    return;
  }
  (void)DropUnavailableSdlVideoDriverOverride("SDL_VIDEODRIVER",
                                              available_drivers);
  if (DropUnavailableSdlVideoDriverOverride("SDL_VIDEO_DRIVER",
                                            available_drivers)) {
    SDL_ResetHint(SDL_HINT_VIDEO_DRIVER);
  }
}

bool ShouldShowWindowImmediately() {
  if (IsEnabledEnv("MOCKTAIL_HIDE_WINDOW_UNTIL_FIRST_SWAP")) {
    return false;
  }
  return IsEnabledEnv("MOCKTAIL_DEBUG_SHOW_WINDOW_BEFORE_FRAME");
}

// The updater's test launches draw to a window that is never shown.
bool KeepWindowHidden() { return IsEnabledEnv("NIGHTCAP_HIDDEN_WINDOW"); }

struct GraphicsLibraries {
  std::string egl_path;
  std::string gles_path;
};

GraphicsLibraries FindInstalledAngleLibraries() {
  const char* runtime_directory =
      GetEnvNonEmpty("MOCKTAIL_RUNTIME_LIBRARY_DIR");
  const std::string bundled_directory =
      runtime_directory != nullptr
          ? (std::filesystem::path(runtime_directory) / "angle").string()
          : std::string();
  const char* kAngleDirs[] = {
      bundled_directory.empty() ? nullptr : bundled_directory.c_str(),
      "/usr/lib64/chromium",
      "/usr/lib64/chromium-browser",
      "/usr/lib/chromium",
      "/usr/lib/chromium-browser",
      "/usr/lib64/electron43",
      "/usr/lib/electron43",
      "/usr/lib/electron42",
      "/usr/lib/electron41",
      "/usr/lib/electron40",
      "/usr/lib/electron39",
      "/usr/lib/cef",
      "/opt/google/chrome",
      "/opt/google/chrome-beta",
      "/opt/google/chrome-unstable",
  };
  for (const char* dir : kAngleDirs) {
    if (dir == nullptr) {
      continue;
    }
    const std::filesystem::path directory(dir);
    GraphicsLibraries libraries{(directory / "libEGL.so").string(),
                                (directory / "libGLESv2.so").string()};
    if (FileExists(libraries.egl_path.c_str()) &&
        FileExists(libraries.gles_path.c_str()) &&
        graphics::InspectAngleLibraries(
            {libraries.egl_path, libraries.gles_path})
            .ok()) {
      return libraries;
    }
  }
  return {};
}

GraphicsLibraries ResolveGraphicsLibraries() {
  const char* egl_path = GetEnvNonEmpty("MOCKTAIL_EGL_LIBRARY");
  const char* gles_path = GetEnvNonEmpty("MOCKTAIL_GLES_LIBRARY");
  GraphicsLibraries libraries{egl_path != nullptr ? egl_path : "",
                              gles_path != nullptr ? gles_path : ""};
  std::filesystem::path directory;
  const char* angle_dir = GetEnvNonEmpty("MOCKTAIL_ANGLE_LIB_DIR");
  if (angle_dir != nullptr) {
    directory = angle_dir;
  } else if (ShouldUseAngleBackend()) {
    if (libraries.egl_path.empty() && libraries.gles_path.empty()) {
      return FindInstalledAngleLibraries();
    }
    directory =
        std::filesystem::path(libraries.egl_path.empty() ? libraries.gles_path
                                                         : libraries.egl_path)
            .parent_path();
  } else {
    return libraries;
  }
  if (libraries.egl_path.empty()) {
    libraries.egl_path = (directory / "libEGL.so").string();
  }
  if (libraries.gles_path.empty()) {
    libraries.gles_path = (directory / "libGLESv2.so").string();
  }
  return libraries;
}

bool HasInstalledAnglePair() {
  return !FindInstalledAngleLibraries().egl_path.empty();
}

SDL_EGLAttrib* SDLCALL AnglePlatformAttributes(void* /*userdata*/) {
  SDL_EGLAttrib* attrs =
      static_cast<SDL_EGLAttrib*>(SDL_malloc(sizeof(SDL_EGLAttrib) * 9));
  if (attrs == nullptr) {
    return nullptr;
  }
  int i = 0;
  attrs[i++] = EGL_PLATFORM_ANGLE_TYPE_ANGLE_VAL;
  attrs[i++] = EGL_PLATFORM_ANGLE_TYPE_VULKAN_ANGLE_VAL;
  attrs[i++] = EGL_PLATFORM_ANGLE_DEVICE_TYPE_ANGLE_VAL;
  attrs[i++] = ShouldUseAngleSwiftShader()
                   ? EGL_PLATFORM_ANGLE_DEVICE_TYPE_SWIFTSHADER_ANGLE_VAL
                   : EGL_PLATFORM_ANGLE_DEVICE_TYPE_HARDWARE_ANGLE_VAL;
  const char* video_driver = SDL_GetCurrentVideoDriver();
  if (StringEquals(video_driver, "x11") || StringEquals(video_driver, "wayland")) {
    attrs[i++] = EGL_PLATFORM_ANGLE_NATIVE_PLATFORM_TYPE_ANGLE_VAL;
    attrs[i++] = StringEquals(video_driver, "x11")
                     ? EGL_PLATFORM_X11_EXT_VAL
                     : EGL_PLATFORM_WAYLAND_EXT_VAL;
  }
  if (IsEnabledEnv("MOCKTAIL_ANGLE_DEBUG_LAYERS")) {
    attrs[i++] = EGL_PLATFORM_ANGLE_DEBUG_LAYERS_ENABLED_ANGLE_VAL;
    attrs[i++] = EGL_TRUE_VAL;
  }
  attrs[i++] = EGL_NONE_VAL;
  return attrs;
}

bool ConfigureGraphicsBackendBeforeSDL() {
  SanitizeSdlVideoDriverOverrides();

  SDL_SetHint(SDL_HINT_VIDEO_FORCE_EGL, "1");

  if (ShouldUseAngleVulkanBackend() || ShouldUseNativeVulkanBackend()) {
    setenv("DISABLE_LAYER_MESA_ANTI_LAG", "1", 0);
  }
  if (ShouldUseAngleVulkanBackend()) {
    // Mesa's implicit device selector can crash in the Android Vulkan path;
    // its supported opt-out is NODEVICE_SELECT=1.
    setenv("NODEVICE_SELECT", "1", 0);
  }

  const VideoDriverChoice video_driver_choice =
      ResolveConfiguredVideoDriverChoice();
  const char* video_driver = VideoDriverChoiceName(video_driver_choice);
  if (video_driver != nullptr) {
    // Preserve any non-empty user override.
    setenv("SDL_VIDEODRIVER", video_driver, 1);
    SDL_SetHint(SDL_HINT_VIDEO_DRIVER, video_driver);
  }

  const GraphicsLibraries libraries = ResolveGraphicsLibraries();
  const char* egl_library =
      libraries.egl_path.empty() ? nullptr : libraries.egl_path.c_str();
  const char* gles_library =
      libraries.gles_path.empty() ? nullptr : libraries.gles_path.c_str();

  if (ShouldUseAngleBackend() && !ShouldUseNativeVulkanBackend() &&
      (!FileExists(egl_library) || !FileExists(gles_library))) {
    const char* directory = GetEnvNonEmpty("MOCKTAIL_ANGLE_LIB_DIR");
    SDL_SetError(
        "ANGLE requires compatible libEGL.so and libGLESv2.so; "
        "directory=%s egl=%s gles=%s",
        directory != nullptr ? directory : "(automatic)",
        egl_library != nullptr ? egl_library : "(missing)",
        gles_library != nullptr ? gles_library : "(missing)");
    fprintf(stderr, "  [window] %s\n", SDL_GetError());
    return false;
  }

  if (ShouldUseAngleVulkanBackend()) {
    const Status status =
        graphics::InspectAngleLibraries({egl_library, gles_library});
    if (!status.ok()) {
      SDL_SetError("ANGLE unavailable: %s", status.message().c_str());
      fprintf(stderr, "  [window] %s\n", SDL_GetError());
      return false;
    }
  }

  if (egl_library != nullptr) {
    setenv("MOCKTAIL_EGL_LIBRARY", egl_library, 0);
    SDL_SetHintWithPriority(SDL_HINT_EGL_LIBRARY, egl_library,
                            ShouldUseAngleBackend() ? SDL_HINT_OVERRIDE
                                                    : SDL_HINT_NORMAL);
  }
  if (gles_library != nullptr) {
    setenv("MOCKTAIL_GLES_LIBRARY", gles_library, 0);
    const auto priority = ShouldUseAngleBackend() ? SDL_HINT_OVERRIDE
                                                 : SDL_HINT_NORMAL;
    SDL_SetHintWithPriority(SDL_HINT_OPENGL_LIBRARY, gles_library, priority);
    SDL_SetHintWithPriority(SDL_HINT_OPENGL_ES_DRIVER, "1", priority);
  }

  if (ShouldUseAngleVulkanBackend()) {
    setenv("ANGLE_DEFAULT_PLATFORM", "vulkan", 0);
  }

  if (ShouldUseAngleBackend() || egl_library != nullptr ||
      gles_library != nullptr || WindowTraceEnabled()) {
    const char* requested_video_driver = GetEnvNonEmpty("SDL_VIDEO_DRIVER");
    if (requested_video_driver == nullptr) {
      requested_video_driver = GetEnvNonEmpty("SDL_VIDEODRIVER");
    }
    fprintf(stderr, "  [window] graphics backend=%s video=%s egl=%s gles=%s\n",
            GetEnvNonEmpty("MOCKTAIL_GRAPHICS_BACKEND")
                ? GetEnvNonEmpty("MOCKTAIL_GRAPHICS_BACKEND")
                : "system",
            requested_video_driver ? requested_video_driver : "(SDL default)",
            egl_library ? egl_library : "(system)",
            gles_library ? gles_library : "(system)");
  }
  return true;
}

void LogEglError(EGLenum error, const char* command, EGLint /*message_type*/,
                 void* /*thread_label*/, void* /*object_label*/,
                 const char* message) {
  fprintf(stderr, "  [window][EGL] %s: error=0x%04x %s\n",
          command != nullptr ? command : "(unknown call)", error,
          message != nullptr ? message : "(no details)");
}

void EnableEglErrorLogging() {
  using QueryString = const char* (*)(EGLDisplay, EGLint);
  using DebugCallback = void (*)(EGLenum, const char*, EGLint, void*, void*,
                                 const char*);
  using DebugMessageControl = EGLint (*)(DebugCallback, const SDL_EGLAttrib*);
  const auto query_string = reinterpret_cast<QueryString>(
      SDL_EGL_GetProcAddress("eglQueryString"));
  if (query_string == nullptr) {
    return;
  }
  const char* extensions = query_string(EGL_NO_DISPLAY, EGL_EXTENSIONS_VAL);
  const std::string extension_list =
      std::string(" ") + (extensions != nullptr ? extensions : "") + " ";
  if (extension_list.find(" EGL_KHR_debug ") == std::string::npos) {
    return;
  }
  const auto debug_message_control = reinterpret_cast<DebugMessageControl>(
      SDL_EGL_GetProcAddress("eglDebugMessageControlKHR"));
  if (debug_message_control != nullptr) {
    const SDL_EGLAttrib attributes[] = {
        EGL_DEBUG_MSG_CRITICAL_KHR_VAL, EGL_TRUE_VAL,
        EGL_DEBUG_MSG_ERROR_KHR_VAL, EGL_TRUE_VAL,
        EGL_DEBUG_MSG_WARN_KHR_VAL, EGL_FALSE_VAL,
        EGL_DEBUG_MSG_INFO_KHR_VAL, EGL_FALSE_VAL, EGL_NONE_VAL};
    debug_message_control(LogEglError, attributes);
  }
}

bool ConfigureGraphicsBackendAfterSDLInit() {
  if (ShouldUseAngleVulkanBackend()) {
    if (!SDL_GL_SetAttribute(SDL_GL_EGL_PLATFORM, EGL_PLATFORM_ANGLE_ANGLE_VAL)) {
      fprintf(stderr, "  [window] cannot select ANGLE EGL platform: %s\n",
              SDL_GetError());
      return false;
    }
    SDL_EGL_SetAttributeCallbacks(AnglePlatformAttributes, nullptr, nullptr,
                                  nullptr);
    fprintf(stderr,
            "  [window] ANGLE Vulkan EGL platform attributes enabled "
            "(video=%s)\n", SDL_GetCurrentVideoDriver());
  }

  const char* gles_library = GetEnvNonEmpty("MOCKTAIL_GLES_LIBRARY");
  if (gles_library != nullptr) {
    if (!SDL_GL_LoadLibrary(gles_library)) {
      fprintf(stderr, "  [window] SDL_GL_LoadLibrary(%s) failed: %s\n",
              gles_library, SDL_GetError());
      return false;
    }
    if (WindowTraceEnabled() || ShouldUseAngleBackend()) {
      fprintf(stderr, "  [window] SDL_GL_LoadLibrary(%s) succeeded\n",
              gles_library);
    }
    if (WindowTraceEnabled() || IsEnabledEnv("MOCKTAIL_EGL_TRACE")) {
      EnableEglErrorLogging();
    }
  }

  return true;
}

void MarkWindowVisible() {
  g_state.visible = true;
  if (g_shown_listener != nullptr) {
    g_shown_listener(g_shown_listener_context);
  }
}

void ShowWindowAccordingToStartupMode() {
  if (ShouldShowWindowImmediately()) {
    SDL_ShowWindow(g_state.sdl_window);
    SDL_RaiseWindow(g_state.sdl_window);
    MarkWindowVisible();
  } else {
    fprintf(stderr, "  [window] hidden until first Roblox frame\n");
  }
}

void* QueryNativeWindowHandle() {
  SDL_PropertiesID props = SDL_GetWindowProperties(g_state.sdl_window);
  unsigned long xid = static_cast<unsigned long>(
      SDL_GetNumberProperty(props, SDL_PROP_WINDOW_X11_WINDOW_NUMBER, 0));
  if (xid != 0) {
    return reinterpret_cast<void*>(xid);
  }

  void* wl_egl_win = SDL_GetPointerProperty(
      props, SDL_PROP_WINDOW_WAYLAND_EGL_WINDOW_POINTER, nullptr);
  if (wl_egl_win != nullptr) {
    return wl_egl_win;
  }

  // Direct Vulkan uses SDL_Window as its stable native identity.
  return g_state.direct_vulkan ? g_state.sdl_window : nullptr;
}

float QueryWindowDpiScale() {
  if (g_state.sdl_window == nullptr) {
    return 1.0f;
  }
  const float scale = SDL_GetWindowDisplayScale(g_state.sdl_window);
  return scale > 0.0f ? scale : 1.0f;
}

void ResolveNativeWindowHandle() {
  g_state.native_window = QueryNativeWindowHandle();
  if (g_state.native_window == nullptr) {
    fprintf(stderr, "  [window] WARNING: no X11 XID or Wayland window found\n");
    return;
  }
  fprintf(stderr, "  [window] native window=%p\n", g_state.native_window);
}

bool ActivateWindowEventLifecycles() {
  g_state.display_refresh =
      platform::QuerySdlDisplayRefreshCapabilities(g_state.sdl_window);
  if (g_state.display_refresh.valid()) {
    fprintf(stderr, "  [window] display refresh current=%.3f Hz modes=%zu\n",
            g_state.display_refresh.current_hz,
            g_state.display_refresh.supported_hz.size());
  } else {
    fprintf(stderr, "  [window] display refresh unavailable\n");
  }
  int pixel_width = 0;
  int pixel_height = 0;
  SDL_GetWindowSizeInPixels(g_state.sdl_window, &pixel_width, &pixel_height);
  if (pixel_width <= 0 || pixel_height <= 0 ||
      g_state.native_window == nullptr) {
    fprintf(stderr,
            "  [window] cannot activate typed surface lifecycle "
            "(native=%p pixels=%dx%d)\n",
            g_state.native_window, pixel_width, pixel_height);
    return false;
  }
  const Status surface_status = g_window_surface_lifecycle.Activate(
      reinterpret_cast<uintptr_t>(g_state.native_window),
      static_cast<uint32_t>(pixel_width), static_cast<uint32_t>(pixel_height),
      QueryWindowDpiScale());
  if (!surface_status.ok()) {
    fprintf(stderr, "  [window] typed surface lifecycle failed: %s\n",
            surface_status.message().c_str());
    return false;
  }
  if (!g_platform_event_observer.Activate()) {
    fprintf(stderr, "  [window] platform event observer is already active\n");
    g_window_surface_lifecycle.Deactivate();
    return false;
  }
  WindowResizeReadinessConfig resize_config;
  resize_config.enabled =
      StringEquals(GetEnvNonEmpty("MOCKTAIL_RESIZE_READINESS"), "1");
  if (resize_config.enabled) {
    g_resize_readiness_gate = std::make_unique<WindowResizeReadinessGate>();
    int logical_width = 0;
    int logical_height = 0;
    if (!SDL_GetWindowSize(g_state.sdl_window, &logical_width,
                           &logical_height) ||
        logical_width <= 0 || logical_height <= 0) {
      fprintf(stderr,
              "  [resize] cannot determine initial SDL logical extent\n");
      g_platform_event_observer.Deactivate();
      g_window_surface_lifecycle.Deactivate();
      g_resize_readiness_gate.reset();
      return false;
    }
    const int fallback_width =
        logical_width >= 960 ? logical_width - 160 : logical_width + 160;
    const int fallback_height =
        logical_height >= 630 ? logical_height - 90 : logical_height + 90;
    int target_logical_width = 0;
    int target_logical_height = 0;
    if (!ParsePositiveInt("MOCKTAIL_RESIZE_WIDTH", fallback_width,
                          &target_logical_width) ||
        !ParsePositiveInt("MOCKTAIL_RESIZE_HEIGHT", fallback_height,
                          &target_logical_height)) {
      fprintf(
          stderr,
          "  [resize] invalid logical target; dimensions must be 1..16384\n");
      g_platform_event_observer.Deactivate();
      g_window_surface_lifecycle.Deactivate();
      g_resize_readiness_gate.reset();
      return false;
    }
    const uint64_t target_pixel_width =
        (static_cast<uint64_t>(target_logical_width) * pixel_width +
         static_cast<uint64_t>(logical_width) / 2) /
        static_cast<uint64_t>(logical_width);
    const uint64_t target_pixel_height =
        (static_cast<uint64_t>(target_logical_height) * pixel_height +
         static_cast<uint64_t>(logical_height) / 2) /
        static_cast<uint64_t>(logical_height);
    if (target_pixel_width > UINT32_MAX || target_pixel_height > UINT32_MAX) {
      fprintf(stderr, "  [resize] scaled target exceeds surface limits\n");
      g_platform_event_observer.Deactivate();
      g_window_surface_lifecycle.Deactivate();
      g_resize_readiness_gate.reset();
      return false;
    }
    resize_config.target_width = static_cast<uint32_t>(target_pixel_width);
    resize_config.target_height = static_cast<uint32_t>(target_pixel_height);
    const Status resize_status = g_resize_readiness_gate->Activate(
        resize_config, g_window_surface_lifecycle.Snapshot());
    if (!resize_status.ok()) {
      fprintf(stderr, "  [resize] readiness activation failed: %s\n",
              resize_status.message().c_str());
      g_platform_event_observer.Deactivate();
      g_window_surface_lifecycle.Deactivate();
      g_resize_readiness_gate.reset();
      return false;
    }
    fprintf(
        stderr,
        "  [resize] armed real compositor resize logical=%dx%d pixels=%ux%u\n",
        target_logical_width, target_logical_height, resize_config.target_width,
        resize_config.target_height);
    g_state.resize_target_logical_width = target_logical_width;
    g_state.resize_target_logical_height = target_logical_height;
  }
  g_state.width = pixel_width;
  g_state.height = pixel_height;
  g_pre_text_input_pump_gate.Activate();
  g_text_input_backend =
      std::make_unique<SdlTextInputBackend>(g_state.sdl_window);
  g_text_input_owner =
      std::make_unique<WindowTextInputOwner>(g_text_input_backend.get());
  g_pointer_capture_backend =
      std::make_unique<SdlPointerCaptureBackend>(g_state.sdl_window);
  {
    std::lock_guard<std::mutex> lock(g_pointer_capture_owner_mutex);
    g_pointer_capture_owner = std::make_shared<WindowPointerCaptureOwner>(
        g_pointer_capture_backend.get(),
        [] {
          return static_cast<std::uint64_t>(
              g_real_swap_count.load(std::memory_order_relaxed));
        },
        // SDL's clock, so releases compare with event timestamps.
        [] { return static_cast<std::uint64_t>(SDL_GetTicks()); });
    // main() exports the resolved VR state before the window exists.
    const char* vr = GetEnvNonEmpty("MOCKTAIL_VR_ENABLED");
    g_pointer_capture_owner->SetVrActive(StringEquals(vr, "1"));
  }
  fprintf(stderr,
          "  [input] SDL event pump target=%llu Hz raw-motion, no smoothing\n",
          static_cast<unsigned long long>(kProductionInputPumpHz));
  return true;
}

bool CreateSoftwareWaitingWindow(int width, int height, const char* title) {
  if (!StringEquals(GetEnvNonEmpty("MOCKTAIL_ENABLE_TEST_GRAPHICS_STUBS"),
                    "1")) {
    fprintf(stderr,
            "  [window] real EGL window setup failed; software waiting "
            "window is test-only and production is fail-closed\n");
    SDL_Quit();
    return false;
  }
  fprintf(stderr,
          "  [window] TEST-ONLY graphics stubs explicitly enabled; creating "
          "a non-rendering waiting window\n");
  const WindowStartupPresentationPlan presentation =
      RestoredWindowPresentationPlan();
  SDL_WindowFlags window_flags = ApplyHighPixelDensityWindowFlag(
      SDL_WINDOW_RESIZABLE, IsEnabledEnv("MOCKTAIL_WIN_HIGH_DPI"));
  if (presentation.fullscreen_at_creation) {
    window_flags |= SDL_WINDOW_FULLSCREEN;
  }
  if (!ShouldShowWindowImmediately()) {
    window_flags |= SDL_WINDOW_HIDDEN;
  }

  g_state.sdl_window = SDL_CreateWindow(title ? title : "Mocktail — Roblox",
                                        width, height, window_flags);
  if (g_state.sdl_window == nullptr) {
    fprintf(stderr, "  [window] SDL fallback window failed: %s\n",
            SDL_GetError());
    return false;
  }
  ApplyWindowIcon(g_state.sdl_window);
  ApplyMinimumWindowSize(g_state.sdl_window);
  ApplyRestoredWindowPosition();
  ApplyRestoredWindowMaximization(g_state.sdl_window, presentation);

  fprintf(stderr, "  [window] software SDL waiting window created (%dx%d)\n",
          width, height);
  ResolveNativeWindowHandle();
  fprintf(stderr,
          "  [window] software fallback waiting hidden; no Roblox frame "
          "presented yet\n");
  g_state.initialised = true;
  fprintf(stderr,
          "  [window] window initialisation complete (software fallback; "
          "EGL handles unavailable)\n");
  return true;
}

bool RetryWithAutoAngleFallback(int width, int height, const char* title,
                                const char* failed_step) {
  const bool disable_auto =
      IsEnabledEnv("MOCKTAIL_DISABLE_AUTO_ANGLE_FALLBACK");
  const char* backend = GetEnvNonEmpty("MOCKTAIL_GRAPHICS_BACKEND");
  const bool explicit_backend = backend != nullptr &&
                                !StringEquals(backend, "system") &&
                                !IsAutoGraphicsBackend(backend);
  const bool has_angle_pair = HasInstalledAnglePair();
  if (g_auto_angle_retry_attempted || disable_auto || explicit_backend ||
      !has_angle_pair) {
    if (WindowTraceEnabled()) {
      fprintf(stderr,
              "  [window] auto ANGLE fallback skipped "
              "(attempted=%d disable=%d explicit_backend=%d has_angle=%d)\n",
              g_auto_angle_retry_attempted ? 1 : 0, disable_auto ? 1 : 0,
              explicit_backend ? 1 : 0, has_angle_pair ? 1 : 0);
    }
    return false;
  }
  g_auto_angle_retry_attempted = true;
  fprintf(stderr, "  [window] %s failed; retrying with ANGLE Vulkan backend\n",
          failed_step ? failed_step : "EGL window setup");
  SDL_Quit();
  setenv("MOCKTAIL_GRAPHICS_BACKEND", "angle-vulkan", 1);
  return Init(width, height, title);
}

Status ConfigureWindowStatePersistence(const std::filesystem::path& path) {
  if (g_state.initialised) {
    return Status::Error(
        StatusCode::kFailedPrecondition,
        "window state persistence must be configured before Init");
  }
  if (!path.is_absolute()) {
    return Status::Error(StatusCode::kInvalidArgument,
                         "window state path must be absolute");
  }
  g_window_state_path = path.lexically_normal();
  return Status::Ok();
}

bool Init(int width, int height, const char* title) {
  if (g_state.initialised) {
    return true;
  }
  const int requested_width = width;
  const int requested_height = height;

  const Status metadata_status = platform::ConfigureSdlApplicationMetadata();
  if (!metadata_status.ok()) {
    std::fprintf(stderr, "  [window] SDL application metadata failed: %s\n",
                 metadata_status.message().c_str());
    return false;
  }

  // The Vulkan overlay renders preedit text; the platform IME owns candidates.
  SDL_SetHint(SDL_HINT_IME_IMPLEMENTED_UI, "composition");

  g_state.state_persistence_active =
      !g_window_state_path.empty() && !WindowStatePersistenceSuppressed();
  g_state.state_persistence_dirty = false;
  g_state.state_persistence_change_ticks_ns = 0;
  g_state.persisted_window = {};
  g_state.persisted_window.width = width;
  g_state.persisted_window.height = height;
  g_state.persisted_window.configured_width = requested_width;
  g_state.persisted_window.configured_height = requested_height;
  g_state.persisted_window.has_configured_size = true;
  g_state.restored_fullscreen_sync_pending = false;
  if (g_state.state_persistence_active) {
    const WindowStateLoadResult restored = LoadWindowState(g_window_state_path);
    if (!restored) {
      std::fprintf(stderr, "  [window-state] restore ignored: %s\n",
                   restored.status.message().c_str());
    } else if (restored.found) {
      g_state.persisted_window = restored.state;
      g_state.persisted_window.configured_width = requested_width;
      g_state.persisted_window.configured_height = requested_height;
      g_state.persisted_window.has_configured_size = true;
      if (RestoredSizeApplies(restored.state, requested_width,
                              requested_height)) {
        width = restored.state.width;
        height = restored.state.height;
        std::fprintf(stderr,
                     "  [window-state] restored logical=%dx%d fullscreen=%d "
                     "maximized=%d position=%s\n",
                     width, height, restored.state.fullscreen ? 1 : 0,
                     restored.state.maximized ? 1 : 0,
                     restored.state.has_position ? "saved" : "compositor");
      } else {
        g_state.persisted_window.width = width;
        g_state.persisted_window.height = height;
        std::fprintf(stderr,
                     "  [window-state] configured logical=%dx%d replaces "
                     "saved=%dx%d fullscreen=%d maximized=%d position=%s\n",
                     width, height, restored.state.width,
                     restored.state.height,
                     restored.state.fullscreen ? 1 : 0,
                     restored.state.maximized ? 1 : 0,
                     restored.state.has_position ? "saved" : "compositor");
      }
      g_state.restored_fullscreen_sync_pending = true;
    }
  }
  g_state.width = width;
  g_state.height = height;
  g_state.input_test_sequence_queued = false;
  g_state.fullscreen_readiness_requested = false;
  g_state.fullscreen_readiness_return_requested = false;
  g_state.fullscreen_readiness_present_baseline = 0;
  g_fullscreen_request_gate.Reset();
  g_fullscreen_menu_request_gate.Reset();
  g_real_swap_count.store(0, std::memory_order_relaxed);

  if (!ConfigureGraphicsBackendBeforeSDL()) {
    return false;
  }

  if (ShouldUseNativeVulkanBackend()) {
    if (!SDL_Init(SDL_INIT_VIDEO)) {
      fprintf(stderr, "  [window] SDL_Init failed: %s\n", SDL_GetError());
      return false;
    }
    const WindowStartupPresentationPlan presentation =
        RestoredWindowPresentationPlan();
    SDL_WindowFlags window_flags = ApplyHighPixelDensityWindowFlag(
        SDL_WINDOW_VULKAN | SDL_WINDOW_RESIZABLE,
        IsEnabledEnv("MOCKTAIL_WIN_HIGH_DPI"));
    if (presentation.fullscreen_at_creation) {
      window_flags |= SDL_WINDOW_FULLSCREEN;
    }
    if (!ShouldShowWindowImmediately()) {
      window_flags |= SDL_WINDOW_HIDDEN;
    }
    g_state.sdl_window = SDL_CreateWindow(title ? title : "Mocktail — Roblox",
                                          width, height, window_flags);
    if (g_state.sdl_window == nullptr) {
      fprintf(stderr, "  [window] SDL Vulkan window failed: %s\n",
              SDL_GetError());
      SDL_Quit();
      return false;
    }
    ApplyWindowIcon(g_state.sdl_window);
    ApplyMinimumWindowSize(g_state.sdl_window);
    ApplyRestoredWindowPosition();
    ApplyRestoredWindowMaximization(g_state.sdl_window, presentation);
    g_state.direct_vulkan = true;
    g_state.initialised = true;
    ResolveNativeWindowHandle();
    // Direct Vulkan needs a non-null opaque Android handle even without an
    // EGL-specific Wayland handle.
    if (g_state.native_window == nullptr) {
      g_state.native_window = g_state.sdl_window;
    }
    // Wayland reports undefined currentExtent until the window is mapped and
    // receives its initial configure. X11 has no equivalent requirement, and
    // SDL_SyncWindow can time out there while waiting for an unrelated WM
    // state request (notably restored maximization) even though the native
    // window is already valid for Vulkan WSI.
    const auto destroy_window = [] {
      SDL_DestroyWindow(g_state.sdl_window);
      g_state.sdl_window = nullptr;
      SDL_Quit();
      g_state.native_window = nullptr;
      g_state.direct_vulkan = false;
      g_state.initialised = false;
      return false;
    };
    if (KeepWindowHidden()) {
      fprintf(stderr, "  [window] kept hidden\n");
    } else if (!SDL_ShowWindow(g_state.sdl_window)) {
      fprintf(stderr, "  [window] SDL_ShowWindow failed: %s\n", SDL_GetError());
      return destroy_window();
    }
    const char* active_video_driver = SDL_GetCurrentVideoDriver();
    if (!KeepWindowHidden() &&
        DirectVulkanWindowRequiresInitialSync(
            active_video_driver != nullptr ? active_video_driver : "")) {
      // A busy compositor or a workspace rule (Sway, Hyprland) can delay the
      // first configure past one sync; a late configure still reaches the
      // surface lifecycle, so keep going rather than abort the launch.
      constexpr int kInitialSyncAttempts = 3;
      bool synced = false;
      for (int attempt = 0; attempt < kInitialSyncAttempts && !synced;
           ++attempt) {
        synced = SDL_SyncWindow(g_state.sdl_window);
        if (!synced) {
          SDL_PumpEvents();
        }
      }
      if (!synced) {
        fprintf(stderr,
                "  [window] SDL_SyncWindow timed out %d times waiting for the "
                "initial Wayland configure; continuing\n",
                kInitialSyncAttempts);
      }
    }
    int pixel_width = 0;
    int pixel_height = 0;
    SDL_GetWindowSizeInPixels(g_state.sdl_window, &pixel_width, &pixel_height);
    MarkWindowVisible();
    fprintf(stderr,
            "  [window] direct Vulkan window %s for WSI configure "
            "(%dx%d pixels)\n",
            KeepWindowHidden() ? "left unmapped" : "mapped", pixel_width,
            pixel_height);
    fprintf(stderr, "  [window] SDL3 direct Vulkan window created (%dx%d)\n",
            width, height);
    if (!g_present_lifecycle.Activate()) {
      fprintf(stderr, "  [window] host present lifecycle is already active\n");
      g_present_lifecycle.Deactivate();
      return destroy_window();
    }
    if (!g_vulkan_surface_recovery_gate.Activate()) {
      fprintf(stderr,
              "  [window] direct Vulkan surface recovery is already active\n");
      g_vulkan_surface_recovery_gate.Deactivate();
      g_present_lifecycle.Deactivate();
      return destroy_window();
    }
    if (!g_vulkan_present_progress_gate.Activate()) {
      fprintf(stderr,
              "  [window] Vulkan present progress gate is already active\n");
      g_vulkan_present_progress_gate.Deactivate();
      g_vulkan_surface_recovery_gate.Deactivate();
      g_present_lifecycle.Deactivate();
      return destroy_window();
    }
    if (!ActivateWindowEventLifecycles()) {
      g_vulkan_present_progress_gate.Deactivate();
      g_vulkan_surface_recovery_gate.Deactivate();
      g_present_lifecycle.Deactivate();
      return destroy_window();
    }
    return true;
  }

  if (WindowTraceEnabled()) {
    fprintf(stderr, "  [window] Init requested width=%d height=%d title=%s\n",
            width, height, title ? title : "(null)");
  }

  if (!SDL_Init(SDL_INIT_VIDEO)) {
    fprintf(stderr, "  [window] SDL_Init failed: %s\n", SDL_GetError());
    return false;
  }
  if (WindowTraceEnabled()) {
    fprintf(stderr, "  [window] SDL_Init(SDL_INIT_VIDEO) succeeded (video=%s)\n",
            SDL_GetCurrentVideoDriver());
  }

  // SDL may recheck this hint during context creation.
  SDL_SetHint(SDL_HINT_VIDEO_FORCE_EGL, "1");

  SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_ES);
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 0);
  SDL_GL_SetAttribute(SDL_GL_RED_SIZE, 8);
  SDL_GL_SetAttribute(SDL_GL_GREEN_SIZE, 8);
  SDL_GL_SetAttribute(SDL_GL_BLUE_SIZE, 8);
  SDL_GL_SetAttribute(SDL_GL_ALPHA_SIZE, 8);
  SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 24);
  SDL_GL_SetAttribute(SDL_GL_STENCIL_SIZE, 8);
  SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);

  if (!ConfigureGraphicsBackendAfterSDLInit()) {
    SDL_Quit();
    return false;
  }

  const WindowStartupPresentationPlan presentation =
      RestoredWindowPresentationPlan();
  SDL_WindowFlags window_flags = ApplyHighPixelDensityWindowFlag(
      SDL_WINDOW_OPENGL | SDL_WINDOW_RESIZABLE,
      IsEnabledEnv("MOCKTAIL_WIN_HIGH_DPI"));
  if (presentation.fullscreen_at_creation) {
    window_flags |= SDL_WINDOW_FULLSCREEN;
  }
  if (!ShouldShowWindowImmediately()) {
    window_flags |= SDL_WINDOW_HIDDEN;
  }

  // Called with no window or context left.
  const auto fall_back = [&](const char* failed_step) {
    if (RetryWithAutoAngleFallback(requested_width, requested_height, title,
                                   failed_step)) {
      return true;
    }
    if (IsDisabledEnv("MOCKTAIL_SOFTWARE_WINDOW_FALLBACK")) {
      SDL_Quit();
      return false;
    }
    return CreateSoftwareWaitingWindow(width, height, title);
  };

  g_state.sdl_window = SDL_CreateWindow(title ? title : "Mocktail — Roblox",
                                        width, height, window_flags);
  if (!g_state.sdl_window) {
    fprintf(stderr, "  [window] SDL_CreateWindow failed: %s\n", SDL_GetError());
    return fall_back("SDL_CreateWindow");
  }
  ApplyWindowIcon(g_state.sdl_window);
  ApplyMinimumWindowSize(g_state.sdl_window);
  ApplyRestoredWindowPosition();
  ApplyRestoredWindowMaximization(g_state.sdl_window, presentation);
  fprintf(stderr, "  [window] SDL3 window created (%dx%d)\n", width, height);
  ShowWindowAccordingToStartupMode();

  SDL_GLContext sdl_context = SDL_GL_CreateContext(g_state.sdl_window);
  if (!sdl_context && IsEnabledEnv("MOCKTAIL_ALLOW_GLES2_RESEARCH")) {
    // Current Roblox clients reject GLES2; this path supports older payloads.
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 2);
    sdl_context = SDL_GL_CreateContext(g_state.sdl_window);
  }
  if (!sdl_context) {
    fprintf(stderr,
            "  [window] OpenGL ES 3.0 context required; "
            "SDL_GL_CreateContext failed: %s\n",
            SDL_GetError());
    SDL_DestroyWindow(g_state.sdl_window);
    g_state.sdl_window = nullptr;
    return fall_back("SDL_GL_CreateContext");
  }

  if (!SDL_GL_MakeCurrent(g_state.sdl_window, sdl_context)) {
    fprintf(stderr, "  [window] SDL_GL_MakeCurrent failed: %s\n",
            SDL_GetError());
    SDL_GL_DestroyContext(sdl_context);
    SDL_DestroyWindow(g_state.sdl_window);
    g_state.sdl_window = nullptr;
    return fall_back("SDL_GL_MakeCurrent");
  }
  if (WindowTraceEnabled()) {
    fprintf(stderr, "  [window] SDL_GL_MakeCurrent succeeded (context=%p)\n",
            static_cast<void*>(sdl_context));
  }
  int context_major = 0;
  int context_minor = 0;
  const bool context_version_available =
      SDL_GL_GetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, &context_major) &&
      SDL_GL_GetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, &context_minor);
  if (context_version_available) {
    fprintf(stderr, "  [window] OpenGL ES context version=%d.%d\n",
            context_major, context_minor);
  } else {
    fprintf(stderr, "  [window] OpenGL ES context version unavailable: %s\n",
            SDL_GetError());
  }
  if ((!context_version_available || context_major < 3) &&
      !IsEnabledEnv("MOCKTAIL_ALLOW_GLES2_RESEARCH")) {
    fprintf(stderr,
            "  [window] refusing unsupported OpenGL ES context; version "
            "3.0 or newer is required\n");
    SDL_GL_MakeCurrent(g_state.sdl_window, nullptr);
    SDL_GL_DestroyContext(sdl_context);
    SDL_DestroyWindow(g_state.sdl_window);
    g_state.sdl_window = nullptr;
    return fall_back("OpenGL ES version check");
  }

  g_state.egl_display = SDL_EGL_GetCurrentDisplay();
  g_state.egl_config = SDL_EGL_GetCurrentConfig();
  g_state.egl_surface = SDL_EGL_GetWindowSurface(g_state.sdl_window);
  g_state.egl_context = static_cast<EGLContext>(sdl_context);

  if (!g_state.egl_display || !g_state.egl_surface || !g_state.egl_context) {
    fprintf(stderr,
            "  [window] SDL_EGL handles query failed (display=%p, surface=%p, "
            "context=%p)\n",
            g_state.egl_display, g_state.egl_surface, g_state.egl_context);
    SDL_GL_DestroyContext(sdl_context);
    SDL_DestroyWindow(g_state.sdl_window);
    g_state.sdl_window = nullptr;
    g_state.egl_display = nullptr;
    g_state.egl_config = nullptr;
    g_state.egl_surface = nullptr;
    g_state.egl_context = nullptr;
    return fall_back("SDL_EGL handle query");
  }
  if (!AttachVrEgl()) {
    SDL_GL_DestroyContext(sdl_context);
    SDL_DestroyWindow(g_state.sdl_window);
    g_state.sdl_window = nullptr;
    g_state.egl_context = nullptr;
    g_state.egl_display = nullptr;
    g_state.egl_config = nullptr;
    g_state.egl_surface = nullptr;
    return false;
  }
  fprintf(stderr, "  [window] EGL context and surface initialized via SDL3\n");
  if (WindowTraceEnabled()) {
    fprintf(
        stderr,
        "  [window] EGL handles display=%p config=%p surface=%p context=%p\n",
        g_state.egl_display, g_state.egl_config, g_state.egl_surface,
        g_state.egl_context);
  }

  g_state.egl_swap_interval = reinterpret_cast<PFN_eglSwapInterval>(
      SDL_EGL_GetProcAddress("eglSwapInterval"));
  const auto get_config_attrib = reinterpret_cast<PFN_eglGetConfigAttrib>(
      SDL_EGL_GetProcAddress("eglGetConfigAttrib"));
  EGLint min_interval = 1;
  EGLint max_interval = 1;
  if (get_config_attrib != nullptr &&
      get_config_attrib(g_state.egl_display, g_state.egl_config,
                        EGL_MIN_SWAP_INTERVAL_VAL, &min_interval) &&
      get_config_attrib(g_state.egl_display, g_state.egl_config,
                        EGL_MAX_SWAP_INTERVAL_VAL, &max_interval) &&
      min_interval >= 0 && max_interval >= min_interval) {
    g_state.min_swap_interval = min_interval;
    g_state.max_swap_interval = max_interval;
  }
  if (graphics::ExplicitPresentMode(graphics::CachedPresentModePolicy())
          .has_value() &&
      !SetSwapInterval(1)) {
    SDL_GL_DestroyContext(sdl_context);
    SDL_DestroyWindow(g_state.sdl_window);
    g_state.sdl_window = nullptr;
    g_state.egl_display = nullptr;
    g_state.egl_config = nullptr;
    g_state.egl_surface = nullptr;
    g_state.egl_context = nullptr;
    g_state.egl_swap_interval = nullptr;
    SDL_Quit();
    return false;
  }

  ResolveNativeWindowHandle();

  // The render thread binds the context after the main thread releases it.
  SDL_GL_MakeCurrent(g_state.sdl_window, nullptr);
  if (WindowTraceEnabled()) {
    fprintf(stderr, "  [window] SDL_GL_MakeCurrent(nullptr) on main thread\n");
  }

  g_state.initialised = true;
  if (!g_present_lifecycle.Activate()) {
    fprintf(stderr, "  [window] host present lifecycle is already active\n");
    Shutdown();
    return false;
  }
  if (!ActivateWindowEventLifecycles()) {
    Shutdown();
    return false;
  }
  fprintf(stderr,
          "  [window] window initialisation complete (context NOT yet "
          "current — call MakeCurrentOnThread from engine thread)\n");
  return true;
}

namespace {
bool AttachVrEgl() {
  using Attach =
      bool (*)(void *, void *, void *, void *, void *(*)(const char *));
  auto attach =
      reinterpret_cast<Attach>(dlsym(RTLD_DEFAULT, "mocktail_vr_attach_egl"));
  if (!attach)
    return true;
  return attach(
      g_state.egl_display, g_state.egl_config, g_state.egl_context,
      reinterpret_cast<void *>(SDL_EGL_GetProcAddress("eglGetProcAddress")),
      +[](const char *name) -> void * {
        return reinterpret_cast<void *>(SDL_GL_GetProcAddress(name));
      });
}
} // namespace

bool MakeCurrentOnThread() {
  if (!g_state.initialised || !g_state.egl_context) {
    if (WindowTraceEnabled()) {
      fprintf(stderr,
              "  [window] MakeCurrentOnThread skipped (initialised=%d "
              "context=%p)\n",
              g_state.initialised ? 1 : 0, g_state.egl_context);
    }
    return false;
  }
  if (!SDL_GL_MakeCurrent(g_state.sdl_window,
                          static_cast<SDL_GLContext>(g_state.egl_context))) {
    fprintf(stderr, "  [window] MakeCurrentOnThread failed: %s\n",
            SDL_GetError());
    return false;
  }
  fprintf(stderr, "  [window] EGL context now current on engine thread\n");
  return AttachVrEgl();
}

bool ReleaseCurrentOnThread() {
  if (!g_state.initialised || !g_state.sdl_window) {
    return false;
  }
  if (g_state.egl_context == nullptr) {
    return true;
  }
  if (!SDL_GL_MakeCurrent(g_state.sdl_window, nullptr)) {
    fprintf(stderr, "  [window] ReleaseCurrentOnThread failed: %s\n",
            SDL_GetError());
    return false;
  }
  using Release = void (*)();
  auto release =
      reinterpret_cast<Release>(dlsym(RTLD_DEFAULT, "mocktail_vr_release_egl"));
  if (release)
    release();
  if (WindowTraceEnabled()) {
    fprintf(stderr, "  [window] EGL context released on current thread\n");
  }
  return true;
}

bool IsInitialised() { return g_state.initialised; }
bool HasPresentedFrame() { return g_real_swap_count.load() > 0; }

namespace {
std::atomic<bool> g_app_exiting{false};
}

void NoteAppExiting() { g_app_exiting.store(true, std::memory_order_release); }

std::uint64_t PresentedFrameCount() {
  return static_cast<std::uint64_t>(
      g_real_swap_count.load(std::memory_order_relaxed));
}

namespace {

// Once a minute, so a log from a long session shows what grows over hours.
constexpr std::uint64_t kProcessSampleIntervalNs = 60'000'000'000ULL;
std::atomic<std::uint64_t> g_next_process_sample_ns{0};

void MaybeLogProcessSample(std::uint64_t now_ns) {
  std::uint64_t due = g_next_process_sample_ns.load(std::memory_order_relaxed);
  if (now_ns < due ||
      !g_next_process_sample_ns.compare_exchange_strong(
          due, now_ns + kProcessSampleIntervalNs, std::memory_order_relaxed)) {
    return;
  }
  // Skipped, not retried, when the thread can't start; the next one is 60 s out.
  (void)runtime::StartDetachedThread([] {
    const runtime::ProcessMemoryUsage usage =
        runtime::ReadCurrentProcessMemory();
    if (!usage.valid) {
      return;
    }
    fprintf(stderr,
            "  [perf] process rss_mib=%llu swap_mib=%llu threads=%llu fds=%d\n",
            static_cast<unsigned long long>(usage.resident_bytes >> 20),
            static_cast<unsigned long long>(usage.swap_bytes >> 20),
            static_cast<unsigned long long>(usage.threads),
            runtime::CountOpenFileDescriptors());
  });
}

// By time, not frame count, so an uncapped session doesn't log several lines
// a second. Frame 1 always logs so the first interval has a start.
constexpr std::uint64_t kNightcapPresentSampleIntervalNs = 5'000'000'000ULL;
std::atomic<std::uint64_t> g_next_present_sample_ns{0};
std::atomic<std::uint64_t> g_nightcap_last_present_ns{0};
std::atomic<std::uint64_t> g_nightcap_worst_frame_ns{0};
NightcapDrawingGate g_nightcap_drawing_gate;
std::atomic<int> g_nightcap_render_tid{0};

void WatchForStalls() {
  pthread_setname_np(pthread_self(), "nightcap-stall");
  NightcapStallTrigger trigger;
  while (!g_app_exiting.load(std::memory_order_acquire)) {
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    const std::uint64_t last_ns =
        g_nightcap_last_present_ns.load(std::memory_order_relaxed);
    const std::uint64_t now_ns = SDL_GetTicksNS();
    if (!trigger.ShouldReport(
            last_ns, g_nightcap_drawing_gate.IsDrawing(last_ns), now_ns)) {
      continue;
    }
    const std::string threads = DescribeNightcapThreads(
        g_nightcap_render_tid.load(std::memory_order_relaxed));
    fprintf(stderr,
            "  [stall] no frame for %.0f ms, threads read in %.1f ms\n%s",
            static_cast<double>(now_ns - last_ns) / 1e6,
            static_cast<double>(SDL_GetTicksNS() - now_ns) / 1e6,
            threads.c_str());
  }
}

// worst_ms is the longest gap between two presents since the last sample, so
// an ordinary log shows hitches that the average hides.
void MaybeLogPresentSample(int frame, std::uint64_t now_ns) {
  const std::uint64_t last_ns =
      g_nightcap_last_present_ns.exchange(now_ns, std::memory_order_relaxed);
  g_nightcap_drawing_gate.RecordPresent(now_ns);
  static thread_local const int render_tid =
      static_cast<int>(syscall(SYS_gettid));
  g_nightcap_render_tid.store(render_tid, std::memory_order_relaxed);
  if (last_ns != 0 && now_ns > last_ns &&
      now_ns - last_ns >
          g_nightcap_worst_frame_ns.load(std::memory_order_relaxed)) {
    g_nightcap_worst_frame_ns.store(now_ns - last_ns,
                                    std::memory_order_relaxed);
  }
  std::uint64_t due = g_next_present_sample_ns.load(std::memory_order_relaxed);
  if (frame != 1 &&
      (now_ns < due || !g_next_present_sample_ns.compare_exchange_strong(
                           due, now_ns + kNightcapPresentSampleIntervalNs,
                           std::memory_order_relaxed))) {
    return;
  }
  if (frame == 1) {
    (void)runtime::StartDetachedThread(WatchForStalls);
    g_next_present_sample_ns.store(now_ns + kNightcapPresentSampleIntervalNs,
                                   std::memory_order_relaxed);
  }
  const std::uint64_t worst_ns =
      g_nightcap_worst_frame_ns.exchange(0, std::memory_order_relaxed);
  fprintf(stderr,
          "  [perf] present_sample frame=%d monotonic_ns=%llu worst_ms=%.1f\n",
          frame, static_cast<unsigned long long>(now_ns),
          static_cast<double>(worst_ns) / 1e6);
  MaybeLogProcessSample(now_ns);
}

// The fast engine poll takes a whole core, so only a drawing window gets it.
bool EngineNeedsFastPump(std::uint64_t now_ns) {
  return UnthrottledPresentationRequested() &&
         g_nightcap_drawing_gate.IsDrawing(now_ns);
}

}  // namespace

void SetFirstPresentListener(FirstPresentListener listener, void* context) {
  std::lock_guard<std::mutex> lock(g_first_present_listener_mutex);
  g_first_present_listener = listener;
  g_first_present_listener_context = context;
}

void ClearFirstPresentListener() {
  SetFirstPresentListener(nullptr, nullptr);
}

void SetShownListener(void (*listener)(void* context), void* context) {
  g_shown_listener = listener;
  g_shown_listener_context = context;
}

void RecordFirstPresentTime(int present_count) {
  if (present_count != 1) {
    return;
  }
  g_first_present_ticks_ns.store(SDL_GetTicksNS(), std::memory_order_release);
}
int GetWidth() { return g_state.width; }
int GetHeight() { return g_state.height; }

void* GetEGLDisplay() { return g_state.egl_display; }
void* GetEGLSurface() { return g_state.egl_surface; }
void* GetEGLContext() { return g_state.egl_context; }
void* GetEGLConfig() { return g_state.egl_config; }
void* GetNativeWindow() { return g_state.native_window; }
void* GetBackendWindow() { return g_state.sdl_window; }
bool UsesDirectVulkan() { return g_state.direct_vulkan; }
bool PollWindowSurfaceEvent(WindowSurfaceEvent* event) {
  return g_window_surface_lifecycle.Poll(event);
}
WindowSurfaceSnapshot GetWindowSurfaceSnapshot() {
  return g_window_surface_lifecycle.Snapshot();
}
Status RecordResizeReadinessSurfaceCommit(const WindowSurfaceEvent& event) {
  if (g_resize_readiness_gate == nullptr) {
    return Status::Ok();
  }
  const WindowResizeReadinessState before =
      g_resize_readiness_gate->Snapshot().state;
  const Status status =
      g_resize_readiness_gate->RecordCommittedSurfaceEvent(event);
  const WindowResizeReadinessSnapshot after =
      g_resize_readiness_gate->Snapshot();
  if (status.ok() && before == WindowResizeReadinessState::kResizeRequested &&
      after.state == WindowResizeReadinessState::kSurfaceCommitted) {
    fprintf(
        stderr,
        "  [resize] typed JNI surface commit generation=%llu pixels=%ux%u\n",
        static_cast<unsigned long long>(event.surface.generation),
        event.surface.width, event.surface.height);
  }
  return status;
}

Status StopResizeReadiness() {
  if (g_resize_readiness_gate == nullptr) {
    return Status::Ok();
  }
  const Status status = g_resize_readiness_gate->RecordStopped();
  if (status.ok() && g_resize_readiness_gate->Snapshot().state ==
                         WindowResizeReadinessState::kStopped) {
    fprintf(stderr, "  [resize] readiness completed: Stopped\n");
  }
  return status;
}

Status ResizeReadinessCompletionStatus() {
  return g_resize_readiness_gate == nullptr
             ? Status::Ok()
             : g_resize_readiness_gate->CompletionStatus();
}

Status QuitFailureStatus() {
  return g_state.quit_failure.empty()
             ? Status::Ok()
             : Status::Error(StatusCode::kPlatformError, g_state.quit_failure);
}
WindowViewportSnapshot GetWindowViewportSnapshot() {
  WindowViewportSnapshot snapshot;
  if (g_state.sdl_window == nullptr) {
    return snapshot;
  }
  SDL_GetWindowSize(g_state.sdl_window, &snapshot.logical_width,
                    &snapshot.logical_height);
  SDL_GetWindowSizeInPixels(g_state.sdl_window, &snapshot.pixel_width,
                            &snapshot.pixel_height);
  snapshot.dpi_scale = QueryWindowDpiScale();
  return snapshot;
}

platform::DisplayRefreshCapabilities GetDisplayRefreshCapabilities() {
  platform::DisplayRefreshCapabilities caps = g_state.display_refresh;
  if (!UnthrottledPresentationRequested() || !caps.valid()) {
    return caps;
  }
  constexpr float kUnthrottledEngineHz = 240.0f;
  if (caps.current_hz >= kUnthrottledEngineHz) {
    return caps;
  }
  static bool logged = false;
  if (!logged) {
    logged = true;
    std::fprintf(stderr,
                 "  [window] advertising %.2f Hz to engine (display %.2f Hz, "
                 "unthrottled)\n",
                 static_cast<double>(kUnthrottledEngineHz),
                 static_cast<double>(caps.current_hz));
  }
  caps.supported_hz.push_back(kUnthrottledEngineHz);
  return platform::NormalizeDisplayRefreshCapabilities(
      kUnthrottledEngineHz, std::move(caps.supported_hz));
}
bool SetPlatformEventObserver(PlatformEventObserver observer, void* context) {
  return g_platform_event_observer.Register(observer, context);
}
void ClearPlatformEventObserver() { g_platform_event_observer.Clear(); }

bool SetMouseLockQueryCallback(MouseLockQueryCallback callback, void* context) {
  const std::shared_ptr<WindowPointerCaptureOwner> owner =
      SharedPointerCaptureOwner();
  return owner != nullptr && owner->RegisterQuery(callback, context);
}

static std::atomic<bool> g_nightcap_game_session_active{false};

bool GameSessionActive() {
  return g_nightcap_game_session_active.load(std::memory_order_relaxed);
}

void SetGameSessionActive(bool active) {
  g_nightcap_game_session_active.store(active, std::memory_order_relaxed);
  const std::shared_ptr<WindowPointerCaptureOwner> owner =
      SharedPointerCaptureOwner();
  if (owner != nullptr) {
    owner->SetGameSessionActive(active);
  }
}

void RequestQuit() {
  SDL_Event quit{};
  quit.type = SDL_EVENT_QUIT;
  if (!SDL_PushEvent(&quit)) {
    fprintf(stderr, "  [window] could not request quit: %s\n", SDL_GetError());
  }
}

void PublishRobloxCursor(CursorShape shape, CursorImagePtr image) {
  const std::shared_ptr<WindowPointerCaptureOwner> owner =
      SharedPointerCaptureOwner();
  if (owner != nullptr) {
    owner->PublishRobloxCursor(shape, std::move(image));
  }
}

bool DesktopShowsRobloxCursor() {
  const std::shared_ptr<WindowPointerCaptureOwner> owner =
      SharedPointerCaptureOwner();
  return owner != nullptr && owner->DesktopShowsRobloxCursor();
}

void ClearMouseLockQueryCallback() {
  const std::shared_ptr<WindowPointerCaptureOwner> owner =
      SharedPointerCaptureOwner();
  if (owner != nullptr) {
    owner->ClearQuery();
  }
}
bool SetPreTextInputPumpCallback(PreTextInputPumpCallback callback,
                                 void* context) {
  return g_pre_text_input_pump_gate.Register(callback, context);
}
void ClearPreTextInputPumpCallback() { g_pre_text_input_pump_gate.Clear(); }
void SetWindowTextInputOwnerEnabled(bool enabled) {
  if (!enabled) {
    g_text_input_requested_generation.store(0, std::memory_order_release);
  }
  if (g_text_input_owner != nullptr) {
    g_text_input_owner->SetEnabled(enabled);
  }
}
bool RequestShowTextInput(uint64_t generation, const TextInputArea& area,
                          const TextInputOptions& options) {
  const bool accepted =
      g_text_input_owner != nullptr &&
      g_text_input_owner->RequestShowTextInput(generation, area, options);
  if (accepted) {
    g_text_input_requested_generation.store(generation,
                                            std::memory_order_release);
  }
  return accepted;
}
bool RequestHideTextInput(uint64_t generation) {
  const bool accepted = g_text_input_owner != nullptr &&
                        g_text_input_owner->RequestHideTextInput(generation);
  if (accepted) {
    uint64_t expected = generation;
    g_text_input_requested_generation.compare_exchange_strong(
        expected, 0, std::memory_order_acq_rel);
  }
  return accepted;
}
bool TextInputRequested() {
  return g_text_input_requested_generation.load(std::memory_order_acquire) !=
         0;
}
void QueueVirtualTextInput(const char* utf8) {
  if (utf8 == nullptr || utf8[0] == '\0') {
    return;
  }
  std::lock_guard<std::mutex> lock(g_virtual_input_mutex);
  g_virtual_input.push_back(VirtualInput{utf8, 0});
  g_virtual_input_pending.store(true, std::memory_order_release);
}
void QueueVirtualKeyPress(uint32_t scancode, bool ctrl) {
  if (scancode == 0) {
    return;
  }
  std::lock_guard<std::mutex> lock(g_virtual_input_mutex);
  g_virtual_input.push_back(VirtualInput{{}, scancode, ctrl});
  g_virtual_input_pending.store(true, std::memory_order_release);
}
void* GetGLProcAddress(const char* name) {
  if (!g_state.initialised || name == nullptr || name[0] == '\0') {
    return nullptr;
  }
  void *raw = reinterpret_cast<void *>(SDL_GL_GetProcAddress(name));
  using Wrap = void *(*)(const char *, void *);
  static auto wrap =
      reinterpret_cast<Wrap>(dlsym(RTLD_DEFAULT, "mocktail_vr_wrap_gles_proc"));
  return wrap ? wrap(name, raw) : raw;
}

void HideForShutdown() {
  if (!g_state.initialised || g_state.sdl_window == nullptr ||
      g_state.hidden_for_shutdown) {
    return;
  }
  // Hiding can change the window flags, so save the state first.
  (void)PersistWindowState();
  g_state.state_persistence_active = false;
  g_state.hidden_for_shutdown = true;
  if (!SDL_HideWindow(g_state.sdl_window)) {
    fprintf(stderr, "  [window] hide for shutdown failed: %s\n",
            SDL_GetError());
  }
}

void SetTitle(const char* title) {
  if (g_state.sdl_window != nullptr) {
    (void)SDL_SetWindowTitle(g_state.sdl_window, title);
  }
}

void ShowIfHidden() {
  if (!g_state.initialised || !g_state.sdl_window || g_state.visible ||
      IsDisabledEnv("MOCKTAIL_SHOW_WINDOW_ON_FIRST_SWAP")) {
    return;
  }
  g_show_window_requested.store(true, std::memory_order_release);
}

// Main thread only. Shows the window once a frame has asked for it.
void ApplyShowWindowRequest() {
  if (!g_show_window_requested.load(std::memory_order_acquire) ||
      g_state.sdl_window == nullptr) {
    return;  // Without a window the request stays for the next pump.
  }
  g_show_window_requested.store(false, std::memory_order_relaxed);
  if (g_state.visible) {
    return;
  }
  HostSurfaceCommitGate::MainThreadScope commit_scope(
      ProcessHostSurfaceCommitGate());
  if (KeepWindowHidden()) {
    MarkWindowVisible();
    fprintf(stderr, "  [window] kept hidden\n");
    return;
  }
  SDL_ShowWindow(g_state.sdl_window);
  SDL_RaiseWindow(g_state.sdl_window);
  MarkWindowVisible();
  fprintf(stderr, "  [window] shown on first Roblox frame\n");
}

extern "C" bool mocktail_window_swap_buffers() { return SwapBuffers(); }

extern "C" bool mocktail_window_set_swap_interval(int interval) {
  return SetSwapInterval(interval);
}

extern "C" bool mocktail_window_make_current() { return MakeCurrentOnThread(); }

extern "C" bool mocktail_window_release_current() {
  return ReleaseCurrentOnThread();
}

extern "C" bool nightcap_window_app_exiting() {
  return g_app_exiting.load(std::memory_order_acquire);
}

extern "C" int mocktail_window_width() {
  const auto surface = g_window_surface_lifecycle.Snapshot();
  return surface.generation != 0 ? static_cast<int>(surface.width) : GetWidth();
}

extern "C" int mocktail_window_height() {
  const auto surface = g_window_surface_lifecycle.Snapshot();
  return surface.generation != 0 ? static_cast<int>(surface.height) : GetHeight();
}

extern "C" void* mocktail_gl_proc_address(const char* name) {
  return GetGLProcAddress(name);
}

bool SetSwapInterval(int interval) {
  const auto policy = graphics::CachedPresentModePolicy();
  // Only an explicit present_mode drives EGL; auto keeps the prior no-op.
  if (!graphics::ExplicitPresentMode(policy).has_value()) {
    return true;
  }
  if (g_state.egl_display == nullptr || g_state.egl_context == nullptr ||
      g_state.egl_swap_interval == nullptr) {
    return false;
  }
  const int requested = graphics::ResolveSwapInterval(policy, interval);
  if (requested == 1 &&
      (g_state.min_swap_interval > 1 || g_state.max_swap_interval < 1)) {
    std::fprintf(stderr, "  [window] driver does not support swap interval 1\n");
    return false;
  }
  int applied = std::clamp(requested, g_state.min_swap_interval,
                            g_state.max_swap_interval);
  if (!g_state.egl_swap_interval(g_state.egl_display, applied)) {
    if (applied != 0 || g_state.max_swap_interval < 1 ||
        !g_state.egl_swap_interval(g_state.egl_display, 1)) {
      std::fprintf(stderr, "  [window] eglSwapInterval(%d) failed\n", applied);
      return false;
    }
    applied = 1;
  }
  static std::atomic<bool> logged{false};
  if (!logged.exchange(true, std::memory_order_relaxed)) {
    std::fprintf(stderr, "  [window] present_mode=%s swap_interval=%d%s\n",
                 graphics::PresentModePolicyName(policy), applied,
                 policy == graphics::PresentModePolicy::kMailbox
                     ? " (EGL has no mailbox selection; using FIFO)"
                     : applied != requested ? " (driver fallback)" : "");
  }
  return true;
}

namespace {

void RecordResizePresent(const char* backend, int frame) {
  if (g_resize_readiness_gate == nullptr) {
    return;
  }
  const WindowResizeReadinessState before =
      g_resize_readiness_gate->Snapshot().state;
  const Status status =
      g_resize_readiness_gate->RecordPresent(static_cast<uint64_t>(frame));
  if (!status.ok()) {
    fprintf(stderr, "  [resize] present evidence rejected: %s\n",
            status.message().c_str());
  } else if (before == WindowResizeReadinessState::kSurfaceCommitted &&
             g_resize_readiness_gate->Snapshot().state ==
                 WindowResizeReadinessState::kPostRebindPresented) {
    fprintf(stderr,
            "  [resize] post-rebind host present backend=%s frame=%d\n",
            backend, frame);
  }
}

}  // namespace

bool SwapBuffers() {
  auto present_scope = g_present_lifecycle.EnterPresent();
  if (!present_scope) {
    return false;
  }
  if (!g_state.initialised || !g_state.sdl_window) {
    if (WindowTraceEnabled()) {
      fprintf(
          stderr, "  [window] SwapBuffers skipped (initialised=%d window=%p)\n",
          g_state.initialised ? 1 : 0, static_cast<void*>(g_state.sdl_window));
    }
    return false;
  }
  if (g_state.egl_display == nullptr || g_state.egl_surface == nullptr ||
      g_state.egl_context == nullptr) {
    if (WindowTraceEnabled()) {
      fprintf(stderr,
              "  [window] SwapBuffers rejected: real EGL "
              "display/surface/context is unavailable\n");
    }
    return false;
  }

  using Notify = void (*)();
  static auto vr_begin = reinterpret_cast<Notify>(
      dlsym(RTLD_DEFAULT, "mocktail_vr_note_host_present_begin"));
  static auto vr_present =
      reinterpret_cast<Notify>(dlsym(RTLD_DEFAULT, "mocktail_vr_gles_present"));
  if (vr_begin)
    vr_begin();
  if (vr_present)
    vr_present();

  if (g_gles_text_overlay == nullptr) {
    graphics::GlesTextOverlaySource source;
    source.may_present = reinterpret_cast<decltype(source.may_present)>(
        dlsym(RTLD_DEFAULT, "mocktail_text_overlay_may_present"));
    source.query = reinterpret_cast<decltype(source.query)>(
        dlsym(RTLD_DEFAULT, "mocktail_text_overlay_query"));
    source.copy = reinterpret_cast<decltype(source.copy)>(
        dlsym(RTLD_DEFAULT, "mocktail_text_overlay_copy"));
    source.query_layers = reinterpret_cast<decltype(source.query_layers)>(
        dlsym(RTLD_DEFAULT, "nightcap_text_overlay_query_layers"));
    g_gles_text_overlay =
        std::make_unique<graphics::GlesTextOverlayCompositor>(source);
  }
  (void)g_gles_text_overlay->Draw(g_state.sdl_window);

  if (!SDL_GL_SwapWindow(g_state.sdl_window)) {
    fprintf(stderr, "  [window] SDL_GL_SwapWindow failed: %s\n",
            SDL_GetError());
    return false;
  }

  const int swap_count =
      g_real_swap_count.fetch_add(1, std::memory_order_relaxed) + 1;
  const uint64_t now_ticks_ns = SDL_GetTicksNS();
  RecordResizePresent("opengl", swap_count);
  RecordFirstPresentTime(swap_count);
  present_scope.NotifyObserver(static_cast<uint64_t>(swap_count));
  ShowIfHidden();
  if (swap_count == 1) {
    fprintf(stderr, "  [window] first Roblox frame presented\n");
  }
  MaybeLogPresentSample(swap_count, now_ticks_ns);
  if (WindowTraceEnabled() && (swap_count <= 20 || swap_count % 60 == 0)) {
    fprintf(stderr,
            "  [window] SwapBuffers #%d window=%p surface=%p context=%p\n",
            swap_count, static_cast<void*>(g_state.sdl_window),
            g_state.egl_surface, g_state.egl_context);
  }
  return true;
}

void NoteVulkanPresent() {
  auto present_scope = g_present_lifecycle.EnterPresent();
  if (!present_scope) {
    return;
  }
  if (!g_state.initialised || !g_state.direct_vulkan ||
      g_state.sdl_window == nullptr) {
    return;
  }
  g_vulkan_surface_recovery_gate.NotifyPresent();
  const int present_count =
      g_real_swap_count.fetch_add(1, std::memory_order_relaxed) + 1;
  const uint64_t now_ticks_ns = SDL_GetTicksNS();
  g_vulkan_present_progress_gate.NotifyFramePresented(
      now_ticks_ns, static_cast<uint64_t>(present_count),
      SDL_GetCurrentThreadID());
  RecordResizePresent("vulkan", present_count);
  RecordFirstPresentTime(present_count);
  present_scope.NotifyObserver(static_cast<uint64_t>(present_count));
  ShowIfHidden();
  if (present_count == 1) {
    fprintf(stderr, "  [window] first Roblox Vulkan frame presented\n");
  }
  MaybeLogPresentSample(present_count, now_ticks_ns);
  if (WindowTraceEnabled() &&
      (present_count <= 20 || present_count % 60 == 0)) {
    fprintf(stderr, "  [window] vkQueuePresentKHR #%d window=%p\n",
            present_count, static_cast<void*>(g_state.sdl_window));
  }
}

void NoteVulkanSurfaceOutOfDate() {
  g_vulkan_surface_recovery_gate.NotifyOutOfDate();
}

bool SetPresentObserver(PresentObserver observer, void* context) {
  return g_present_lifecycle.Register(observer, context);
}

void ClearPresentObserver() { g_present_lifecycle.Clear(); }

ScopedPresentObserver::~ScopedPresentObserver() { Reset(); }

bool ScopedPresentObserver::Register(PresentObserver observer, void* context) {
  if (registered_ || !SetPresentObserver(observer, context)) {
    return false;
  }
  registered_ = true;
  return true;
}

void ScopedPresentObserver::Reset() {
  if (!registered_) {
    return;
  }
  ClearPresentObserver();
  registered_ = false;
}

extern "C" void* mocktail_window_backend_window() { return GetBackendWindow(); }

extern "C" bool mocktail_window_uses_direct_vulkan() {
  return UsesDirectVulkan();
}

extern "C" void mocktail_window_note_vulkan_present() { NoteVulkanPresent(); }

extern "C" void mocktail_window_note_vulkan_host_present_begin() {
  ProcessHostSurfaceCommitGate().BeginHostPresent();
  g_vulkan_host_present_sequence =
      g_vulkan_present_progress_gate.NotifyHostPresentBegin(
          SDL_GetTicksNS(), SDL_GetCurrentThreadID());
}

extern "C" void mocktail_window_note_vulkan_host_present_end(
    std::int32_t /*result*/) {
  g_vulkan_present_progress_gate.NotifyHostPresentEnd(
      g_vulkan_host_present_sequence);
  g_vulkan_host_present_sequence = 0;
  ProcessHostSurfaceCommitGate().EndHostPresent();
}

extern "C" std::uint64_t mocktail_window_note_vulkan_call_begin(
    const char* call_name) {
  return g_vulkan_present_progress_gate.NotifyCallBegin(
      call_name, SDL_GetTicksNS(), SDL_GetCurrentThreadID());
}

extern "C" void mocktail_window_note_vulkan_call_end(std::uint64_t sequence,
                                                     std::int32_t result) {
  g_vulkan_present_progress_gate.NotifyCallEnd(
      sequence, result, SDL_GetTicksNS(), SDL_GetCurrentThreadID());
}

extern "C" void mocktail_window_note_vulkan_surface_out_of_date() {
  NoteVulkanSurfaceOutOfDate();
}

bool ShouldIgnoreCloseRequest() {
  return IsEnabledEnv("MOCKTAIL_IGNORE_WINDOW_CLOSE") ||
         IsEnabledEnv("MOCKTAIL_KEEPALIVE_MS");
}

void MaybeQueueInputReadinessSequence() {
  static const bool enabled =
      StringEquals(GetEnvNonEmpty("MOCKTAIL_INPUT_TEST_CLICK"), "1");
  if (!enabled || g_state.input_test_sequence_queued ||
      !HasPresentedFrame() || !g_platform_event_observer.HasObserver() ||
      g_state.sdl_window == nullptr) {
    return;
  }

  int logical_width = 0;
  int logical_height = 0;
  if (!SDL_GetWindowSize(g_state.sdl_window, &logical_width, &logical_height) ||
      logical_width <= 0 || logical_height <= 0) {
    return;
  }
  const float x = static_cast<float>(logical_width) * 0.5f;
  const float y = static_cast<float>(logical_height) * 0.5f;
  const SDL_WindowID window_id = SDL_GetWindowID(g_state.sdl_window);

  SDL_Event focus{};
  focus.type = SDL_EVENT_WINDOW_FOCUS_GAINED;
  focus.window.windowID = window_id;
  // An opt-in readiness click may need a synthetic focus event.
  const bool needs_focus =
      (SDL_GetWindowFlags(g_state.sdl_window) & SDL_WINDOW_INPUT_FOCUS) == 0;

  SDL_Event motion{};
  motion.type = SDL_EVENT_MOUSE_MOTION;
  motion.motion.windowID = window_id;
  motion.motion.x = x;
  motion.motion.y = y;

  SDL_Event down{};
  down.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
  down.button.windowID = window_id;
  down.button.button = SDL_BUTTON_LEFT;
  down.button.down = true;
  down.button.clicks = 1;
  down.button.x = x;
  down.button.y = y;

  SDL_Event up = down;
  up.type = SDL_EVENT_MOUSE_BUTTON_UP;
  up.button.down = false;

  SDL_Event touch_down{};
  touch_down.type = SDL_EVENT_FINGER_DOWN;
  touch_down.tfinger.windowID = window_id;
  touch_down.tfinger.touchID = 1;
  touch_down.tfinger.fingerID = 1;
  touch_down.tfinger.x = 0.5f;
  touch_down.tfinger.y = 0.5f;
  touch_down.tfinger.pressure = 1.0f;

  SDL_Event touch_up = touch_down;
  touch_up.type = SDL_EVENT_FINGER_UP;
  touch_up.tfinger.pressure = 0.0f;

  g_state.input_test_sequence_queued = true;
  if ((needs_focus && !SDL_PushEvent(&focus)) || !SDL_PushEvent(&motion) ||
      !SDL_PushEvent(&down) || !SDL_PushEvent(&up) ||
      !SDL_PushEvent(&touch_down) || !SDL_PushEvent(&touch_up)) {
    fprintf(stderr,
            "  [input] failed to queue SDL readiness pointer sequence: %s\n",
            SDL_GetError());
    return;
  }
  fprintf(stderr, "  [input] SDL readiness pointer sequence queued\n");
}

void MaybeRequestResizeReadiness() {
  if (g_resize_readiness_gate == nullptr || g_state.sdl_window == nullptr) {
    return;
  }
  WindowResizeRequest request;
  if (!g_resize_readiness_gate->TakeResizeRequest(&request)) {
    return;
  }
  if (g_state.resize_target_logical_width <= 0 ||
      g_state.resize_target_logical_height <= 0 ||
      !SDL_SetWindowSize(g_state.sdl_window,
                         g_state.resize_target_logical_width,
                         g_state.resize_target_logical_height)) {
    fprintf(stderr, "  [resize] SDL_SetWindowSize failed: %s\n",
            SDL_GetError());
    return;
  }
  const WindowResizeReadinessSnapshot snapshot =
      g_resize_readiness_gate->Snapshot();
  fprintf(stderr,
          "  [resize] SDL compositor resize requested after present=%llu "
          "logical=%dx%d expected_pixels=%ux%u\n",
          static_cast<unsigned long long>(snapshot.first_present_serial),
          g_state.resize_target_logical_width,
          g_state.resize_target_logical_height, request.width, request.height);
}

bool FullscreenShortcutEnabled() {
  static const bool enabled = [] {
    const char* value = GetEnvNonEmpty("MOCKTAIL_F11_FULLSCREEN");
    return value == nullptr || !StringEquals(value, "0");
  }();
  return enabled;
}

bool RequestFullscreenState(bool fullscreen, const char* reason) {
  if (g_state.sdl_window == nullptr) {
    return false;
  }
  const bool current_fullscreen =
      (SDL_GetWindowFlags(g_state.sdl_window) & SDL_WINDOW_FULLSCREEN) != 0;
  if (current_fullscreen != fullscreen) {
    // Save the restore rectangle before SDL replaces it with monitor bounds.
    CaptureWindowState();
    HostSurfaceCommitGate::MainThreadScope commit_scope(
        ProcessHostSurfaceCommitGate());
    if (!SDL_SetWindowFullscreen(g_state.sdl_window, fullscreen)) {
      fprintf(stderr, "  [fullscreen] SDL request failed: %s\n",
              SDL_GetError());
      return false;
    }
    fprintf(stderr, "  [fullscreen] %s requested state=%s\n",
            reason != nullptr ? reason : "toggle",
            fullscreen ? "fullscreen" : "windowed");
  }
  if (g_state.state_persistence_active) {
    g_state.persisted_window.fullscreen = fullscreen;
    g_state.state_persistence_dirty = true;
    g_state.state_persistence_change_ticks_ns = SDL_GetTicksNS();
    const Status store_status =
        StoreWindowState(g_window_state_path, g_state.persisted_window);
    if (!store_status.ok()) {
      std::fprintf(stderr, "  [window-state] fullscreen save failed: %s\n",
                   store_status.message().c_str());
    } else {
      g_state.state_persistence_dirty = false;
    }
  }
  if (!g_fullscreen_state_sync.Notify(fullscreen)) {
    fprintf(stderr,
            "  [fullscreen] Roblox settings state synchronization failed\n");
    return false;
  }
  return true;
}

bool RequestFullscreenToggle(const char* reason) {
  if (g_state.sdl_window == nullptr) {
    return false;
  }
  const bool fullscreen =
      (SDL_GetWindowFlags(g_state.sdl_window) & SDL_WINDOW_FULLSCREEN) != 0;
  return RequestFullscreenState(!fullscreen, reason);
}

void MaybeApplyAndroidFullscreenRequest() {
  bool fullscreen = false;
  if (!g_fullscreen_request_gate.Take(&fullscreen)) {
    return;
  }
  if (!RequestFullscreenState(fullscreen, "Roblox settings")) {
    fprintf(stderr, "  [fullscreen] rejected Android setWindowFlags request\n");
  }
}

void MaybeApplyRobloxFullscreenMenuRequest() {
  if (!g_fullscreen_menu_request_gate.Take(SDL_GetTicksNS())) {
    return;
  }
  if (!RequestFullscreenToggle("Roblox menu")) {
    fprintf(stderr, "  [fullscreen] rejected Roblox menu toggle request\n");
  }
}

bool HandleFullscreenShortcut(const SDL_Event& event) {
  if (!FullscreenShortcutEnabled() ||
      (event.type != SDL_EVENT_KEY_DOWN && event.type != SDL_EVENT_KEY_UP) ||
      event.key.scancode != SDL_SCANCODE_F11) {
    return false;
  }
  if (event.type == SDL_EVENT_KEY_DOWN && !event.key.repeat) {
    (void)RequestFullscreenToggle("F11");
  }
  // The host owns both halves of this shortcut. Forwarding only the release
  // would leave Roblox's Android key state inconsistent.
  return true;
}

void MaybeRequestFullscreenReadiness() {
  static const char* const mode =
      GetEnvNonEmpty("MOCKTAIL_FULLSCREEN_READINESS");
  static const bool single_transition = StringEquals(mode, "1");
  static const bool round_trip = StringEquals(mode, "roundtrip");
  if ((!single_transition && !round_trip) || !HasPresentedFrame()) {
    return;
  }
  const int present_count = g_real_swap_count.load(std::memory_order_acquire);
  if (!g_state.fullscreen_readiness_requested) {
    g_state.fullscreen_readiness_requested = true;
    g_state.fullscreen_readiness_present_baseline = present_count;
    if (!RequestFullscreenToggle("readiness")) {
      QuitBecause("The fullscreen readiness check could not enter fullscreen.");
    }
    return;
  }
  constexpr int kRoundTripStablePresents = 60;
  const bool currently_fullscreen =
      g_state.sdl_window != nullptr &&
      (SDL_GetWindowFlags(g_state.sdl_window) & SDL_WINDOW_FULLSCREEN) != 0;
  if (!round_trip || g_state.fullscreen_readiness_return_requested ||
      !currently_fullscreen ||
      present_count - g_state.fullscreen_readiness_present_baseline <
          kRoundTripStablePresents) {
    return;
  }
  g_state.fullscreen_readiness_return_requested = true;
  if (!RequestFullscreenToggle("readiness-return")) {
    QuitBecause("The fullscreen readiness check could not leave fullscreen.");
  }
}

void MaybeRecoverVulkanSurface() {
  if (!g_state.direct_vulkan || !g_window_surface_lifecycle.active()) {
    return;
  }
  VulkanSurfaceRecoveryRequest request;
  if (!g_vulkan_surface_recovery_gate.TakeRebindRequest(SDL_GetTicksNS(),
                                                        &request)) {
    return;
  }
  const Status recreate_status = g_window_surface_lifecycle.Recreate();
  if (!recreate_status.ok()) {
    fprintf(stderr, "  [vulkan] surface recovery rejected: %s\n",
            recreate_status.message().c_str());
    QuitBecause("The game window's Vulkan surface could not be recreated: " +
                recreate_status.message());
    return;
  }
  const WindowSurfaceSnapshot snapshot = g_window_surface_lifecycle.Snapshot();
  fprintf(stderr,
          "  [vulkan] swapchain out of date count=%llu coalesced=%llu; "
          "queued typed surface %s recreation generation=%llu pixels=%ux%u\n",
          static_cast<unsigned long long>(request.observed_error_count),
          static_cast<unsigned long long>(request.coalesced_error_count),
          request.retry ? "retry" : "recovery",
          static_cast<unsigned long long>(snapshot.generation), snapshot.width,
          snapshot.height);
}

void MaybeReportVulkanPresentStall() {
  if (!g_state.direct_vulkan || g_state.sdl_window == nullptr) {
    return;
  }
  const SDL_WindowFlags flags = SDL_GetWindowFlags(g_state.sdl_window);
  const bool window_can_present =
      (flags & (SDL_WINDOW_HIDDEN | SDL_WINDOW_MINIMIZED)) == 0;
  VulkanPresentStallReport report;
  if (!g_vulkan_present_progress_gate.Poll(SDL_GetTicksNS(), window_can_present,
                                           &report)) {
    return;
  }
  const uint64_t now_ticks_ns = SDL_GetTicksNS();
  const uint64_t completed_ago_ms =
      report.last_completed_call_completed_ns != 0 &&
              now_ticks_ns >= report.last_completed_call_completed_ns
          ? (now_ticks_ns - report.last_completed_call_completed_ns) /
                1000000ULL
          : 0;
  const uint64_t completed_duration_ms =
      report.last_completed_call_completed_ns >=
                  report.last_completed_call_started_ns &&
              report.last_completed_call_started_ns != 0
          ? (report.last_completed_call_completed_ns -
             report.last_completed_call_started_ns) /
                1000000ULL
          : 0;
  const char* stage = "before_host_present";
  if (report.stage == VulkanPresentStallStage::kInsideVulkanCall) {
    stage = "inside_vulkan_call";
  } else if (report.stage == VulkanPresentStallStage::kInsideHostPresent) {
    stage = "inside_host_present";
  }
  fprintf(
      stderr,
      "  [vulkan] progress watchdog: stage=%s stalled_for=%llu ms "
      "frame=%llu host_presents=%llu render_tid=%llu primary_call=%s "
      "primary_id=%llu primary_tid=%llu last_snapshot=%s last_call=%s "
      "last_id=%llu last_tid=%llu last_result=%d last_duration=%llu ms "
      "completed_ago=%llu ms secondary_call=%s secondary_id=%llu "
      "secondary_tid=%llu secondary_for=%llu ms\n",
      stage, static_cast<unsigned long long>(report.elapsed_ns / 1000000ULL),
      static_cast<unsigned long long>(report.frame_count),
      static_cast<unsigned long long>(report.host_present_count),
      static_cast<unsigned long long>(report.last_present_thread_id),
      report.call_name != nullptr ? report.call_name : "none",
      static_cast<unsigned long long>(report.call_sequence),
      static_cast<unsigned long long>(report.thread_id),
      report.last_completed_call_snapshot_coherent ? "coherent" : "unavailable",
      report.last_completed_call_name != nullptr
          ? report.last_completed_call_name
          : "none",
      static_cast<unsigned long long>(report.last_completed_call_sequence),
      static_cast<unsigned long long>(report.last_completed_call_thread_id),
      report.last_completed_call_result,
      static_cast<unsigned long long>(completed_duration_ms),
      static_cast<unsigned long long>(completed_ago_ms),
      report.oldest_active_call_name != nullptr ? report.oldest_active_call_name
                                                : "none",
      static_cast<unsigned long long>(report.oldest_active_call_sequence),
      static_cast<unsigned long long>(report.oldest_active_call_thread_id),
      static_cast<unsigned long long>(report.oldest_active_call_elapsed_ns /
                                      1000000ULL));
}

void NotifyPointerAt(float x, float y, std::uint32_t buttons) {
  platform::MouseMotionEvent motion;
  motion.x = x;
  motion.y = y;
  motion.buttons = buttons;
  platform::PlatformEvent event;
  event.timestamp_ns = SDL_GetTicksNS();
  event.payload = motion;
  g_platform_event_observer.Notify(event);
}

void NotifyPointerRecenter() {
  if (g_pointer_capture_owner == nullptr ||
      !g_pointer_capture_owner->TakePointerRecenter()) {
    return;
  }
  int width = 0;
  int height = 0;
  if (!SDL_GetWindowSize(g_state.sdl_window, &width, &height) || width <= 0 ||
      height <= 0) {
    return;
  }
  NotifyPointerAt(
      static_cast<float>(width) * 0.5f, static_cast<float>(height) * 0.5f,
      static_cast<std::uint32_t>(SDL_GetMouseState(nullptr, nullptr)));
}

bool TextInputActive() {
  return g_text_input_owner != nullptr && g_text_input_owner->active();
}

void FollowOverlayEditing() {
  const std::optional<bool> editing = g_overlay_input.TakeToggle();
  if (!editing.has_value()) return;
  if (*editing) {
    for (const platform::PlatformEvent& release :
         g_overlay_input.ReleaseHeld()) {
      g_platform_event_observer.Notify(release);
    }
  }
  if (g_pointer_capture_owner != nullptr &&
      !g_pointer_capture_owner->SetOverlayEditing(*editing,
                                                  TextInputActive())) {
    fprintf(stderr, "  [input] SDL pointer capture state update failed\n");
  }
  // The game did not see the pointer move meanwhile.
  if (!*editing && (g_pointer_capture_owner == nullptr ||
                    !g_pointer_capture_owner->captured())) {
    float x = 0.0f;
    float y = 0.0f;
    SDL_GetMouseState(&x, &y);
    NotifyPointerAt(x, y, 0);
  }
}

// The render thread only records the time; listeners run here, off it.
void MaybeAnnounceFirstPresent() {
  if (g_first_present_announced ||
      g_first_present_ticks_ns.load(std::memory_order_acquire) == 0) {
    return;
  }
  g_first_present_announced = true;
  std::lock_guard<std::mutex> lock(g_first_present_listener_mutex);
  if (g_first_present_listener != nullptr) {
    g_first_present_listener(g_first_present_listener_context);
  }
}

bool PumpEvents() {
  ApplyShowWindowRequest();
  MaybeAnnounceFirstPresent();
  MaybeSynchronizeRestoredFullscreenState();
  MaybeApplyRobloxFullscreenMenuRequest();
  MaybeApplyAndroidFullscreenRequest();
  MaybeRequestResizeReadiness();
  MaybeRequestFullscreenReadiness();
  MaybeQueueInputReadinessSequence();
  if (!g_pre_text_input_pump_gate.Invoke()) {
    fprintf(stderr, "  [input] main-thread text command drain failed\n");
  }
  if (g_text_input_owner != nullptr && !g_text_input_owner->Pump()) {
    fprintf(stderr, "  [input] SDL text-input state update failed\n");
  }
  if (g_pointer_capture_owner != nullptr &&
      !g_pointer_capture_owner->Pump(g_text_input_owner != nullptr &&
                                     g_text_input_owner->active())) {
    fprintf(stderr, "  [input] SDL pointer capture state update failed\n");
  }
  if (g_virtual_input_pending.exchange(false, std::memory_order_acq_rel)) {
    std::deque<VirtualInput> virtual_input;
    {
      std::lock_guard<std::mutex> lock(g_virtual_input_mutex);
      virtual_input.swap(g_virtual_input);
    }
    for (const VirtualInput& input : virtual_input) {
      platform::PlatformEvent event{};
      event.timestamp_ns = SDL_GetTicksNS();
      if (!input.text.empty()) {
        event.payload = platform::TextInputEvent{input.text};
        g_platform_event_observer.Notify(event);
        continue;
      }
      const auto scancode = static_cast<SDL_Scancode>(input.scancode);
      const auto keycode = static_cast<uint32_t>(
          SDL_GetKeyFromScancode(scancode, SDL_KMOD_NONE, false));
      const uint32_t modifiers =
          input.ctrl ? static_cast<uint32_t>(SDL_KMOD_LCTRL) : 0U;
      event.payload = platform::KeyEvent{true, false, input.scancode, keycode,
                                         modifiers};
      g_platform_event_observer.Notify(event);
      event.payload = platform::KeyEvent{false, false, input.scancode, keycode,
                                         modifiers};
      g_platform_event_observer.Notify(event);
    }
  }
  FollowOverlayEditing();
  NotifyPointerRecenter();
  platform::PlatformEvent pending_motion{};
  bool has_pending_motion = false;

  auto flush_motion = [&]() {
    if (has_pending_motion) {
      g_platform_event_observer.Notify(pending_motion);
      has_pending_motion = false;
      pending_motion = {};
    }
  };

  // Unthrottled, the main loop polls the engine about every 100 us. Input
  // doesn't need that, and reading the display connection each pass contends
  // with the render thread.
  static uint64_t last_os_pump_ns = 0;
  const uint64_t now_ns = SDL_GetTicksNS();
  if (!EngineNeedsFastPump(now_ns) || last_os_pump_ns == 0 ||
      now_ns - last_os_pump_ns >= kProductionInputPumpIntervalNs) {
    SDL_PumpEvents();
    last_os_pump_ns = now_ns;
  }
  SDL_Event event;
  while (SDL_PeepEvents(&event, 1, SDL_GETEVENT, SDL_EVENT_FIRST,
                        SDL_EVENT_LAST) > 0) {
    if (event.type != SDL_EVENT_MOUSE_MOTION) {
      flush_motion();
    }
    if (SdlEventTraceEnabled()) {
      fprintf(stderr, "  [window] SDL event type=%u\n", event.type);
    }
    const bool is_window_event = event.type >= SDL_EVENT_WINDOW_FIRST &&
                                 event.type <= SDL_EVENT_WINDOW_LAST;
    if ((event.type == SDL_EVENT_QUIT ||
         event.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED) &&
        !ShouldIgnoreCloseRequest()) {
      g_state.quit_requested = true;
    }
    if (event.type == SDL_EVENT_KEYMAP_CHANGED ||
        event.type == SDL_EVENT_WINDOW_FOCUS_GAINED) {
      NightcapOverlayInput::NoteLetters();
    }
    if (event.type == SDL_EVENT_WINDOW_FOCUS_LOST) {
      NightcapOverlayInput::LetGo();
      if (g_pointer_capture_owner != nullptr &&
          !g_pointer_capture_owner->OnFocusLost()) {
        fprintf(stderr,
                "  [input] failed to release pointer after focus loss\n");
      }
    }
    if (event.type == SDL_EVENT_WINDOW_FOCUS_GAINED) {
      if (g_pointer_capture_owner != nullptr &&
          !g_pointer_capture_owner->OnFocusGained(
              g_text_input_owner != nullptr && g_text_input_owner->active())) {
        fprintf(stderr,
                "  [input] failed to restore pointer after focus gain\n");
      }
    }

    const bool geometry_changed = event.type == SDL_EVENT_WINDOW_MOVED ||
                                  event.type == SDL_EVENT_WINDOW_RESIZED ||
                                  event.type == SDL_EVENT_WINDOW_MAXIMIZED ||
                                  event.type == SDL_EVENT_WINDOW_RESTORED;
    const bool fullscreen_changed =
        event.type == SDL_EVENT_WINDOW_ENTER_FULLSCREEN ||
        event.type == SDL_EVENT_WINDOW_LEAVE_FULLSCREEN;
    if (geometry_changed || fullscreen_changed) {
      CaptureWindowState();
      if (fullscreen_changed) {
        g_state.persisted_window.fullscreen =
            event.type == SDL_EVENT_WINDOW_ENTER_FULLSCREEN;
      }
      MarkWindowStateDirty(fullscreen_changed);
    }

    if (g_overlay_input.Take(g_state.sdl_window, event, TextInputActive())) {
      flush_motion();
      FollowOverlayEditing();
      continue;
    }

    const bool fullscreen_shortcut = HandleFullscreenShortcut(event);
    platform::PlatformEvent platform_event;
    const bool converted =
        platform::ConvertSdlEvent(g_state.sdl_window, event, &platform_event);
    if (is_window_event && g_window_surface_lifecycle.active()) {
      int pixel_width = 0;
      int pixel_height = 0;
      SDL_GetWindowSizeInPixels(g_state.sdl_window, &pixel_width,
                                &pixel_height);
      void* observed_native_window = QueryNativeWindowHandle();
      const Status surface_status = g_window_surface_lifecycle.Observe(
          reinterpret_cast<uintptr_t>(observed_native_window),
          pixel_width > 0 ? static_cast<uint32_t>(pixel_width) : 0,
          pixel_height > 0 ? static_cast<uint32_t>(pixel_height) : 0,
          QueryWindowDpiScale());
      if (!surface_status.ok()) {
        fprintf(stderr, "  [window] surface event rejected: %s\n",
                surface_status.message().c_str());
        QuitBecause("The game window rejected a size or display change: " +
                    surface_status.message());
      } else {
        const bool fullscreen_transition =
            event.type == SDL_EVENT_WINDOW_ENTER_FULLSCREEN ||
            event.type == SDL_EVENT_WINDOW_LEAVE_FULLSCREEN;
        if (fullscreen_transition && pixel_width > 0 && pixel_height > 0) {
          const Status refresh_status = g_window_surface_lifecycle.Refresh();
          if (!refresh_status.ok()) {
            fprintf(stderr, "  [fullscreen] surface refresh rejected: %s\n",
                    refresh_status.message().c_str());
            QuitBecause("The game window could not refresh its surface after "
                        "a fullscreen change: " +
                        refresh_status.message());
          } else {
            fprintf(stderr,
                    "  [fullscreen] SDL transition committed state=%s "
                    "pixels=%dx%d\n",
                    event.type == SDL_EVENT_WINDOW_ENTER_FULLSCREEN
                        ? "fullscreen"
                        : "windowed",
                    pixel_width, pixel_height);
          }
        }
        g_state.native_window = observed_native_window;
        const WindowSurfaceSnapshot surface =
            g_window_surface_lifecycle.Snapshot();
        if (surface.available) {
          g_state.width = static_cast<int>(surface.width);
          g_state.height = static_cast<int>(surface.height);
        }
        if ((event.type == SDL_EVENT_WINDOW_RESIZED ||
             event.type == SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED ||
             event.type == SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED ||
             event.type == SDL_EVENT_WINDOW_ENTER_FULLSCREEN ||
             event.type == SDL_EVENT_WINDOW_LEAVE_FULLSCREEN) &&
            g_text_input_owner != nullptr &&
            !g_text_input_owner->OnViewportChanged()) {
          fprintf(
              stderr,
              "  [input] SDL text-input area reapply failed after resize\n");
        }
      }
    }
    if (converted && !fullscreen_shortcut) {
      if (event.type == SDL_EVENT_MOUSE_MOTION) {
        // Before coalescing, so each SDL event is traced as it arrived, and
        // before the release delta is dropped, so the trace shows it.
        static RightDragMotionTrace drag_trace;
        if (auto* motion = std::get_if<platform::MouseMotionEvent>(
                &platform_event.payload)) {
          for (const std::string& line : drag_trace.Observe(*motion)) {
            fputs(line.c_str(), stderr);
          }
          if (!motion->relative && g_pointer_capture_owner != nullptr &&
              g_pointer_capture_owner->TakeCaptureReleaseMotion(
                  platform_event.timestamp_ns / 1000000ULL,
                  motion->delta_x != 0.0f || motion->delta_y != 0.0f)) {
            motion->delta_x = 0.0f;
            motion->delta_y = 0.0f;
          }
          NightcapOverlayInput::ShowMotion(motion->delta_x, motion->delta_y);
        }
        if (!has_pending_motion) {
          pending_motion = platform_event;
          has_pending_motion = true;
        } else {
          auto* cur =
              std::get_if<platform::MouseMotionEvent>(&pending_motion.payload);
          const auto* nxt =
              std::get_if<platform::MouseMotionEvent>(&platform_event.payload);
          if (cur != nullptr && nxt != nullptr &&
              cur->relative == nxt->relative) {
            cur->delta_x += nxt->delta_x;
            cur->delta_y += nxt->delta_y;
            cur->x = nxt->x;
            cur->y = nxt->y;
            cur->buttons = nxt->buttons;
            pending_motion.timestamp_ns = platform_event.timestamp_ns;
          } else {
            flush_motion();
            pending_motion = platform_event;
            has_pending_motion = true;
          }
        }
      } else {
        g_platform_event_observer.Notify(platform_event);
      }
    }
    if (converted && !fullscreen_shortcut && event.type == SDL_EVENT_KEY_DOWN &&
        !event.key.repeat &&
        (event.key.scancode == SDL_SCANCODE_LSHIFT ||
         event.key.scancode == SDL_SCANCODE_RSHIFT) &&
        g_pointer_capture_owner != nullptr &&
        !g_pointer_capture_owner->OnShiftKeyPressed(
            g_text_input_owner != nullptr && g_text_input_owner->active())) {
      fprintf(stderr,
              "  [input] SDL shift-lock pointer capture update failed\n");
    }
    if ((event.type == SDL_EVENT_MOUSE_BUTTON_DOWN ||
         event.type == SDL_EVENT_MOUSE_BUTTON_UP) &&
        event.button.button == SDL_BUTTON_RIGHT &&
        g_pointer_capture_owner != nullptr &&
        !g_pointer_capture_owner->OnRightButton(
            event.button.down,
            g_text_input_owner != nullptr && g_text_input_owner->active(),
            window::PointerPosition{event.button.x, event.button.y})) {
      fprintf(stderr,
              "  [input] SDL right-button pointer capture update failed\n");
    }
  }
  flush_motion();
  NotifyPointerRecenter();
  MaybePersistWindowState();
  MaybeRecoverVulkanSurface();
  MaybeReportVulkanPresentStall();
  static const char* auto_exit_value =
      GetEnvNonEmpty("MOCKTAIL_AUTO_EXIT_AFTER_PRESENT_MS");
  if (!g_state.quit_requested && auto_exit_value != nullptr) {
    char* end = nullptr;
    const long delay_ms = std::strtol(auto_exit_value, &end, 10);
    const uint64_t first_present_ns =
        g_first_present_ticks_ns.load(std::memory_order_acquire);
    if (end != auto_exit_value && delay_ms > 0 && first_present_ns != 0) {
      const uint64_t elapsed_ns = SDL_GetTicksNS() - first_present_ns;
      if (elapsed_ns >= static_cast<uint64_t>(delay_ms) * 1000000ULL) {
        fprintf(stderr,
                "  [window] automatic exit requested %ld ms after first "
                "present\n",
                delay_ms);
        g_state.quit_requested = true;
      }
    }
  }
  return !g_state.quit_requested;
}

bool UnthrottledPresentationRequested() {
  const auto policy = graphics::CachedPresentModePolicy();
  return policy == graphics::PresentModePolicy::kUnthrottled ||
         policy == graphics::PresentModePolicy::kImmediate;
}

uint64_t PaceInputPump() {
  // While drawing unthrottled, RestAfterEnginePump() sets the pace; 240 Hz is
  // too coarse.
  if (!g_state.initialised || EngineNeedsFastPump(SDL_GetTicksNS())) {
    return 0;
  }
  if (__builtin_expect(SDL_HasEvents(SDL_EVENT_FIRST, SDL_EVENT_LAST), 0)) {
    return 0;
  }
  const uint64_t delay_ns =
      g_input_pump_pacer.DelayBeforeNextPump(SDL_GetTicksNS());
  if (delay_ns != 0) {
    // Not SDL_DelayPrecise: it spins the last millisecond, up to a quarter
    // of a core at 240 Hz. Input polling does not need that precision.
    SDL_DelayNS(delay_ns);
  }
  return delay_ns;
}

void Shutdown() {
  g_input_pump_pacer.Reset();
  g_pre_text_input_pump_gate.Deactivate();
  g_platform_event_observer.Deactivate();
  g_vulkan_present_progress_gate.Deactivate();
  g_vulkan_surface_recovery_gate.Deactivate();
  g_window_surface_lifecycle.Deactivate();
  g_present_lifecycle.Deactivate();
  if (!g_state.initialised) {
    g_fullscreen_request_gate.Reset();
    g_fullscreen_menu_request_gate.Reset();
    ResetPointerCaptureOwner();
    g_pointer_capture_backend.reset();
    g_text_input_owner.reset();
    g_text_input_backend.reset();
    return;
  }
  if (WindowTraceEnabled()) {
    fprintf(stderr, "  [window] Shutdown window=%p context=%p surface=%p\n",
            static_cast<void*>(g_state.sdl_window), g_state.egl_context,
            g_state.egl_surface);
  }
  (void)PersistWindowState();
  if (g_text_input_owner != nullptr) {
    g_text_input_owner->Shutdown();
  }
  if (g_pointer_capture_owner != nullptr &&
      !g_pointer_capture_owner->Shutdown()) {
    fprintf(stderr, "  [input] SDL pointer capture shutdown failed\n");
  }
  ResetPointerCaptureOwner();
  g_pointer_capture_backend.reset();
  g_text_input_owner.reset();
  g_text_input_backend.reset();
  // PresentLifecycleGate has drained every compositor call. If the render
  // context is on another thread, destroying that context releases its GL
  // resources below.
  g_gles_text_overlay.reset();
  if (!g_state.direct_vulkan && g_state.egl_context != nullptr) {
    // Drain the XR session while its EGL context still exists and is current.
    SDL_GL_MakeCurrent(g_state.sdl_window,
                       static_cast<SDL_GLContext>(g_state.egl_context));
    using Detach = void (*)(void *);
    auto detach =
        reinterpret_cast<Detach>(dlsym(RTLD_DEFAULT, "mocktail_vr_detach_egl"));
    if (detach)
      detach(g_state.egl_context);
    SDL_GL_MakeCurrent(g_state.sdl_window, nullptr);
  }
  if (!g_state.direct_vulkan && g_state.egl_context) {
    SDL_GL_DestroyContext(static_cast<SDL_GLContext>(g_state.egl_context));
    g_state.egl_context = nullptr;
  }
  if (g_state.sdl_window) {
    SDL_DestroyWindow(g_state.sdl_window);
    g_state.sdl_window = nullptr;
  }
  SDL_Quit();
  g_state.initialised = false;
  g_state.native_window = nullptr;
  g_state.egl_swap_interval = nullptr;
  g_state.min_swap_interval = 1;
  g_state.max_swap_interval = 1;
  g_state.direct_vulkan = false;
  g_state.display_refresh = {};
  g_state.input_test_sequence_queued = false;
  g_state.resize_target_logical_width = 0;
  g_state.resize_target_logical_height = 0;
  g_state.fullscreen_readiness_requested = false;
  g_state.fullscreen_readiness_return_requested = false;
  g_state.restored_fullscreen_sync_pending = false;
  g_state.fullscreen_readiness_present_baseline = 0;
  g_state.state_persistence_active = false;
  g_state.hidden_for_shutdown = false;
  g_state.state_persistence_dirty = false;
  g_state.state_persistence_change_ticks_ns = 0;
  g_state.persisted_window = {};
  g_fullscreen_request_gate.Reset();
  g_fullscreen_menu_request_gate.Reset();
  g_real_swap_count.store(0, std::memory_order_relaxed);
  g_first_present_ticks_ns.store(0, std::memory_order_relaxed);
  g_first_present_announced = false;
  g_resize_readiness_gate.reset();
}

bool RequestFullscreenFromAndroidWindowFlags(int flags, int mask) {
  return g_fullscreen_request_gate.RequestFromAndroidFlags(flags, mask);
}

bool RequestFullscreenFromRobloxMenuLog(const char* tag, const char* message) {
  return g_fullscreen_menu_request_gate.RequestFromAndroidLog(tag, message,
                                                              SDL_GetTicksNS());
}

bool SetFullscreenStateSyncCallback(FullscreenStateSyncCallback callback,
                                    void* context) {
  return g_fullscreen_state_sync.Register(callback, context);
}

void ClearFullscreenStateSyncCallback() { g_fullscreen_state_sync.Clear(); }

}  // namespace window
}  // namespace mocktail
