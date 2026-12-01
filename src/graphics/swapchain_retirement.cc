#include "mocktail/graphics/swapchain_retirement.h"

#include <utility>

namespace mocktail::graphics {

void SwapchainRetirement::Created(VkSwapchainKHR swapchain,
                                  VkSurfaceKHR surface,
                                  VkSwapchainKHR old_swapchain) {
  std::lock_guard<std::mutex> lock(mutex_);
  surfaces_[swapchain] = surface;
  if (old_swapchain != VK_NULL_HANDLE) {
    retired_.insert(old_swapchain);
  }
}

void SwapchainRetirement::Retired(VkSwapchainKHR old_swapchain) {
  if (old_swapchain == VK_NULL_HANDLE) {
    return;
  }
  std::lock_guard<std::mutex> lock(mutex_);
  retired_.insert(old_swapchain);
}

void SwapchainRetirement::Forget(VkSwapchainKHR swapchain) {
  std::lock_guard<std::mutex> lock(mutex_);
  surfaces_.erase(swapchain);
  retired_.erase(swapchain);
}

HeldSwapchain SwapchainRetirement::Destroyed(
    VkDevice device, VkSwapchainKHR swapchain,
    const VkAllocationCallbacks* allocator) {
  std::lock_guard<std::mutex> lock(mutex_);
  HeldSwapchain destroyed;
  destroyed.device = device;
  destroyed.swapchain = swapchain;
  if (allocator != nullptr) {
    destroyed.has_allocator = true;
    destroyed.allocator = *allocator;
  }
  if (const auto found = surfaces_.find(swapchain); found != surfaces_.end()) {
    destroyed.surface = found->second;
    surfaces_.erase(found);
  }
  if (retired_.erase(swapchain) != 0) {
    return destroyed;
  }
  return std::exchange(held_, destroyed);
}

HeldSwapchain SwapchainRetirement::TakeForCreate(VkDevice device,
                                                 VkSurfaceKHR surface,
                                                 VkSwapchainKHR* old_swapchain) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (held_ && held_.device == device &&
      (held_.surface == surface || held_.surface_destroy_deferred) &&
      old_swapchain != nullptr &&
      *old_swapchain == VK_NULL_HANDLE) {
    *old_swapchain = held_.swapchain;
  }
  return std::exchange(held_, HeldSwapchain{});
}

bool SwapchainRetirement::DeferSurfaceDestroy(
    VkSurfaceKHR surface, VkInstance instance,
    const VkAllocationCallbacks* allocator) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (!held_ || held_.surface != surface || held_.surface_destroy_deferred) {
    return false;
  }
  held_.surface_destroy_deferred = true;
  held_.instance = instance;
  held_.has_surface_allocator = allocator != nullptr;
  if (allocator != nullptr) {
    held_.surface_allocator = *allocator;
  }
  return true;
}

HeldSwapchain SwapchainRetirement::ReleaseIfSurface(VkSurfaceKHR surface) {
  std::lock_guard<std::mutex> lock(mutex_);
  return held_.surface == surface && !held_.surface_destroy_deferred
             ? std::exchange(held_, HeldSwapchain{})
             : HeldSwapchain{};
}

HeldSwapchain SwapchainRetirement::ReleaseIfDevice(VkDevice device) {
  std::lock_guard<std::mutex> lock(mutex_);
  return held_.device == device ? std::exchange(held_, HeldSwapchain{})
                                : HeldSwapchain{};
}

HeldSwapchain SwapchainRetirement::Release() {
  std::lock_guard<std::mutex> lock(mutex_);
  return std::exchange(held_, HeldSwapchain{});
}

}  // namespace mocktail::graphics
