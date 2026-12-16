#ifndef MOCKTAIL_GRAPHICS_SWAPCHAIN_RETIREMENT_H_
#define MOCKTAIL_GRAPHICS_SWAPCHAIN_RETIREMENT_H_

#include <vulkan/vulkan.h>

#include <atomic>
#include <cstdint>
#include <mutex>
#include <optional>
#include <unordered_map>
#include <unordered_set>

namespace mocktail::graphics {

struct SwapchainShape {
  VkSwapchainCreateFlagsKHR flags = 0;
  std::uint32_t min_image_count = 0;
  VkFormat format = VK_FORMAT_UNDEFINED;
  VkColorSpaceKHR color_space = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
  VkExtent2D extent{};
  std::uint32_t array_layers = 0;
  VkImageUsageFlags usage = 0;
  VkSurfaceTransformFlagBitsKHR transform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
  VkCompositeAlphaFlagBitsKHR alpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
  VkPresentModeKHR present_mode = VK_PRESENT_MODE_FIFO_KHR;
  VkBool32 clipped = VK_FALSE;

  // None for chained or concurrent-sharing creates, which are never reused.
  static std::optional<SwapchainShape> From(const VkSwapchainCreateInfoKHR& info);
  bool operator==(const SwapchainShape& other) const;
};

struct HeldSwapchain {
  VkDevice device = VK_NULL_HANDLE;
  VkSwapchainKHR swapchain = VK_NULL_HANDLE;
  // The host surface the swapchain was created on.
  VkSurfaceKHR surface = VK_NULL_HANDLE;
  // A copy: the game's callbacks struct need not outlive its destroy call.
  bool has_allocator = false;
  VkAllocationCallbacks allocator{};
  const VkAllocationCallbacks* Allocator() const {
    return has_allocator ? &allocator : nullptr;
  }
  std::optional<SwapchainShape> reusable;
  explicit operator bool() const { return swapchain != VK_NULL_HANDLE; }
};

struct KeptSurface {
  VkInstance instance = VK_NULL_HANDLE;
  VkSurfaceKHR surface = VK_NULL_HANDLE;
  bool has_allocator = false;
  VkAllocationCallbacks allocator{};
  const VkAllocationCallbacks* Allocator() const {
    return has_allocator ? &allocator : nullptr;
  }
  explicit operator bool() const { return surface != VK_NULL_HANDLE; }
};

// The one host surface for the SDL window. NVIDIA's Wayland driver crashes on
// present once a second VkSurfaceKHR exists for the window, which Roblox makes
// on every game join, so later creates get this one back and the game's
// destroys keep it until its instance goes.
class SharedWindowSurface final {
 public:
  VkSurfaceKHR Acquire(VkInstance instance,
                       const VkAllocationCallbacks* allocator);
  void Store(VkInstance instance, VkSurfaceKHR surface,
             const VkAllocationCallbacks* allocator);
  bool Holds(VkSurfaceKHR surface);
  VkSurfaceKHR Release(VkInstance instance);

 private:
  std::mutex mutex_;
  VkInstance instance_ = VK_NULL_HANDLE;
  VkSurfaceKHR surface_ = VK_NULL_HANDLE;
};

// Keeps the driver from destroying and creating swapchains Roblox rebuilds
// unchanged. NVIDIA on X11 with PRIME blocks ~22 s in each swapchain destroy or
// retiring create. Roblox rebuilds an identical swapchain on every view change
// and destroys its swapchain and surface on every game join, so an identical
// create gets the current or the last destroyed swapchain back. Every surface
// is the one SDL window, so a swapchain may serve or retire into any surface;
// a surface the game destroys stays alive until no swapchain uses it.
class SwapchainRetirement final {
 public:
  void Enable() { enabled_.store(true, std::memory_order_relaxed); }
  bool Enabled() const { return enabled_.load(std::memory_order_relaxed); }
  void Created(VkSwapchainKHR swapchain, VkSurfaceKHR surface,
               VkSwapchainKHR old_swapchain, VkDevice device = VK_NULL_HANDLE,
               const std::optional<SwapchainShape>& shape = std::nullopt);
  VkSwapchainKHR Reuse(VkDevice device, VkSwapchainKHR old_swapchain,
                       const SwapchainShape& shape);
  // True when the game still holds another copy of a reused swapchain, so its
  // destroy must not reach the driver.
  bool DropReference(VkSwapchainKHR swapchain);
  void NoteAcquired(VkSwapchainKHR swapchain, std::uint32_t image_index);
  void NotePresented(VkSwapchainKHR swapchain, std::uint32_t image_index);
  void NoteResult(VkSwapchainKHR swapchain, VkResult result);
  // A failed create still retires its oldSwapchain.
  void Retired(VkSwapchainKHR old_swapchain);
  // Returns what to destroy now; the last live swapchain is held instead.
  HeldSwapchain Destroyed(VkDevice device, VkSwapchainKHR swapchain,
                          const VkAllocationCallbacks* allocator);
  HeldSwapchain TakeForCreate(VkDevice device, VkSwapchainKHR* old_swapchain);
  HeldSwapchain ReleaseIfDevice(VkDevice device);
  HeldSwapchain Release();
  // True when a swapchain still uses `surface`, so its host destroy waits.
  bool SurfaceDestroyed(VkSurfaceKHR surface, VkInstance instance,
                        const VkAllocationCallbacks* allocator);
  // Call once a swapchain on `surface` goes to the driver for destroy; returns
  // the surface when the game destroyed it and nothing else uses it.
  KeptSurface SwapchainGone(VkSurfaceKHR surface);

 private:
  struct Live {
    VkSurfaceKHR surface = VK_NULL_HANDLE;
    VkDevice device = VK_NULL_HANDLE;
    std::optional<SwapchainShape> shape;
    int references = 1;
    std::uint64_t acquired = 0;
    bool stale = false;
    bool Reusable() const { return shape.has_value() && acquired == 0 && !stale; }
  };
  struct SurfaceUse {
    int swapchains = 0;
    bool destroyed = false;
    KeptSurface kept;
  };
  std::mutex mutex_;
  std::unordered_map<VkSwapchainKHR, Live> live_;
  std::unordered_set<VkSwapchainKHR> retired_;
  std::unordered_map<VkSurfaceKHR, SurfaceUse> surfaces_;
  HeldSwapchain held_;
  std::atomic<bool> enabled_{false};
};

}  // namespace mocktail::graphics

#endif
