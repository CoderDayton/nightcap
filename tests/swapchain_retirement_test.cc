#include "mocktail/graphics/swapchain_retirement.h"

#include <gtest/gtest.h>
#include <vulkan/vulkan.h>

#include <cstdint>

namespace {

using mocktail::graphics::HeldSwapchain;
using mocktail::graphics::SwapchainRetirement;

template <typename Handle>
Handle Fake(std::uintptr_t value) {
  return reinterpret_cast<Handle>(value);
}

const VkDevice kDevice = Fake<VkDevice>(0x10);
const VkDevice kOtherDevice = Fake<VkDevice>(0x11);
const VkSurfaceKHR kSurface = Fake<VkSurfaceKHR>(0x20);
const VkSurfaceKHR kOtherSurface = Fake<VkSurfaceKHR>(0x21);
const VkSwapchainKHR kFirst = Fake<VkSwapchainKHR>(0x30);
const VkSwapchainKHR kSecond = Fake<VkSwapchainKHR>(0x31);

TEST(SwapchainRetirementTest, StaysOffUntilEnabled) {
  SwapchainRetirement retirement;
  EXPECT_FALSE(retirement.Enabled());
  retirement.Enable();
  EXPECT_TRUE(retirement.Enabled());
}

TEST(SwapchainRetirementTest, ForgetsASwapchainDestroyedInPlace) {
  SwapchainRetirement retirement;
  retirement.Created(kFirst, kSurface, VK_NULL_HANDLE);
  retirement.Created(kSecond, kSurface, kFirst);
  retirement.Forget(kFirst);

  EXPECT_FALSE(retirement.Destroyed(kDevice, kFirst, nullptr));
  EXPECT_EQ(retirement.Release().surface, VK_NULL_HANDLE);
}

TEST(SwapchainRetirementTest, HoldsALiveSwapchainUntilTheNextCreateRetiresIt) {
  SwapchainRetirement retirement;
  retirement.Created(kFirst, kSurface, VK_NULL_HANDLE);

  EXPECT_FALSE(retirement.Destroyed(kDevice, kFirst, nullptr));

  VkSwapchainKHR old_swapchain = VK_NULL_HANDLE;
  const HeldSwapchain held =
      retirement.TakeForCreate(kDevice, kSurface, &old_swapchain);
  EXPECT_EQ(old_swapchain, kFirst);
  EXPECT_EQ(held.swapchain, kFirst);
  EXPECT_EQ(held.surface, kSurface);
  EXPECT_FALSE(retirement.Release());
}

TEST(SwapchainRetirementTest, DestroysASwapchainTheGameAlreadyRetired) {
  SwapchainRetirement retirement;
  retirement.Created(kFirst, kSurface, VK_NULL_HANDLE);
  retirement.Created(kSecond, kSurface, kFirst);

  const HeldSwapchain now = retirement.Destroyed(kDevice, kFirst, nullptr);
  EXPECT_EQ(now.swapchain, kFirst);
  EXPECT_FALSE(retirement.Release());
}

TEST(SwapchainRetirementTest, KeepsTheGamesOwnOldSwapchain) {
  SwapchainRetirement retirement;
  retirement.Created(kFirst, kSurface, VK_NULL_HANDLE);
  EXPECT_FALSE(retirement.Destroyed(kDevice, kFirst, nullptr));

  VkSwapchainKHR old_swapchain = kSecond;
  const HeldSwapchain held =
      retirement.TakeForCreate(kDevice, kSurface, &old_swapchain);
  EXPECT_EQ(old_swapchain, kSecond);
  EXPECT_EQ(held.swapchain, kFirst);
}

TEST(SwapchainRetirementTest, DoesNotRetireIntoAnotherDevice) {
  SwapchainRetirement retirement;
  retirement.Created(kFirst, kSurface, VK_NULL_HANDLE);
  EXPECT_FALSE(retirement.Destroyed(kDevice, kFirst, nullptr));

  VkSwapchainKHR old_swapchain = VK_NULL_HANDLE;
  const HeldSwapchain held =
      retirement.TakeForCreate(kOtherDevice, kSurface, &old_swapchain);
  EXPECT_EQ(old_swapchain, VK_NULL_HANDLE);
  EXPECT_EQ(held.swapchain, kFirst);
}

TEST(SwapchainRetirementTest, DoesNotRetireIntoAnotherSurface) {
  SwapchainRetirement retirement;
  retirement.Created(kFirst, kSurface, VK_NULL_HANDLE);
  EXPECT_FALSE(retirement.Destroyed(kDevice, kFirst, nullptr));

  VkSwapchainKHR old_swapchain = VK_NULL_HANDLE;
  const HeldSwapchain held =
      retirement.TakeForCreate(kDevice, kOtherSurface, &old_swapchain);
  EXPECT_EQ(old_swapchain, VK_NULL_HANDLE);
  EXPECT_EQ(held.swapchain, kFirst);
}

TEST(SwapchainRetirementTest, DestroysASwapchainRetiredByAFailedCreate) {
  SwapchainRetirement retirement;
  retirement.Created(kFirst, kSurface, VK_NULL_HANDLE);
  retirement.Retired(kFirst);

  EXPECT_EQ(retirement.Destroyed(kDevice, kFirst, nullptr).swapchain, kFirst);
  EXPECT_FALSE(retirement.Release());
}

TEST(SwapchainRetirementTest, CopiesTheAllocator) {
  SwapchainRetirement retirement;
  retirement.Created(kFirst, kSurface, VK_NULL_HANDLE);
  int user_data = 0;
  {
    VkAllocationCallbacks callbacks{};
    callbacks.pUserData = &user_data;
    EXPECT_FALSE(retirement.Destroyed(kDevice, kFirst, &callbacks));
  }
  const HeldSwapchain held = retirement.Release();
  ASSERT_NE(held.Allocator(), nullptr);
  EXPECT_EQ(held.Allocator()->pUserData, &user_data);
  EXPECT_EQ(HeldSwapchain{}.Allocator(), nullptr);
}

TEST(SwapchainRetirementTest, HoldsOnlyTheLatestSwapchain) {
  SwapchainRetirement retirement;
  retirement.Created(kFirst, kSurface, VK_NULL_HANDLE);
  retirement.Created(kSecond, kOtherSurface, VK_NULL_HANDLE);
  EXPECT_FALSE(retirement.Destroyed(kDevice, kFirst, nullptr));

  const HeldSwapchain released = retirement.Destroyed(kDevice, kSecond, nullptr);
  EXPECT_EQ(released.swapchain, kFirst);
  EXPECT_EQ(retirement.Release().swapchain, kSecond);
}

TEST(SwapchainRetirementTest, ReleasesWhenItsSurfaceOrDeviceGoes) {
  SwapchainRetirement retirement;
  retirement.Created(kFirst, kSurface, VK_NULL_HANDLE);
  EXPECT_FALSE(retirement.Destroyed(kDevice, kFirst, nullptr));

  EXPECT_FALSE(retirement.ReleaseIfSurface(kOtherSurface));
  EXPECT_FALSE(retirement.ReleaseIfDevice(kOtherDevice));
  EXPECT_EQ(retirement.ReleaseIfSurface(kSurface).swapchain, kFirst);

  retirement.Created(kSecond, kSurface, VK_NULL_HANDLE);
  EXPECT_FALSE(retirement.Destroyed(kDevice, kSecond, nullptr));
  EXPECT_EQ(retirement.ReleaseIfDevice(kDevice).swapchain, kSecond);
  EXPECT_FALSE(retirement.Release());
}

const VkInstance kInstance = Fake<VkInstance>(0x40);

// Roblox rebuilds its surface on the kept device. The held swapchain still
// owns the window, so it keeps its surface and retires into the new one.
TEST(SwapchainRetirementTest, KeepsAHeldSwapchainsSurfaceForTheNextSurface) {
  SwapchainRetirement retirement;
  retirement.Created(kFirst, kSurface, VK_NULL_HANDLE);
  EXPECT_FALSE(retirement.Destroyed(kDevice, kFirst, nullptr));

  EXPECT_FALSE(retirement.DeferSurfaceDestroy(kOtherSurface, kInstance, nullptr));
  int user_data = 0;
  {
    VkAllocationCallbacks callbacks{};
    callbacks.pUserData = &user_data;
    EXPECT_TRUE(retirement.DeferSurfaceDestroy(kSurface, kInstance, &callbacks));
  }

  VkSwapchainKHR old_swapchain = VK_NULL_HANDLE;
  const HeldSwapchain held =
      retirement.TakeForCreate(kDevice, kOtherSurface, &old_swapchain);
  EXPECT_EQ(old_swapchain, kFirst);
  EXPECT_EQ(held.swapchain, kFirst);
  EXPECT_TRUE(held.surface_destroy_deferred);
  EXPECT_EQ(held.surface, kSurface);
  EXPECT_EQ(held.instance, kInstance);
  ASSERT_NE(held.SurfaceAllocator(), nullptr);
  EXPECT_EQ(held.SurfaceAllocator()->pUserData, &user_data);
  EXPECT_FALSE(retirement.Release());
}

TEST(SwapchainRetirementTest, AKeptSurfaceStillNeverRetiresIntoAnotherDevice) {
  SwapchainRetirement retirement;
  retirement.Created(kFirst, kSurface, VK_NULL_HANDLE);
  EXPECT_FALSE(retirement.Destroyed(kDevice, kFirst, nullptr));
  EXPECT_TRUE(retirement.DeferSurfaceDestroy(kSurface, kInstance, nullptr));

  VkSwapchainKHR old_swapchain = VK_NULL_HANDLE;
  const HeldSwapchain held =
      retirement.TakeForCreate(kOtherDevice, kOtherSurface, &old_swapchain);
  EXPECT_EQ(old_swapchain, VK_NULL_HANDLE);
  EXPECT_EQ(held.swapchain, kFirst);
  EXPECT_TRUE(held.surface_destroy_deferred);
}

TEST(SwapchainRetirementTest, ReleasingTheDeviceReturnsTheKeptSurface) {
  SwapchainRetirement retirement;
  retirement.Created(kFirst, kSurface, VK_NULL_HANDLE);
  EXPECT_FALSE(retirement.Destroyed(kDevice, kFirst, nullptr));
  EXPECT_TRUE(retirement.DeferSurfaceDestroy(kSurface, kInstance, nullptr));

  const HeldSwapchain held = retirement.ReleaseIfDevice(kDevice);
  EXPECT_EQ(held.swapchain, kFirst);
  EXPECT_TRUE(held.surface_destroy_deferred);
  EXPECT_EQ(held.SurfaceAllocator(), nullptr);
}

}  // namespace
