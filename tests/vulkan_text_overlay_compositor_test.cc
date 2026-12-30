#include "mocktail/graphics/vulkan_text_overlay_compositor.h"

#include <gtest/gtest.h>
#include <libplacebo/vulkan.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <vector>

#include "mocktail/graphics/text_overlay_frame.h"
#include "overlay/renderer_overlay.h"

extern "C" bool mocktail_text_overlay_query(MocktailTextOverlayFrameInfo*) {
  return false;
}
extern "C" bool mocktail_text_overlay_copy(std::uint64_t, void*, std::size_t) {
  return false;
}

namespace mocktail {
namespace graphics {
namespace {

std::atomic<int> g_submit_calls{0};
std::atomic<int> g_submit2_calls{0};
std::atomic<int> g_bind_sparse_calls{0};
std::atomic<int> g_wait_idle_calls{0};
std::atomic<VkQueue> g_last_queue{VK_NULL_HANDLE};

VkQueue FakeQueue() {
  return reinterpret_cast<VkQueue>(static_cast<uintptr_t>(0x51b));
}

VkResult RecordingQueueSubmit(VkQueue queue, uint32_t, const VkSubmitInfo*,
                              VkFence) {
  g_submit_calls.fetch_add(1, std::memory_order_relaxed);
  g_last_queue.store(queue, std::memory_order_relaxed);
  return VK_SUCCESS;
}

VkResult RecordingQueueSubmit2(VkQueue queue, uint32_t, const VkSubmitInfo2*,
                               VkFence) {
  g_submit2_calls.fetch_add(1, std::memory_order_relaxed);
  g_last_queue.store(queue, std::memory_order_relaxed);
  return VK_SUCCESS;
}

VkResult RecordingQueueBindSparse(VkQueue queue, uint32_t,
                                  const VkBindSparseInfo*, VkFence) {
  g_bind_sparse_calls.fetch_add(1, std::memory_order_relaxed);
  g_last_queue.store(queue, std::memory_order_relaxed);
  return VK_SUCCESS;
}

VkResult RecordingQueueWaitIdle(VkQueue queue) {
  g_wait_idle_calls.fetch_add(1, std::memory_order_relaxed);
  g_last_queue.store(queue, std::memory_order_relaxed);
  return VK_SUCCESS;
}

class VulkanTextOverlayCompositorTest : public ::testing::Test {
 protected:
  void SetUp() override {
    g_submit_calls.store(0, std::memory_order_relaxed);
    g_submit2_calls.store(0, std::memory_order_relaxed);
    g_bind_sparse_calls.store(0, std::memory_order_relaxed);
    g_wait_idle_calls.store(0, std::memory_order_relaxed);
    g_last_queue.store(VK_NULL_HANDLE, std::memory_order_relaxed);
  }
};

class VulkanTextOverlayCompositorDeviceTest
    : public VulkanTextOverlayCompositorTest {
 protected:
  void SetUp() override {
    VulkanTextOverlayCompositorTest::SetUp();
    pl_vulkan_params params = pl_vulkan_default_params;
    params.allow_software = true;
    params.async_compute = false;
    params.async_transfer = false;
    host_ = pl_vulkan_create(nullptr, &params);
    if (host_ == nullptr) {
      GTEST_SKIP() << "A compatible Vulkan device is unavailable";
    }
    get_device_proc_addr_ = reinterpret_cast<PFN_vkGetDeviceProcAddr>(
        host_->get_proc_addr(host_->instance, "vkGetDeviceProcAddr"));
    ASSERT_NE(get_device_proc_addr_, nullptr);
  }

  void TearDown() override { pl_vulkan_destroy(&host_); }

  bool RegisterHostDevice(VulkanTextOverlayCompositor* compositor) {
    return compositor->RegisterDevice(
        host_->instance, host_->phys_device, host_->device, host_->api_version,
        host_->extensions, host_->num_extensions, host_->queue_graphics.index,
        host_->queue_graphics.count, host_->features, host_->get_proc_addr,
        get_device_proc_addr_);
  }

  pl_vulkan host_ = nullptr;
  PFN_vkGetDeviceProcAddr get_device_proc_addr_ = nullptr;
};

TEST_F(VulkanTextOverlayCompositorDeviceTest,
       RegisteredDeviceTeardownRemovesStateAndPreservesHost) {
  VulkanTextOverlayCompositor compositor;
  ASSERT_TRUE(RegisterHostDevice(&compositor));
  const auto get_device_queue = reinterpret_cast<PFN_vkGetDeviceQueue>(
      get_device_proc_addr_(host_->device, "vkGetDeviceQueue"));
  ASSERT_NE(get_device_queue, nullptr);
  VkQueue queue = VK_NULL_HANDLE;
  get_device_queue(host_->device, host_->queue_graphics.index, 0, &queue);
  ASSERT_NE(queue, VK_NULL_HANDLE);
  ASSERT_TRUE(compositor.RegisterQueue(host_->device, queue,
                                       host_->queue_graphics.index, 0));

  compositor.DestroyDevice(VK_NULL_HANDLE);
  compositor.DestroyDevice(
      reinterpret_cast<VkDevice>(static_cast<uintptr_t>(0x51d)));
  ASSERT_TRUE(compositor.RegisterQueue(host_->device, queue,
                                       host_->queue_graphics.index, 0));

  // Run with ThreadSanitizer to detect an unlock after DeviceState is freed.
  compositor.DestroyDevice(host_->device);
  EXPECT_FALSE(compositor.RegisterQueue(host_->device, queue,
                                        host_->queue_graphics.index, 0));
  compositor.DestroyDevice(host_->device);
  EXPECT_EQ(compositor.QueueSubmit(queue, 0, nullptr, VK_NULL_HANDLE,
                                   RecordingQueueSubmit),
            VK_SUCCESS);
  EXPECT_EQ(g_submit_calls.load(std::memory_order_relaxed), 1);
  EXPECT_EQ(g_last_queue.load(std::memory_order_relaxed), queue);

  const auto device_wait_idle = reinterpret_cast<PFN_vkDeviceWaitIdle>(
      get_device_proc_addr_(host_->device, "vkDeviceWaitIdle"));
  ASSERT_NE(device_wait_idle, nullptr);
  EXPECT_EQ(device_wait_idle(host_->device), VK_SUCCESS);
  ASSERT_TRUE(RegisterHostDevice(&compositor));
  compositor.DestroyDevice(host_->device);
}

VkSemaphore g_present_wait = VK_NULL_HANDLE;

VkResult RecordingQueuePresent(VkQueue, const VkPresentInfoKHR* info) {
  g_present_wait =
      info->waitSemaphoreCount == 1 ? info->pWaitSemaphores[0] : VK_NULL_HANDLE;
  return VK_SUCCESS;
}

TEST_F(VulkanTextOverlayCompositorDeviceTest, DrawsTheOverlayOnThePresent) {
  constexpr int kWidth = 128, kHeight = 96;
  const pl_gpu gpu = host_->gpu;
  pl_tex_params params{};
  params.w = kWidth;
  params.h = kHeight;
  params.format = pl_find_named_fmt(gpu, "rgba8");
  ASSERT_NE(params.format, nullptr);
  params.renderable = true;
  params.blit_dst = true;
  params.host_readable = true;
  pl_tex screen = pl_tex_create(gpu, &params);
  ASSERT_NE(screen, nullptr);
  const float blue[4] = {0, 0, 1, 1};
  pl_tex_clear(gpu, screen, blue);

  VulkanTextOverlayCompositor compositor;
  ASSERT_TRUE(RegisterHostDevice(&compositor));
  const auto get_device_queue = reinterpret_cast<PFN_vkGetDeviceQueue>(
      get_device_proc_addr_(host_->device, "vkGetDeviceQueue"));
  VkQueue queue = VK_NULL_HANDLE;
  get_device_queue(host_->device, host_->queue_graphics.index, 0, &queue);
  ASSERT_TRUE(compositor.RegisterQueue(host_->device, queue,
                                       host_->queue_graphics.index, 0));
  VkSwapchainCreateInfoKHR create{};
  create.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR;
  const VkImage image =
      pl_vulkan_unwrap(gpu, screen, &create.imageFormat, &create.imageUsage);
  create.imageExtent = {kWidth, kHeight};
  create.imageArrayLayers = 1;
  create.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
  create.preTransform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
  const auto swapchain =
      reinterpret_cast<VkSwapchainKHR>(static_cast<uintptr_t>(0x5c));
  ASSERT_TRUE(compositor.RegisterSwapchain(host_->device, swapchain, create,
                                           &image, 1));

  pl_vulkan_sem_params binary{};
  binary.type = VK_SEMAPHORE_TYPE_BINARY;
  VkSemaphore rendered = pl_vulkan_sem_create(gpu, &binary);
  pl_vulkan_hold_params hold{};
  hold.tex = screen;
  hold.layout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
  hold.qf = VK_QUEUE_FAMILY_IGNORED;
  hold.semaphore = {rendered, 0};
  ASSERT_TRUE(pl_vulkan_hold_ex(gpu, &hold));

  const auto overlay = nightcap::test_support::TestOverlay();
  nightcap::graphics::SetOverlaySource(overlay);
  const std::uint32_t index = 0;
  VkPresentInfoKHR present{};
  present.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
  present.waitSemaphoreCount = 1;
  present.pWaitSemaphores = &rendered;
  present.swapchainCount = 1;
  present.pSwapchains = &swapchain;
  present.pImageIndices = &index;
  EXPECT_EQ(compositor.QueuePresent(queue, &present, RecordingQueuePresent),
            VK_SUCCESS);
  nightcap::graphics::SetOverlaySource(nullptr);
  EXPECT_EQ(overlay->views, 1);
  ASSERT_NE(g_present_wait, VK_NULL_HANDLE);
  ASSERT_NE(g_present_wait, rendered) << "nothing was drawn";

  pl_vulkan_release_params release{};
  release.tex = screen;
  release.layout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
  release.qf = VK_QUEUE_FAMILY_IGNORED;
  release.semaphore = {g_present_wait, 0};
  pl_vulkan_release_ex(gpu, &release);
  std::vector<std::uint8_t> pixels(std::size_t{kWidth} * kHeight * 4);
  pl_tex_transfer_params read{};
  read.tex = screen;
  read.ptr = pixels.data();
  ASSERT_TRUE(pl_tex_download(gpu, &read));
  nightcap::test_support::ExpectTestOverlay([&pixels](int x, int y) {
    const std::uint8_t* pixel = &pixels[(std::size_t(y) * kWidth + x) * 4];
    return nightcap::test_support::Rgba{pixel[0], pixel[1], pixel[2], pixel[3]};
  });

  pl_gpu_finish(gpu);
  compositor.DestroyDevice(host_->device);
  pl_vulkan_sem_destroy(gpu, &rendered);
  pl_tex_destroy(gpu, &screen);
}

TEST_F(VulkanTextOverlayCompositorTest,
       InactiveOverlayQueueSubmitInvokesFallback) {
  VulkanTextOverlayCompositor compositor;
  const VkQueue queue = FakeQueue();
  EXPECT_EQ(compositor.QueueSubmit(queue, 0, nullptr, VK_NULL_HANDLE,
                                   RecordingQueueSubmit),
            VK_SUCCESS);
  EXPECT_EQ(g_submit_calls.load(std::memory_order_relaxed), 1);
  EXPECT_EQ(g_last_queue.load(std::memory_order_relaxed), queue);
}

TEST_F(VulkanTextOverlayCompositorTest,
       InactiveOverlayQueueSubmit2WaitIdleAndBindSparseInvokeFallback) {
  VulkanTextOverlayCompositor compositor;
  const VkQueue queue = FakeQueue();
  EXPECT_EQ(compositor.QueueSubmit2(queue, 0, nullptr, VK_NULL_HANDLE,
                                    RecordingQueueSubmit2),
            VK_SUCCESS);
  EXPECT_EQ(compositor.QueueBindSparse(queue, 0, nullptr, VK_NULL_HANDLE,
                                       RecordingQueueBindSparse),
            VK_SUCCESS);
  EXPECT_EQ(compositor.QueueWaitIdle(queue, RecordingQueueWaitIdle),
            VK_SUCCESS);
  EXPECT_EQ(g_submit2_calls.load(std::memory_order_relaxed), 1);
  EXPECT_EQ(g_bind_sparse_calls.load(std::memory_order_relaxed), 1);
  EXPECT_EQ(g_wait_idle_calls.load(std::memory_order_relaxed), 1);
  EXPECT_EQ(g_last_queue.load(std::memory_order_relaxed), queue);
}

TEST_F(VulkanTextOverlayCompositorTest, NullFallbackFailsClosed) {
  VulkanTextOverlayCompositor compositor;
  const VkQueue queue = FakeQueue();
  EXPECT_EQ(
      compositor.QueueSubmit(queue, 0, nullptr, VK_NULL_HANDLE, nullptr),
      VK_ERROR_INITIALIZATION_FAILED);
  EXPECT_EQ(
      compositor.QueueSubmit2(queue, 0, nullptr, VK_NULL_HANDLE, nullptr),
      VK_ERROR_INITIALIZATION_FAILED);
  EXPECT_EQ(
      compositor.QueueBindSparse(queue, 0, nullptr, VK_NULL_HANDLE, nullptr),
      VK_ERROR_INITIALIZATION_FAILED);
  EXPECT_EQ(compositor.QueueWaitIdle(queue, nullptr),
            VK_ERROR_INITIALIZATION_FAILED);
  EXPECT_EQ(g_submit_calls.load(std::memory_order_relaxed), 0);
}

}  // namespace
}  // namespace graphics
}  // namespace mocktail
