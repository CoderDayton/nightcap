#include "mocktail/graphics/swapchain_retirement.h"

#include <gtest/gtest.h>
#include <vulkan/vulkan.h>

#include <cstdint>

namespace {

using mocktail::graphics::HeldSwapchain;
using mocktail::graphics::KeptSurface;
using mocktail::graphics::SharedWindowSurface;
using mocktail::graphics::SwapchainRetirement;
using mocktail::graphics::SwapchainShape;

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
const VkInstance kInstance = Fake<VkInstance>(0x40);

SwapchainShape Shape(std::uint32_t width = 1001, std::uint32_t height = 850) {
  VkSwapchainCreateInfoKHR info{};
  info.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR;
  info.minImageCount = 5;
  info.imageFormat = VK_FORMAT_B8G8R8A8_UNORM;
  info.imageExtent = {width, height};
  info.imageArrayLayers = 1;
  info.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
  info.presentMode = VK_PRESENT_MODE_IMMEDIATE_KHR;
  return *SwapchainShape::From(info);
}

TEST(SwapchainRetirementTest, StaysOffUntilEnabled) {
  SwapchainRetirement retirement;
  EXPECT_FALSE(retirement.Enabled());
  retirement.Enable();
  EXPECT_TRUE(retirement.Enabled());
}

TEST(SwapchainRetirementTest, HoldsALiveSwapchainUntilTheNextCreateRetiresIt) {
  SwapchainRetirement retirement;
  retirement.Created(kFirst, kSurface, VK_NULL_HANDLE);

  EXPECT_FALSE(retirement.Destroyed(kDevice, kFirst, nullptr));

  VkSwapchainKHR old_swapchain = VK_NULL_HANDLE;
  const HeldSwapchain held = retirement.TakeForCreate(kDevice, &old_swapchain);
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
  EXPECT_FALSE(now.reusable);
  EXPECT_FALSE(retirement.Release());
}

TEST(SwapchainRetirementTest, KeepsTheGamesOwnOldSwapchain) {
  SwapchainRetirement retirement;
  retirement.Created(kFirst, kSurface, VK_NULL_HANDLE);
  EXPECT_FALSE(retirement.Destroyed(kDevice, kFirst, nullptr));

  VkSwapchainKHR old_swapchain = kSecond;
  const HeldSwapchain held = retirement.TakeForCreate(kDevice, &old_swapchain);
  EXPECT_EQ(old_swapchain, kSecond);
  EXPECT_EQ(held.swapchain, kFirst);
}

TEST(SwapchainRetirementTest, DoesNotRetireIntoAnotherDevice) {
  SwapchainRetirement retirement;
  retirement.Created(kFirst, kSurface, VK_NULL_HANDLE);
  EXPECT_FALSE(retirement.Destroyed(kDevice, kFirst, nullptr));

  VkSwapchainKHR old_swapchain = VK_NULL_HANDLE;
  const HeldSwapchain held =
      retirement.TakeForCreate(kOtherDevice, &old_swapchain);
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

TEST(SwapchainRetirementTest, ReleasesTheHeldSwapchainWithItsDevice) {
  SwapchainRetirement retirement;
  retirement.Created(kFirst, kSurface, VK_NULL_HANDLE);
  EXPECT_FALSE(retirement.Destroyed(kDevice, kFirst, nullptr));

  EXPECT_FALSE(retirement.ReleaseIfDevice(kOtherDevice));
  EXPECT_EQ(retirement.ReleaseIfDevice(kDevice).swapchain, kFirst);
  EXPECT_FALSE(retirement.Release());
}

TEST(SurfaceLifetimeTest, ASurfaceWithoutSwapchainsIsDestroyedAtOnce) {
  SwapchainRetirement retirement;
  EXPECT_FALSE(retirement.SurfaceDestroyed(kSurface, kInstance, nullptr));
}

TEST(SurfaceLifetimeTest, ASurfaceOutlivesItsLastSwapchain) {
  SwapchainRetirement retirement;
  retirement.Created(kFirst, kSurface, VK_NULL_HANDLE);
  EXPECT_FALSE(retirement.Destroyed(kDevice, kFirst, nullptr));
  int user_data = 0;
  {
    VkAllocationCallbacks callbacks{};
    callbacks.pUserData = &user_data;
    EXPECT_TRUE(retirement.SurfaceDestroyed(kSurface, kInstance, &callbacks));
  }

  const HeldSwapchain held = retirement.Release();
  ASSERT_EQ(held.swapchain, kFirst);
  const KeptSurface kept = retirement.SwapchainGone(held.surface);
  EXPECT_EQ(kept.surface, kSurface);
  EXPECT_EQ(kept.instance, kInstance);
  ASSERT_NE(kept.Allocator(), nullptr);
  EXPECT_EQ(kept.Allocator()->pUserData, &user_data);
  EXPECT_FALSE(retirement.SwapchainGone(kSurface));
}

TEST(SurfaceLifetimeTest, ASurfaceTheGameStillHasIsNotDestroyed) {
  SwapchainRetirement retirement;
  retirement.Created(kFirst, kSurface, VK_NULL_HANDLE);
  EXPECT_FALSE(retirement.SwapchainGone(kSurface));
  EXPECT_FALSE(retirement.SurfaceDestroyed(kSurface, kInstance, nullptr));
}

TEST(SurfaceLifetimeTest, ASurfaceWaitsForEverySwapchainOnIt) {
  SwapchainRetirement retirement;
  retirement.Created(kFirst, kSurface, VK_NULL_HANDLE);
  retirement.Created(kSecond, kSurface, kFirst);
  EXPECT_TRUE(retirement.SurfaceDestroyed(kSurface, kInstance, nullptr));
  EXPECT_FALSE(retirement.SwapchainGone(kSurface));
  EXPECT_EQ(retirement.SwapchainGone(kSurface).surface, kSurface);
}

// NVIDIA's Wayland driver crashes on present once a second VkSurfaceKHR exists
// for the window, so every game surface is the one host surface.
TEST(SharedWindowSurfaceTest, EveryCreateGetsTheFirstSurfaceBack) {
  SharedWindowSurface shared;
  EXPECT_EQ(shared.Acquire(kInstance, nullptr), VK_NULL_HANDLE);
  shared.Store(kInstance, kSurface, nullptr);
  EXPECT_EQ(shared.Acquire(kInstance, nullptr), kSurface);
  EXPECT_EQ(shared.Acquire(kInstance, nullptr), kSurface);
}

TEST(SharedWindowSurfaceTest, TheGamesDestroyKeepsIt) {
  SharedWindowSurface shared;
  shared.Store(kInstance, kSurface, nullptr);
  EXPECT_TRUE(shared.Holds(kSurface));
  EXPECT_FALSE(shared.Holds(kOtherSurface));
  EXPECT_EQ(shared.Acquire(kInstance, nullptr), kSurface);
}

TEST(SharedWindowSurfaceTest, ItGoesWithItsInstance) {
  SharedWindowSurface shared;
  shared.Store(kInstance, kSurface, nullptr);
  EXPECT_EQ(shared.Release(Fake<VkInstance>(0x41)), VK_NULL_HANDLE);
  EXPECT_EQ(shared.Release(kInstance), kSurface);
  EXPECT_FALSE(shared.Holds(kSurface));
  EXPECT_EQ(shared.Acquire(kInstance, nullptr), VK_NULL_HANDLE);
}

TEST(SharedWindowSurfaceTest, OnlyOneInstanceAndNoCustomAllocator) {
  SharedWindowSurface shared;
  VkAllocationCallbacks callbacks{};
  shared.Store(kInstance, kSurface, &callbacks);
  EXPECT_EQ(shared.Acquire(kInstance, nullptr), VK_NULL_HANDLE);

  shared.Store(kInstance, kSurface, nullptr);
  shared.Store(Fake<VkInstance>(0x41), kOtherSurface, nullptr);
  EXPECT_EQ(shared.Acquire(Fake<VkInstance>(0x41), nullptr), VK_NULL_HANDLE);
  EXPECT_EQ(shared.Acquire(kInstance, &callbacks), VK_NULL_HANDLE);
  EXPECT_EQ(shared.Acquire(kInstance, nullptr), kSurface);
}

TEST(SwapchainShapeTest, ChainedOrSharedCreatesAreNeverReused) {
  VkSwapchainCreateInfoKHR info{};
  info.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR;
  EXPECT_TRUE(SwapchainShape::From(info).has_value());
  VkImageFormatListCreateInfo list{};
  list.sType = VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO;
  info.pNext = &list;
  EXPECT_FALSE(SwapchainShape::From(info).has_value());
  info.pNext = nullptr;
  info.imageSharingMode = VK_SHARING_MODE_CONCURRENT;
  EXPECT_FALSE(SwapchainShape::From(info).has_value());
}

// Roblox's same-size rebuild: create(old = S) with identical parameters, then
// destroy(S).
TEST(SwapchainReuseTest, AnIdenticalRebuildGetsTheSameSwapchainBack) {
  SwapchainRetirement retirement;
  retirement.Created(kFirst, kSurface, VK_NULL_HANDLE, kDevice, Shape());

  EXPECT_EQ(retirement.Reuse(kDevice, kFirst, Shape()), kFirst);
  EXPECT_TRUE(retirement.DropReference(kFirst));
  EXPECT_FALSE(retirement.DropReference(kFirst));
  EXPECT_FALSE(retirement.Destroyed(kDevice, kFirst, nullptr));
  EXPECT_EQ(retirement.Release().swapchain, kFirst);
}

TEST(SwapchainReuseTest, AChangedRebuildIsNotReused) {
  SwapchainRetirement retirement;
  retirement.Created(kFirst, kSurface, VK_NULL_HANDLE, kDevice, Shape());

  EXPECT_EQ(retirement.Reuse(kDevice, kFirst, Shape(1200, 700)),
            VK_NULL_HANDLE);
  EXPECT_EQ(retirement.Reuse(kOtherDevice, kFirst, Shape()), VK_NULL_HANDLE);
  EXPECT_FALSE(retirement.DropReference(kFirst));
}

TEST(SwapchainReuseTest, ASwapchainWithoutAShapeIsNotReused) {
  SwapchainRetirement retirement;
  retirement.Created(kFirst, kSurface, VK_NULL_HANDLE, kDevice);
  EXPECT_EQ(retirement.Reuse(kDevice, kFirst, Shape()), VK_NULL_HANDLE);
}

TEST(SwapchainReuseTest, AnAcquiredImageBlocksReuseUntilPresented) {
  SwapchainRetirement retirement;
  retirement.Created(kFirst, kSurface, VK_NULL_HANDLE, kDevice, Shape());
  retirement.NoteAcquired(kFirst, 2);
  EXPECT_EQ(retirement.Reuse(kDevice, kFirst, Shape()), VK_NULL_HANDLE);
  retirement.NotePresented(kFirst, 2);
  EXPECT_EQ(retirement.Reuse(kDevice, kFirst, Shape()), kFirst);
}

TEST(SwapchainReuseTest, AnImageIndexPastTheTrackedRangeBlocksReuse) {
  SwapchainRetirement retirement;
  retirement.Created(kFirst, kSurface, VK_NULL_HANDLE, kDevice, Shape());
  retirement.NoteAcquired(kFirst, 64);
  retirement.NotePresented(kFirst, 64);
  EXPECT_EQ(retirement.Reuse(kDevice, kFirst, Shape()), VK_NULL_HANDLE);
}

TEST(SwapchainReuseTest, AnOutOfDateOrSuboptimalSwapchainIsNotReused) {
  for (const VkResult result : {VK_SUBOPTIMAL_KHR, VK_ERROR_OUT_OF_DATE_KHR,
                                VK_ERROR_SURFACE_LOST_KHR}) {
    SwapchainRetirement retirement;
    retirement.Created(kFirst, kSurface, VK_NULL_HANDLE, kDevice, Shape());
    retirement.NoteResult(kFirst, VK_SUCCESS);
    EXPECT_EQ(retirement.Reuse(kDevice, kFirst, Shape()), kFirst);
    EXPECT_TRUE(retirement.DropReference(kFirst));

    retirement.NoteResult(kFirst, result);
    EXPECT_EQ(retirement.Reuse(kDevice, kFirst, Shape()), VK_NULL_HANDLE);
  }
}

TEST(SwapchainReuseTest, ASwapchainRetiredByAHostCreateIsNotReused) {
  SwapchainRetirement retirement;
  retirement.Created(kFirst, kSurface, VK_NULL_HANDLE, kDevice, Shape());
  retirement.Created(kSecond, kSurface, kFirst, kDevice, Shape());
  EXPECT_EQ(retirement.Reuse(kDevice, kFirst, Shape()), VK_NULL_HANDLE);
}

// Roblox's game join as logged: destroy(S), destroy its surface, create a new
// surface, then create a swapchain with identical parameters and no
// oldSwapchain.
TEST(SwapchainReuseTest, AJoinGetsTheHeldSwapchainBack) {
  SwapchainRetirement retirement;
  retirement.Created(kFirst, kSurface, VK_NULL_HANDLE, kDevice, Shape());
  EXPECT_FALSE(retirement.Destroyed(kDevice, kFirst, nullptr));
  EXPECT_TRUE(retirement.SurfaceDestroyed(kSurface, kInstance, nullptr));

  EXPECT_EQ(retirement.Reuse(kDevice, VK_NULL_HANDLE, Shape()), kFirst);
  EXPECT_FALSE(retirement.Release());
  // It is live again: the next identical rebuild reuses it too.
  EXPECT_EQ(retirement.Reuse(kDevice, kFirst, Shape()), kFirst);
  EXPECT_TRUE(retirement.DropReference(kFirst));
  // The new surface has no host swapchain, so it goes at once; the old one
  // waits for the reused swapchain.
  EXPECT_FALSE(retirement.SurfaceDestroyed(kOtherSurface, kInstance, nullptr));
  EXPECT_FALSE(retirement.Destroyed(kDevice, kFirst, nullptr));
  EXPECT_EQ(retirement.SwapchainGone(retirement.Release().surface).surface,
            kSurface);
}

// The other order: the new surface exists before the old one is destroyed.
TEST(SwapchainReuseTest, AJoinThatMakesTheNewSurfaceFirstStillReuses) {
  SwapchainRetirement retirement;
  retirement.Created(kFirst, kSurface, VK_NULL_HANDLE, kDevice, Shape());
  EXPECT_FALSE(retirement.Destroyed(kDevice, kFirst, nullptr));
  EXPECT_TRUE(retirement.SurfaceDestroyed(kSurface, kInstance, nullptr));
  EXPECT_EQ(retirement.Reuse(kDevice, VK_NULL_HANDLE, Shape()), kFirst);
}

TEST(SwapchainReuseTest, AHeldSwapchainThatDoesNotFitRetiresIntoTheCreate) {
  SwapchainRetirement retirement;
  retirement.Created(kFirst, kSurface, VK_NULL_HANDLE, kDevice, Shape());
  EXPECT_FALSE(retirement.Destroyed(kDevice, kFirst, nullptr));
  EXPECT_TRUE(retirement.SurfaceDestroyed(kSurface, kInstance, nullptr));

  EXPECT_EQ(retirement.Reuse(kDevice, VK_NULL_HANDLE, Shape(800, 600)),
            VK_NULL_HANDLE);
  VkSwapchainKHR old_swapchain = VK_NULL_HANDLE;
  const HeldSwapchain held = retirement.TakeForCreate(kDevice, &old_swapchain);
  EXPECT_EQ(old_swapchain, kFirst);
  EXPECT_EQ(retirement.SwapchainGone(held.surface).surface, kSurface);
}

TEST(SwapchainReuseTest, AHeldSwapchainWithAnAcquiredImageIsNotReused) {
  SwapchainRetirement retirement;
  retirement.Created(kFirst, kSurface, VK_NULL_HANDLE, kDevice, Shape());
  retirement.NoteAcquired(kFirst, 0);
  EXPECT_FALSE(retirement.Destroyed(kDevice, kFirst, nullptr));
  EXPECT_EQ(retirement.Reuse(kDevice, VK_NULL_HANDLE, Shape()), VK_NULL_HANDLE);
}

TEST(SwapchainReuseTest, AHeldSwapchainIsNotReusedOnAnotherDevice) {
  SwapchainRetirement retirement;
  retirement.Created(kFirst, kSurface, VK_NULL_HANDLE, kDevice, Shape());
  EXPECT_FALSE(retirement.Destroyed(kDevice, kFirst, nullptr));
  EXPECT_EQ(retirement.Reuse(kOtherDevice, VK_NULL_HANDLE, Shape()),
            VK_NULL_HANDLE);
}

}  // namespace
