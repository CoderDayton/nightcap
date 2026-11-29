#ifndef MOCKTAIL_GRAPHICS_SWAPCHAIN_RETIREMENT_H_
#define MOCKTAIL_GRAPHICS_SWAPCHAIN_RETIREMENT_H_

#include <vulkan/vulkan.h>

#include <atomic>
#include <mutex>
#include <unordered_map>
#include <unordered_set>

namespace mocktail::graphics {

struct HeldSwapchain {
  VkDevice device = VK_NULL_HANDLE;
  VkSwapchainKHR swapchain = VK_NULL_HANDLE;
  VkSurfaceKHR surface = VK_NULL_HANDLE;
  // A copy: the game's callbacks struct need not outlive its destroy call.
  bool has_allocator = false;
  VkAllocationCallbacks allocator{};
  const VkAllocationCallbacks* Allocator() const {
    return has_allocator ? &allocator : nullptr;
  }
  // The game destroyed `surface` while this swapchain still owned the window;
  // the host surface is destroyed after the swapchain.
  bool surface_destroy_deferred = false;
  VkInstance instance = VK_NULL_HANDLE;
  bool has_surface_allocator = false;
  VkAllocationCallbacks surface_allocator{};
  const VkAllocationCallbacks* SurfaceAllocator() const {
    return has_surface_allocator ? &surface_allocator : nullptr;
  }
  explicit operator bool() const { return swapchain != VK_NULL_HANDLE; }
};

// Decides when a destroyed swapchain may go to the background worker. NVIDIA's
// X11 driver can block ~22 s in vkDestroySwapchainKHR. A swapchain the game
// destroys while it still owns the window is held and passed as oldSwapchain
// to the next create, so the window is free while the worker destroys it.
// If the game also destroys its surface, it may retire into any new surface on
// that device, since every surface maps to the one window.
// Off until Enable(), so drivers that destroy promptly keep the old path.
class SwapchainRetirement final {
 public:
  void Enable() { enabled_.store(true, std::memory_order_relaxed); }
  bool Enabled() const { return enabled_.load(std::memory_order_relaxed); }
  // Drops the bookkeeping for a swapchain destroyed in place.
  void Forget(VkSwapchainKHR swapchain);
  void Created(VkSwapchainKHR swapchain, VkSurfaceKHR surface,
               VkSwapchainKHR old_swapchain);
  // A failed create still retires its oldSwapchain.
  void Retired(VkSwapchainKHR old_swapchain);
  // Returns what to destroy now; a swapchain still owning the window is held.
  HeldSwapchain Destroyed(VkDevice device, VkSwapchainKHR swapchain,
                          const VkAllocationCallbacks* allocator);
  HeldSwapchain TakeForCreate(VkDevice device, VkSurfaceKHR surface,
                              VkSwapchainKHR* old_swapchain);
  // True when `surface` belongs to the held swapchain and must outlive it.
  bool DeferSurfaceDestroy(VkSurfaceKHR surface, VkInstance instance,
                           const VkAllocationCallbacks* allocator);
  HeldSwapchain ReleaseIfSurface(VkSurfaceKHR surface);
  HeldSwapchain ReleaseIfDevice(VkDevice device);
  HeldSwapchain Release();

 private:
  std::mutex mutex_;
  std::unordered_map<VkSwapchainKHR, VkSurfaceKHR> surfaces_;
  std::unordered_set<VkSwapchainKHR> retired_;
  HeldSwapchain held_;
  std::atomic<bool> enabled_{false};
};

}  // namespace mocktail::graphics

#endif
