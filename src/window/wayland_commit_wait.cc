#include "window/wayland_commit_wait.h"

#include <SDL3/SDL_video.h>
#include <dlfcn.h>
#include <poll.h>

#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <type_traits>

namespace mocktail {
namespace window {
namespace {

using Clock = std::chrono::steady_clock;

// Core protocol request numbers from wayland.xml.
constexpr std::uint32_t kDisplayGetRegistry = 1;
constexpr std::uint32_t kSurfaceFrame = 3;
constexpr std::uint32_t kSurfaceCommit = 6;

// libwayland-client is loaded by SDL, not linked, so it is looked up here too.
struct WaylandApi {
  void* (*create_queue)(void*) = nullptr;
  void (*destroy_queue)(void*) = nullptr;
  int (*roundtrip_queue)(void*, void*) = nullptr;
  int (*prepare_read_queue)(void*, void*) = nullptr;
  int (*read_events)(void*) = nullptr;
  void (*cancel_read)(void*) = nullptr;
  int (*dispatch_queue_pending)(void*, void*) = nullptr;
  int (*flush)(void*) = nullptr;
  int (*get_fd)(void*) = nullptr;
  void* (*create_wrapper)(void*) = nullptr;
  void (*destroy_wrapper)(void*) = nullptr;
  void (*set_queue)(void*, void*) = nullptr;
  void* (*marshal)(void*, std::uint32_t, const void*, std::uint32_t,
                   std::uint32_t, ...) = nullptr;
  int (*add_listener)(void*, void (**)(void), void*) = nullptr;
  void (*destroy_proxy)(void*) = nullptr;
  std::uint32_t (*get_version)(void*) = nullptr;
  const void* callback_interface = nullptr;
  const void* registry_interface = nullptr;
  bool loaded = false;
};

const WaylandApi& LoadWaylandApi() {
  static const WaylandApi api = [] {
    WaylandApi loaded;
    void* library = dlopen("libwayland-client.so.0", RTLD_NOW | RTLD_LOCAL);
    if (library == nullptr) {
      return loaded;
    }
    bool complete = true;
    const auto find = [&](auto& target, const char* name) {
      target = reinterpret_cast<std::remove_reference_t<decltype(target)>>(
          dlsym(library, name));
      complete = complete && target != nullptr;
    };
    find(loaded.create_queue, "wl_display_create_queue");
    find(loaded.destroy_queue, "wl_event_queue_destroy");
    find(loaded.roundtrip_queue, "wl_display_roundtrip_queue");
    find(loaded.prepare_read_queue, "wl_display_prepare_read_queue");
    find(loaded.read_events, "wl_display_read_events");
    find(loaded.cancel_read, "wl_display_cancel_read");
    find(loaded.dispatch_queue_pending, "wl_display_dispatch_queue_pending");
    find(loaded.flush, "wl_display_flush");
    find(loaded.get_fd, "wl_display_get_fd");
    find(loaded.create_wrapper, "wl_proxy_create_wrapper");
    find(loaded.destroy_wrapper, "wl_proxy_wrapper_destroy");
    find(loaded.set_queue, "wl_proxy_set_queue");
    find(loaded.marshal, "wl_proxy_marshal_flags");
    find(loaded.add_listener, "wl_proxy_add_listener");
    find(loaded.destroy_proxy, "wl_proxy_destroy");
    find(loaded.get_version, "wl_proxy_get_version");
    find(loaded.callback_interface, "wl_callback_interface");
    find(loaded.registry_interface, "wl_registry_interface");
    loaded.loaded = complete;
    return loaded;
  }();
  return api;
}

void OnGlobal(void* data, void*, std::uint32_t, const char* interface,
              std::uint32_t) {
  if (std::strcmp(interface, "wp_pointer_warp_v1") == 0) {
    *static_cast<bool*>(data) = true;
  }
}

void OnGlobalRemove(void*, void*, std::uint32_t) {}

void OnFrameDone(void* data, void*, std::uint32_t) {
  *static_cast<bool*>(data) = true;
}

bool CompositorWarpsPointer(const WaylandApi& api, void* display) {
  void* queue = api.create_queue(display);
  void* wrapper = queue != nullptr ? api.create_wrapper(display) : nullptr;
  bool found = false;
  if (wrapper != nullptr) {
    api.set_queue(wrapper, queue);
    void* registry =
        api.marshal(wrapper, kDisplayGetRegistry, api.registry_interface,
                    api.get_version(wrapper), 0, nullptr);
    if (registry != nullptr) {
      static void (*listener[])(void) = {
          reinterpret_cast<void (*)(void)>(OnGlobal),
          reinterpret_cast<void (*)(void)>(OnGlobalRemove)};
      api.add_listener(registry, listener, &found);
      api.roundtrip_queue(display, queue);
      api.destroy_proxy(registry);
    }
    api.destroy_wrapper(wrapper);
  }
  if (queue != nullptr) {
    api.destroy_queue(queue);
  }
  return found;
}

// Reads events until `done` or the deadline. False on a connection error.
bool DispatchUntil(const WaylandApi& api, void* display, void* queue,
                   const bool& done, Clock::time_point deadline) {
  while (!done) {
    while (api.prepare_read_queue(display, queue) != 0) {
      if (api.dispatch_queue_pending(display, queue) < 0) {
        return false;
      }
    }
    if (done) {
      api.cancel_read(display);
      return true;
    }
    api.flush(display);
    const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(
        deadline - Clock::now());
    pollfd readable{api.get_fd(display), POLLIN, 0};
    const int ready =
        left.count() > 0
            ? poll(&readable, 1, static_cast<int>(left.count()))
            : 0;
    if (ready <= 0) {
      api.cancel_read(display);
      if (ready < 0 && errno == EINTR) {
        continue;
      }
      return ready == 0;
    }
    if (api.read_events(display) < 0 ||
        api.dispatch_queue_pending(display, queue) < 0) {
      return false;
    }
  }
  return true;
}

}  // namespace

bool NightcapRunsOnNiri() {
  static const bool niri = [] {
    const char* desktop = std::getenv("XDG_CURRENT_DESKTOP");
    return std::getenv("NIRI_SOCKET") != nullptr ||
           (desktop != nullptr && std::strstr(desktop, "niri") != nullptr);
  }();
  return niri;
}

void NightcapWaitForSurfaceCommits(SDL_Window* window,
                                   std::chrono::milliseconds timeout) {
  const SDL_PropertiesID properties = SDL_GetWindowProperties(window);
  void* display = SDL_GetPointerProperty(
      properties, SDL_PROP_WINDOW_WAYLAND_DISPLAY_POINTER, nullptr);
  void* surface = SDL_GetPointerProperty(
      properties, SDL_PROP_WINDOW_WAYLAND_SURFACE_POINTER, nullptr);
  if (display == nullptr || surface == nullptr) {
    return;
  }
  const WaylandApi& api = LoadWaylandApi();
  if (!api.loaded) {
    return;
  }
  static const bool warps_pointer = CompositorWarpsPointer(api, display);
  if (warps_pointer) {
    return;
  }

  const Clock::time_point start = Clock::now();
  void* queue = api.create_queue(display);
  void* wrapper = queue != nullptr ? api.create_wrapper(surface) : nullptr;
  bool done = false;
  if (wrapper != nullptr) {
    api.set_queue(wrapper, queue);
    const std::uint32_t version = api.get_version(wrapper);
    void* callback = api.marshal(wrapper, kSurfaceFrame,
                                 api.callback_interface, version, 0, nullptr);
    if (callback != nullptr) {
      static void (*listener[])(void) = {
          reinterpret_cast<void (*)(void)>(OnFrameDone)};
      api.add_listener(callback, listener, &done);
      api.marshal(wrapper, kSurfaceCommit, nullptr, version, 0);
      DispatchUntil(api, display, queue, done, start + timeout);
      api.destroy_proxy(callback);
    }
    api.destroy_wrapper(wrapper);
  }
  if (queue != nullptr) {
    api.destroy_queue(queue);
  }
  std::fprintf(stderr, "[cursor] waited %.1f ms for frames before centering%s\n",
               std::chrono::duration<double, std::milli>(Clock::now() - start)
                   .count(),
               done ? "" : " (gave up)");
}

}  // namespace window
}  // namespace mocktail
