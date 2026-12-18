#include "mocktail/graphics/vulkan_etc2_emulation.h"

#include "mocktail/graphics/bc_decoder.h"
#include "mocktail/graphics/chrome_trace_writer.h"
#include "mocktail/graphics/etc2_gpu_decoder.h"
#include "mocktail/graphics/texture_override.h"

#include <algorithm>
#include <limits>

#include <atomic>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <future>
#include <map>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <mutex>
#include <set>
#include <shared_mutex>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#if defined(__x86_64__)
#include <immintrin.h>
#endif

namespace mocktail::graphics {

bool LookupEmulatedEtc2Format(VkFormat format, Etc2EmulatedFormat* out) {
  Etc2EmulatedFormat mapped;
  switch (format) {
    case VK_FORMAT_ETC2_R8G8B8_UNORM_BLOCK:
      mapped = {VK_FORMAT_R8G8B8A8_UNORM, EtcFormat::kEtc2Rgb8};
      break;
    case VK_FORMAT_ETC2_R8G8B8_SRGB_BLOCK:
      mapped = {VK_FORMAT_R8G8B8A8_SRGB, EtcFormat::kEtc2Rgb8};
      break;
    case VK_FORMAT_ETC2_R8G8B8A1_UNORM_BLOCK:
      mapped = {VK_FORMAT_R8G8B8A8_UNORM, EtcFormat::kEtc2Rgb8A1};
      break;
    case VK_FORMAT_ETC2_R8G8B8A1_SRGB_BLOCK:
      mapped = {VK_FORMAT_R8G8B8A8_SRGB, EtcFormat::kEtc2Rgb8A1};
      break;
    case VK_FORMAT_ETC2_R8G8B8A8_UNORM_BLOCK:
      mapped = {VK_FORMAT_R8G8B8A8_UNORM, EtcFormat::kEtc2Rgba8};
      break;
    case VK_FORMAT_ETC2_R8G8B8A8_SRGB_BLOCK:
      mapped = {VK_FORMAT_R8G8B8A8_SRGB, EtcFormat::kEtc2Rgba8};
      break;
    case VK_FORMAT_EAC_R11_UNORM_BLOCK:
      mapped = {VK_FORMAT_R16_UNORM, EtcFormat::kEacR11};
      break;
    case VK_FORMAT_EAC_R11_SNORM_BLOCK:
      mapped = {VK_FORMAT_R16_SNORM, EtcFormat::kEacR11Signed};
      break;
    case VK_FORMAT_EAC_R11G11_UNORM_BLOCK:
      mapped = {VK_FORMAT_R16G16_UNORM, EtcFormat::kEacRg11};
      break;
    case VK_FORMAT_EAC_R11G11_SNORM_BLOCK:
      mapped = {VK_FORMAT_R16G16_SNORM, EtcFormat::kEacRg11Signed};
      break;
    default:
      return false;
  }
  if (out != nullptr) {
    *out = mapped;
  }
  return true;
}

VkFormatFeatureFlags EmulatedEtc2FormatFeatures(
    VkFormatFeatureFlags host_features) {
  constexpr VkFormatFeatureFlags kCompressedFeatures =
      VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT |
      VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT |
      VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_TRANSFER_SRC_BIT |
      VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
  return host_features & kCompressedFeatures;
}

bool Etc2UploadByteCounts(EtcFormat format, const VkExtent3D& extent,
                          std::uint32_t layer_count, VkDeviceSize* compressed,
                          VkDeviceSize* decoded) {
  if (extent.width == 0 || extent.height == 0 || extent.depth != 1 ||
      layer_count == 0 || compressed == nullptr || decoded == nullptr) {
    return false;
  }
  const VkDeviceSize blocks =
      ((static_cast<VkDeviceSize>(extent.width) + 3) / 4) *
      ((static_cast<VkDeviceSize>(extent.height) + 3) / 4);
  *compressed = blocks * EtcBlockBytes(format) * layer_count;
  *decoded = static_cast<VkDeviceSize>(extent.width) * extent.height *
             EtcDecodedTexelBytes(format) * layer_count;
  return true;
}

namespace {

// Levels a power-of-two `scale` adds above an image's own. Host level
// `top + k` then has the size of the image's level k.
std::uint32_t TopLevelCount(std::uint32_t scale) {
  std::uint32_t top = 0;
  while ((2u << top) <= scale) {
    ++top;
  }
  return top;
}

}  // namespace

bool Etc2ImageByteCounts(EtcFormat format, const VkExtent3D& extent,
                         std::uint32_t mip_levels, std::uint32_t layers,
                         std::uint32_t scale, VkDeviceSize* compressed,
                         VkDeviceSize* decoded) {
  if (extent.width == 0 || extent.height == 0 || extent.depth == 0 ||
      mip_levels == 0 || layers == 0 || scale == 0 || compressed == nullptr ||
      decoded == nullptr) {
    return false;
  }
  const auto level = [](std::uint32_t size, std::uint32_t mip) {
    return std::max<VkDeviceSize>(1, static_cast<VkDeviceSize>(size) >> mip);
  };
  VkDeviceSize compressed_total = 0;
  VkDeviceSize decoded_total = 0;
  for (std::uint32_t mip = 0; mip < mip_levels && mip < 32; ++mip) {
    const VkDeviceSize depth = level(extent.depth, mip);
    compressed_total += ((level(extent.width, mip) + 3) / 4) *
                        ((level(extent.height, mip) + 3) / 4) * depth *
                        EtcBlockBytes(format);
  }
  const std::uint32_t host_levels = mip_levels + TopLevelCount(scale);
  for (std::uint32_t mip = 0; mip < host_levels && mip < 32; ++mip) {
    decoded_total += level(extent.width * scale, mip) *
                     level(extent.height * scale, mip) *
                     level(extent.depth, mip) * EtcDecodedTexelBytes(format);
  }
  *compressed = compressed_total * layers;
  *decoded = decoded_total * layers;
  return true;
}

namespace {

bool EmulationDisabledByEnvironment() {
  static const bool disabled = [] {
    const char* value = std::getenv("MOCKTAIL_DISABLE_ETC2_EMULATION");
    return value != nullptr && value[0] != '\0' && std::strcmp(value, "0") != 0;
  }();
  return disabled;
}

bool GpuDecodeDisabledByEnvironment() {
  const char* value = std::getenv("MOCKTAIL_ETC2_GPU_DECODE");
  return value != nullptr && std::strcmp(value, "0") == 0;
}

// Unset or anything but "0" means on.
bool OnUnlessZero(const char* value) {
  return value == nullptr || std::strcmp(value, "0") != 0;
}

}  // namespace

bool Etc2SupportAdvertised(const char* value) { return OnUnlessZero(value); }

bool Etc2BcTranscodeEnabled(const char* value) { return OnUnlessZero(value); }

bool GpuBcTranscodeSupported(const VkPhysicalDeviceProperties& properties) {
  constexpr std::uint32_t kIntelVendorId = 0x8086;
  // Ivy Bridge, Haswell and Bay Trail (Mesa's crocus_pci_ids.h), then Cherry
  // View. Matched by ID: hasvk_report_vk_1_3_version=true makes them report
  // Vulkan 1.3, and Mesa before 22.0 reports 1.2 on newer Intel GPUs too.
  constexpr std::uint32_t kHangingIntelIds[] = {
      0x0152, 0x0162, 0x0156, 0x0166, 0x015a, 0x016a, 0x0402, 0x0412, 0x0422,
      0x0406, 0x0416, 0x0426, 0x040a, 0x041a, 0x042a, 0x040b, 0x041b, 0x042b,
      0x040e, 0x041e, 0x042e, 0x0c02, 0x0c12, 0x0c22, 0x0c06, 0x0c16, 0x0c26,
      0x0c0a, 0x0c1a, 0x0c2a, 0x0c0b, 0x0c1b, 0x0c2b, 0x0c0e, 0x0c1e, 0x0c2e,
      0x0a02, 0x0a12, 0x0a22, 0x0a06, 0x0a16, 0x0a26, 0x0a0a, 0x0a1a, 0x0a2a,
      0x0a0b, 0x0a1b, 0x0a2b, 0x0a0e, 0x0a1e, 0x0a2e, 0x0d02, 0x0d12, 0x0d22,
      0x0d06, 0x0d16, 0x0d26, 0x0d0a, 0x0d1a, 0x0d2a, 0x0d0b, 0x0d1b, 0x0d2b,
      0x0d0e, 0x0d1e, 0x0d2e, 0x0f31, 0x0f32, 0x0f33, 0x0157, 0x0155, 0x22b0,
      0x22b1, 0x22b2, 0x22b3};
  if (properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU) {
    return false;
  }
  return properties.vendorID != kIntelVendorId ||
         std::find(std::begin(kHangingIntelIds), std::end(kHangingIntelIds),
                   properties.deviceID) == std::end(kHangingIntelIds);
}

bool Etc2SupportAdvertised() {
  static const bool advertised =
      Etc2SupportAdvertised(std::getenv("MOCKTAIL_ADVERTISE_ETC2"));
  return advertised;
}

std::uint32_t SmallTextureUpscale(const char* value) {
  if (value == nullptr || value[0] < '0' || value[0] > '9') {
    return 4;
  }
  const long parsed = std::strtol(value, nullptr, 10);
  if (parsed < 1) {
    return 1;
  }
  return 1u << TopLevelCount(
             parsed > 8 ? 8 : static_cast<std::uint32_t>(parsed));
}

std::uint32_t SmallTextureScale(std::uint32_t width, std::uint32_t height,
                                std::uint32_t upscale,
                                std::uint32_t override_upscale) {
  const std::uint32_t extent = std::max(width, height);
  const std::uint32_t small = extent <= kSmallTextureMaxExtent ? upscale : 1;
  const std::uint32_t overridden =
      extent <= kOverrideUpscaleMaxExtent ? override_upscale : 1;
  return std::max(small, overridden);
}

VkDeviceSize Etc2HostBlockCount(const VkExtent3D& extent,
                                std::uint32_t mip_levels, std::uint32_t layers,
                                std::uint32_t scale) {
  const auto blocks = [&](std::uint32_t size, std::uint32_t mip) {
    return (std::max<VkDeviceSize>(1, VkDeviceSize{size} * scale >> mip) + 3) /
           4;
  };
  VkDeviceSize total = 0;
  const std::uint32_t host_levels = mip_levels + TopLevelCount(scale);
  for (std::uint32_t mip = 0; mip < host_levels && mip < 32; ++mip) {
    total += blocks(extent.width, mip) * blocks(extent.height, mip);
  }
  return total * layers;
}

void Etc2EncodeBudget::Refill(std::uint64_t now_ns) {
  if (last_ns_ != 0 && now_ns > last_ns_) {
    available_ns_ = std::min(
        burst_ns_,
        available_ns_ + static_cast<double>(now_ns - last_ns_) * share_);
  }
  if (now_ns > last_ns_) {
    last_ns_ = now_ns;
  }
}

void Etc2EncodeBudget::Charge(double cost_ns, std::uint64_t now_ns) {
  Refill(now_ns);
  // Charges stop at four bursts of debt, so a long run of fast encodes ends
  // within 0.64 s of wall time. A deeper debt from one large Take is kept.
  const double floor = std::min(available_ns_, -4 * burst_ns_);
  available_ns_ = std::max(available_ns_ - cost_ns, floor);
}

void Etc2EncodeBudget::Refund(double cost_ns) {
  available_ns_ = std::min(burst_ns_, available_ns_ + cost_ns);
}

bool Etc2EncodeBudget::Take(double cost_ns, std::uint64_t now_ns) {
  Refill(now_ns);
  if (available_ns_ < std::min(cost_ns, burst_ns_)) {
    return false;
  }
  available_ns_ -= cost_ns;
  return true;
}

namespace {

// Bytes as KiB below 1 MiB, else MiB with one decimal.
std::string FormatBytes(std::uint64_t bytes) {
  char text[32];
  if (bytes < (1U << 20)) {
    std::snprintf(text, sizeof(text), "%llu KiB",
                  static_cast<unsigned long long>(bytes / 1024));
  } else {
    std::snprintf(text, sizeof(text), "%.1f MiB",
                  static_cast<double>(bytes) / (1U << 20));
  }
  return text;
}

VkDeviceSize HostTextureBytes(EtcFormat format, const VkImageCreateInfo& info,
                              std::uint32_t scale, bool transcoded) {
  if (transcoded) {
    return Etc2HostBlockCount(info.extent, info.mipLevels, info.arrayLayers,
                              scale) *
           BcBlockBytes(BcFormatFor(format));
  }
  VkDeviceSize compressed = 0;
  VkDeviceSize decoded = 0;
  if (!Etc2ImageByteCounts(format, info.extent, info.mipLevels,
                           info.arrayLayers, scale, &compressed, &decoded)) {
    return 0;
  }
  return decoded;
}

bool ShouldLog(std::atomic<unsigned>* counter, unsigned limit) {
  return counter->fetch_add(1, std::memory_order_relaxed) < limit;
}

// Decode threads for one submit, the submitting thread included. Half the
// host's hardware threads, at most 8, leave cores for the game's own threads.
unsigned DecodeWorkerCount() {
  static const unsigned count =
      std::min(8U, std::max(1U, std::thread::hardware_concurrency() / 2));
  return count;
}

// Images whose encode the budget decided since `since_ns`, by host scale.
struct EncodeStats {
  std::uint64_t by_scale[9] = {};
  // [0] transcoded at 1x, [1] upscaled, by SizeBucket.
  std::uint64_t by_size[2][3] = {};
  // Encoded fast because the budget was dry.
  std::uint64_t fast = 0;
  // Encoded, unbudgeted, because video memory was low with Compress
  // Textures off.
  std::uint64_t low_memory = 0;
  double estimated_ns = 0;
  // The part of estimated_ns that is upscaling.
  double upscale_ns = 0;
  std::uint64_t since_ns = 0;
};

constexpr std::uint64_t kEncodeLogIntervalNs = 5'000'000'000;
constexpr std::uint64_t kVideoFreeRefreshNs = 250'000'000;
// Crosshairs and cursors: cheap enough to keep 4x until the budget is full.
constexpr std::uint32_t kSharpestMaxExtent = 32;

// MiB from MOCKTAIL_ETC2_VIDEO_MEMORY_MB, or 0 when unset or not a number.
std::uint64_t VideoMemoryOverrideMib(const char* value) {
  if (value == nullptr || value[0] < '0' || value[0] > '9') {
    return 0;
  }
  const unsigned long long parsed = std::strtoull(value, nullptr, 10);
  return parsed > (1ULL << 30) ? 0 : parsed;
}

// A line every kEncodeLogIntervalNs while images are created, so a session
// log shows how often the budget fell back to fast encodes on the
// reporter's GPU.
// Index of an image's largest side: at most 64, at most 256, or larger.
std::size_t SizeBucket(const VkExtent3D& extent) {
  const std::uint32_t side = std::max(extent.width, extent.height);
  return side <= 64 ? 0 : side <= 256 ? 1 : 2;
}

// Counts an image's encode by scale and size, or takes it back.
void CountEncode(EncodeStats* stats, std::uint32_t scale,
                 const VkExtent3D& extent, bool add) {
  std::uint64_t& by_scale = stats->by_scale[std::min<std::uint32_t>(scale, 8)];
  std::uint64_t& by_size =
      stats->by_size[scale > 1 ? 1 : 0][SizeBucket(extent)];
  if (add) {
    ++by_scale;
    ++by_size;
  } else {
    by_scale -= by_scale > 0 ? 1 : 0;
    by_size -= by_size > 0 ? 1 : 0;
  }
}

std::string TakeEncodeLog(EncodeStats* stats, std::uint64_t now) {
  if (stats->since_ns == 0) {
    stats->since_ns = now;
  }
  if (now - stats->since_ns < kEncodeLogIntervalNs) {
    return {};
  }
  std::string line = "  [vulkan] BC encodes over ";
  char part[64];
  std::snprintf(part, sizeof(part), "%.1f s:",
                static_cast<double>(now - stats->since_ns) / 1e9);
  line += part;
  static constexpr const char* kSizes[3] = {"<=64px", "<=256px", ">256px"};
  for (std::uint32_t kind = 0; kind < 2; ++kind) {
    std::uint64_t total = 0;
    for (std::uint64_t count : stats->by_size[kind]) {
      total += count;
    }
    std::snprintf(part, sizeof(part), "%s %llu (",
                  kind == 0 ? " transcode" : ", upscale",
                  static_cast<unsigned long long>(total));
    line += part;
    for (std::size_t size = 0; size < 3; ++size) {
      std::snprintf(part, sizeof(part), "%s%s %llu", size == 0 ? "" : ", ",
                    kSizes[size],
                    static_cast<unsigned long long>(stats->by_size[kind][size]));
      line += part;
    }
    if (kind == 1) {
      bool first = true;
      for (std::uint32_t scale = 8; scale >= 2; --scale) {
        if (stats->by_scale[scale] != 0) {
          std::snprintf(part, sizeof(part), "%s%ux %llu",
                        first ? "; " : ", ", scale,
                        static_cast<unsigned long long>(stats->by_scale[scale]));
          line += part;
          first = false;
        }
      }
    }
    line += ")";
  }
  std::snprintf(part, sizeof(part), " fast %llu;",
                static_cast<unsigned long long>(stats->fast));
  line += part;
  if (stats->low_memory != 0) {
    std::snprintf(part, sizeof(part), " low memory %llu;",
                  static_cast<unsigned long long>(stats->low_memory));
    line += part;
  }
  std::snprintf(part, sizeof(part), " est %.1f ms GPU (upscale %.1f ms)\n",
                stats->estimated_ns / 1e6, stats->upscale_ns / 1e6);
  line += part;
  *stats = {};
  stats->since_ns = now;
  return line;
}

struct HostDevice {
  VkDevice device = VK_NULL_HANDLE;
  bool emulated = false;
  bool bc_textures = false;
  // BC only while video memory is low, which `bc_low_memory` tracks.
  bool bc_fallback = false;
  mutable std::atomic<bool> bc_low_memory{false};
  VkPhysicalDeviceMemoryProperties memory{};
  PFN_vkCreateImage create_image = nullptr;
  PFN_vkDestroyImage destroy_image = nullptr;
  PFN_vkCreateImageView create_image_view = nullptr;
  PFN_vkCreateSampler create_sampler = nullptr;
  PFN_vkCreateDescriptorSetLayout create_descriptor_set_layout = nullptr;
  PFN_vkBindBufferMemory bind_buffer_memory = nullptr;
  PFN_vkBindBufferMemory2 bind_buffer_memory2 = nullptr;
  PFN_vkMapMemory map_memory = nullptr;
  PFN_vkMapMemory2 map_memory2 = nullptr;
  PFN_vkUnmapMemory unmap_memory = nullptr;
  PFN_vkUnmapMemory2 unmap_memory2 = nullptr;
  PFN_vkFreeMemory free_memory = nullptr;
  PFN_vkDestroyBuffer destroy_buffer = nullptr;
  PFN_vkCmdCopyBufferToImage copy_buffer_to_image = nullptr;
  PFN_vkCmdCopyBufferToImage2 copy_buffer_to_image2 = nullptr;
  PFN_vkCmdCopyImage copy_image = nullptr;
  PFN_vkCmdCopyImage2 copy_image2 = nullptr;
  PFN_vkCmdBlitImage blit_image = nullptr;
  PFN_vkCmdBlitImage2 blit_image2 = nullptr;
  PFN_vkCmdCopyImageToBuffer copy_image_to_buffer = nullptr;
  PFN_vkCmdCopyImageToBuffer2 copy_image_to_buffer2 = nullptr;
  PFN_vkDestroySampler destroy_sampler = nullptr;
  PFN_vkDestroyImageView destroy_image_view = nullptr;
  PFN_vkUpdateDescriptorSets update_descriptor_sets = nullptr;
  PFN_vkCmdPushDescriptorSetKHR push_descriptor_set = nullptr;
  PFN_vkCreateDescriptorUpdateTemplate create_update_template = nullptr;
  PFN_vkDestroyDescriptorUpdateTemplate destroy_update_template = nullptr;
  PFN_vkUpdateDescriptorSetWithTemplate update_with_template = nullptr;
  PFN_vkCmdPushDescriptorSetWithTemplateKHR push_with_template = nullptr;
  PFN_vkCmdExecuteCommands execute_commands = nullptr;
  PFN_vkCreateBuffer create_buffer = nullptr;
  PFN_vkAllocateMemory allocate_memory = nullptr;
  PFN_vkGetBufferMemoryRequirements get_buffer_memory_requirements = nullptr;
  PFN_vkCmdPipelineBarrier pipeline_barrier = nullptr;
  PFN_vkCmdPipelineBarrier2 pipeline_barrier2 = nullptr;
  PFN_vkCmdWaitEvents wait_events = nullptr;
  PFN_vkCmdWaitEvents2 wait_events2 = nullptr;
  PFN_vkCmdSetEvent2 set_event2 = nullptr;
  PFN_vkSignalSemaphore signal_semaphore = nullptr;
  PFN_vkDestroySemaphore destroy_semaphore = nullptr;
  PFN_vkGetDeviceProcAddr get_device_proc_addr = nullptr;
  PFN_vkCmdCopyBuffer copy_buffer = nullptr;
  PFN_vkCreateCommandPool create_command_pool = nullptr;
  PFN_vkDestroyCommandPool destroy_command_pool = nullptr;
  PFN_vkAllocateCommandBuffers allocate_command_buffers = nullptr;
  PFN_vkFreeCommandBuffers free_command_buffers = nullptr;
  PFN_vkBeginCommandBuffer begin_command_buffer = nullptr;
  PFN_vkEndCommandBuffer end_command_buffer = nullptr;
  std::unique_ptr<Etc2GpuDecoder> gpu;
  // Signalled by the decode dispatcher so a submit can wait for its uploads
  // on the GPU instead of on the submitting thread. Null when the device was
  // created without the timelineSemaphore feature.
  VkSemaphore timeline = VK_NULL_HANDLE;
  // From the startup probe; zero leaves encodes unbudgeted.
  Etc2GpuSpeed speed;
  // Guarded by State::mutex.
  mutable Etc2EncodeBudget budget{kEncodeBudgetShare, kEncodeBudgetBurstNs};
  mutable EncodeStats stats;
  std::uint32_t decode_family = 0;
  std::future<bool> encoder_build;
  std::future<bool> encoder_check;
  std::chrono::steady_clock::time_point encoder_started;
  std::chrono::steady_clock::duration encoder_blocking{};
  std::atomic<bool> encoder_pending{false};
  std::atomic<bool> encoder_busy{false};
};

template <typename Function>
Function DeviceProc(PFN_vkGetDeviceProcAddr get, VkDevice device,
                    const char* name, const char* alias = nullptr) {
  PFN_vkVoidFunction proc = get(device, name);
  if (proc == nullptr && alias != nullptr) {
    proc = get(device, alias);
  }
  return reinterpret_cast<Function>(proc);
}

struct BufferBinding {
  VkDeviceMemory memory = VK_NULL_HANDLE;
  VkDeviceSize offset = 0;
};

struct Mapping {
  void* data = nullptr;
  VkDeviceSize offset = 0;
  VkDeviceSize size = VK_WHOLE_SIZE;
};

struct ImageRecord {
  VkDevice device = VK_NULL_HANDLE;
  Etc2EmulatedFormat format;
  // Host image dimensions are the application's times this factor.
  std::uint32_t scale = 1;
  // Host levels above the application's, upscaled from its level 0. The
  // application's level k is host level `top + k`, at its own size.
  std::uint32_t top = 0;
  // Recorded commands add this to the application's mip level.
  std::uint32_t mip_offset = 0;
  // Application-side level-0 extent; mip extents derive from it.
  std::uint32_t width = 0;
  std::uint32_t height = 0;
  std::shared_ptr<const RgbaImage> override_image;
  EmulatedTextureBytes bytes;
  // The host image is BC7/BC4/BC5 and uploads are transcoded on the GPU.
  bool transcoded = false;
  // Created while new images were BC. Fixed at creation, so images made
  // before video memory ran low keep decoding on the GPU.
  bool beside_bc = false;
  // Encode budget taken at creation and not yet spent by an upload.
  double prepaid_ns = 0;
  bool fast_encode = false;
  // An override file names this image's size, so its uploads decode on the
  // CPU where they can be hashed and replaced.
  bool may_override = false;
  // The scale before the upscale budget; above `scale` when it stepped down.
  std::uint32_t asked_scale = 1;
  // Compressed blocks of each full-mip upload to a scaled or decoded image,
  // by mip. Copies into a BC image are transcoded from them.
  std::vector<std::shared_ptr<const std::vector<std::uint8_t>>> blocks;
  // The last queued batch that reads or writes `blocks`, so a copy waits
  // only for the batches it depends on.
  std::uint64_t ticket = 0;
};

// The application's levels of an image, planned unscaled and recorded
// below its top levels.
ImageRecord NativeRecord(const ImageRecord& record) {
  ImageRecord native = record;
  native.scale = 1;
  native.top = 0;
  native.mip_offset = record.top;
  return native;
}

// Top host level `level`: level 0 planned at the factor that level has.
// `top` stays, so its uploads are marked as top levels.
ImageRecord TopRecord(const ImageRecord& record, std::uint32_t level) {
  ImageRecord top = record;
  top.scale = record.scale >> level;
  top.mip_offset = level;
  return top;
}

// Moves a range of the application's levels onto the host levels of an
// image with `top` levels above them; a range from level 0 takes those too.
void HostLevels(std::uint32_t top, std::uint32_t* base, std::uint32_t* count) {
  if (*base != 0) {
    *base += top;
  } else if (*count != VK_REMAINING_MIP_LEVELS) {
    *count += top;
  }
}

template <typename Region>
void ShiftUploadLevels(std::vector<Region>* regions, std::uint32_t offset) {
  for (Region& region : *regions) {
    region.imageSubresource.mipLevel += offset;
  }
}

// The BC format an emulated ETC2/EAC format is kept in.
bool BcHostFormat(VkFormat format, VkFormat* out) {
  switch (format) {
    case VK_FORMAT_ETC2_R8G8B8_UNORM_BLOCK:
    case VK_FORMAT_ETC2_R8G8B8A1_UNORM_BLOCK:
    case VK_FORMAT_ETC2_R8G8B8A8_UNORM_BLOCK:
      *out = VK_FORMAT_BC7_UNORM_BLOCK;
      return true;
    case VK_FORMAT_ETC2_R8G8B8_SRGB_BLOCK:
    case VK_FORMAT_ETC2_R8G8B8A1_SRGB_BLOCK:
    case VK_FORMAT_ETC2_R8G8B8A8_SRGB_BLOCK:
      *out = VK_FORMAT_BC7_SRGB_BLOCK;
      return true;
    case VK_FORMAT_EAC_R11_UNORM_BLOCK:
      *out = VK_FORMAT_BC4_UNORM_BLOCK;
      return true;
    case VK_FORMAT_EAC_R11_SNORM_BLOCK:
      *out = VK_FORMAT_BC4_SNORM_BLOCK;
      return true;
    case VK_FORMAT_EAC_R11G11_UNORM_BLOCK:
      *out = VK_FORMAT_BC5_UNORM_BLOCK;
      return true;
    case VK_FORMAT_EAC_R11G11_SNORM_BLOCK:
      *out = VK_FORMAT_BC5_SNORM_BLOCK;
      return true;
    default:
      return false;
  }
}

// `now` is read under the lock that produced `totals`, so concurrent changes
// reach the trace in the order they happened.
void TraceTextureBytes(const EmulatedTextureBytes& totals, std::uint64_t now) {
  ChromeTraceWriter* const trace = ActiveProfileTrace();
  if (trace == nullptr) {
    return;
  }
  constexpr double kMegabyte = 1024.0 * 1024.0;
  trace->Counter("emulated texture (MB)", now, totals.decoded / kMegabyte);
  trace->Counter("compressed texture (MB)", now, totals.compressed / kMegabyte);
}

bool IsColorFormat(EtcFormat format) {
  return format == EtcFormat::kEtc2Rgb8 || format == EtcFormat::kEtc2Rgb8A1 ||
         format == EtcFormat::kEtc2Rgba8;
}

// A host-visible transfer buffer that stays mapped for its whole life.
// Uploads take ranges of it front to back, and once every range has been
// released it starts over from the front. Creating a buffer and destroying
// it each cost the driver a kernel call of a tenth of a millisecond or more,
// so a join's thousands of uploads share a few blocks instead.
struct StagingBlock {
  VkDevice device = VK_NULL_HANDLE;
  VkBuffer buffer = VK_NULL_HANDLE;
  VkDeviceMemory memory = VK_NULL_HANDLE;
  VkDeviceSize capacity = 0;
  std::uint8_t* mapped = nullptr;
  // First byte not yet handed out, and the ranges command buffers hold.
  VkDeviceSize head = 0;
  std::size_t live = 0;
  std::uint64_t idle_since_ns = 0;
  bool device_local = false;
  Etc2GpuBinding binding;
};

// One recorded copy's range of a staging block.
struct Staging {
  StagingBlock* block = nullptr;
  VkDeviceSize offset = 0;
};

// Ranges start on this boundary. It meets the bufferOffset rule of every
// host format and keeps ranges written by different threads off shared cache
// lines.
constexpr VkDeviceSize kStagingAlignment = 256;
// Empty blocks kept for reuse, counted in block sizes; the rest are
// destroyed.
constexpr VkDeviceSize kIdleStagingBlocks = 4;
// Decode batches kept for their buffers once they complete.
constexpr std::size_t kMaxSpareBatches = 8;
// Device-local staging for one GPU upload is capped at this many blocks,
// 128 MiB at the default block size.
constexpr VkDeviceSize kMaxGpuStagingBlocks = 8;

// A growable byte buffer that leaves new bytes uninitialized. The gather
// writes every byte it later reads, and zeroing a multi-megabyte buffer is
// itself frame-visible work.
class RawBuffer {
 public:
  void EnsureSize(std::size_t bytes) {
    if (bytes <= size_) {
      return;
    }
    // new[] on a trivial type default-initializes, so nothing is zeroed.
    data_.reset(new std::uint8_t[bytes]);
    size_ = bytes;
  }
  std::uint8_t* data() { return data_.get(); }
  std::size_t size() const { return size_; }

 private:
  std::unique_ptr<std::uint8_t[]> data_;
  std::size_t size_ = 0;
};

struct PendingUpload {
  VkDevice device = VK_NULL_HANDLE;
  VkBuffer source = VK_NULL_HANDLE;
  VkDeviceSize source_offset = 0;
  VkDeviceSize compressed = 0;
  VkDeviceSize decoded = 0;
  // Source pitch in bytes from bufferRowLength/bufferImageHeight, and the
  // bytes the region spans from `source_offset` including that padding.
  // `compressed` stays the packed size the decoder consumes.
  VkDeviceSize source_row_stride = 0;
  VkDeviceSize source_layer_stride = 0;
  VkDeviceSize source_span = 0;
  VkDeviceSize target_offset = 0;
  EtcFormat format = EtcFormat::kEtc2Rgb8;
  VkImage image = VK_NULL_HANDLE;
  std::uint32_t mip_level = 0;
  // Application-side region; `decoded` covers width x height texels.
  std::uint32_t width = 0;
  std::uint32_t height = 0;
  std::uint32_t layers = 0;
  std::uint32_t scale = 1;
  // Texels of the region inside the application mip (block-rounded
  // regions overhang it) and the host region they map to, which takes
  // `target_bytes`.
  std::uint32_t source_width = 0;
  std::uint32_t source_height = 0;
  std::uint32_t target_width = 0;
  std::uint32_t target_height = 0;
  // The region covers the whole application mip.
  bool full_mip = false;
  VkDeviceSize target_bytes = 0;
  std::uint8_t* target = nullptr;
  // Zero means the CPU decodes and scales this upload.
  std::uint32_t scale_row_blocks = 0;
  // Only the blocks are kept, for later copies into an upscaled BC image;
  // the GPU writes the texels.
  bool keep_only = false;
  // Level 0 resampled into a top level; its blocks are kept by the image's
  // own level-0 upload.
  bool top_level = false;
  // Application texel offset of the region inside its mip.
  std::uint32_t region_x = 0;
  std::uint32_t region_y = 0;
  // Part of an upscaled mip: the whole mip is scaled again from its kept
  // blocks with this region patched in, so the filter sees the texels
  // around the region. source_* and target_* then cover the whole mip.
  bool widened = false;
  // Place among the uploads and block copies of its submit, which replay in
  // that order because each may read kept blocks another writes.
  std::uint64_t order = 0;
  // The batch it was queued in; 0 when decoded on the submitting thread.
  std::uint64_t ticket = 0;
};

template <typename Region>
struct GpuCopy {
  VkBuffer staging = VK_NULL_HANDLE;
  std::vector<Region> regions;
};

struct GpuUpload {
  VkDevice device = VK_NULL_HANDLE;
  VkBuffer source = VK_NULL_HANDLE;
  VkDeviceSize source_offset = 0;
  VkDeviceSize source_span = 0;
  VkBuffer staging = VK_NULL_HANDLE;
  Etc2GpuBinding binding;
  Etc2GpuJob job;
  // A decode run before every job, whose output the scale job reads, and a
  // BC7 encode of the scale job's output, run after every job.
  bool decode = false;
  Etc2GpuJob decoding;
  bool encode = false;
  Etc2GpuJob encoding;
  // Batch entries in staging for decoding, job and encoding, in that order.
  VkDeviceSize entries = 0;
};

// Whether any of the upload's jobs runs batched, reading its staged entry.
bool UsesBatch(const GpuUpload& gpu) {
  return (gpu.decode && Etc2GpuDecoder::Batchable(gpu.decoding)) ||
         Etc2GpuDecoder::Batchable(gpu.job) ||
         (gpu.encode && Etc2GpuDecoder::Batchable(gpu.encoding));
}

// Decode, scale and optional BC encode of a scale source. The caller sets the
// source buffer, offset and span.
GpuUpload ScaleJob(VkDevice device, EtcFormat format,
                   std::uint32_t blocks_wide, std::uint32_t blocks_high,
                   std::uint32_t target_width, std::uint32_t target_height,
                   bool encode) {
  GpuUpload gpu;
  gpu.device = device;
  gpu.decode = true;
  gpu.decoding.format = format;
  gpu.decoding.blocks_wide = blocks_wide;
  gpu.decoding.blocks_high = blocks_high;
  gpu.decoding.source_row_blocks = blocks_wide;
  gpu.decoding.source_layer_blocks = blocks_wide * blocks_high;
  gpu.job.format = format;
  gpu.job.scale = true;
  gpu.job.scale_width = target_width;
  gpu.job.scale_height = target_height;
  gpu.job.blocks_wide = (target_width + 3) / 4;
  gpu.job.blocks_high = (target_height + 3) / 4;
  if (encode) {
    gpu.encode = true;
    gpu.encoding.format = format;
    gpu.encoding.rgba_source = true;
    gpu.encoding.transcode = true;
    gpu.encoding.blocks_wide = gpu.job.blocks_wide;
    gpu.encoding.blocks_high = gpu.job.blocks_high;
    gpu.encoding.source_row_blocks = gpu.job.blocks_wide;
    gpu.encoding.source_layer_blocks =
        gpu.job.blocks_wide * gpu.job.blocks_high;
  }
  return gpu;
}

struct DecodeCommands {
  VkDevice device = VK_NULL_HANDLE;
  std::uint32_t family = 0;
  VkCommandBuffer buffer = VK_NULL_HANDLE;
};

// A copy between images, replayed on the kept ETC2 blocks at submit, after
// the uploads before it have stored theirs. It writes the source region into
// staging for a GPU encode, updates the destination's kept blocks, or both.
struct BlockCopy {
  VkImage image = VK_NULL_HANDLE;
  std::uint32_t mip = 0;
  std::uint32_t mip_blocks_wide = 0;
  std::uint32_t mip_blocks_high = 0;
  std::uint32_t x = 0;
  std::uint32_t y = 0;
  std::uint32_t wide = 0;
  std::uint32_t high = 0;
  std::size_t block_bytes = 0;
  // Staging for the region's blocks, or null when only the destination's
  // kept blocks change.
  std::uint8_t* target = nullptr;
  // The target is a scale source: a header naming the mip's texels comes
  // before the blocks.
  bool scale_header = false;
  std::uint32_t texels_wide = 0;
  std::uint32_t texels_high = 0;
  // The destination whose kept blocks of `keep_mip`, `keep_blocks_wide` x
  // `keep_blocks_high` blocks, take the region at block `keep_x`, `keep_y`.
  VkImage keep = VK_NULL_HANDLE;
  std::uint32_t keep_mip = 0;
  std::uint32_t keep_x = 0;
  std::uint32_t keep_y = 0;
  std::uint32_t keep_blocks_wide = 0;
  std::uint32_t keep_blocks_high = 0;
  // As PendingUpload::order and PendingUpload::ticket.
  std::uint64_t order = 0;
  std::uint64_t ticket = 0;
};

void KeepIn(BlockCopy* copy, VkImage destination, const ImageRecord& record,
            std::uint32_t mip, VkOffset3D offset) {
  copy->keep = destination;
  copy->keep_mip = mip;
  copy->keep_x = static_cast<std::uint32_t>(std::max(offset.x, 0)) / 4;
  copy->keep_y = static_cast<std::uint32_t>(std::max(offset.y, 0)) / 4;
  copy->keep_blocks_wide =
      (std::max<std::uint32_t>(1, record.width >> mip) + 3) / 4;
  copy->keep_blocks_high =
      (std::max<std::uint32_t>(1, record.height >> mip) + 3) / 4;
}

bool IsSmallMip(const ImageRecord& record, std::uint32_t mip) {
  return std::max<std::uint32_t>(record.width >> mip, record.height >> mip) <=
         kSmallTextureMaxExtent;
}

// New images become BC: always with Compress Textures on, and while video
// memory is low with it off.
bool CompressesTextures(const HostDevice& dev) {
  return dev.bc_textures ||
         (dev.bc_fallback && dev.bc_low_memory.load(std::memory_order_acquire));
}

// Uploads the CPU decodes rather than the GPU. A decoded image beside BC
// ones is one, so its blocks are kept for copies into a BC image.
bool DecodesOnCpu(const HostDevice& dev, const ImageRecord& record) {
  const bool decoded_beside_bc =
      !record.transcoded && IsColorFormat(record.format.etc_format) &&
      record.beside_bc && dev.gpu != nullptr && dev.gpu->TranscodeExpected();
  return dev.gpu == nullptr || dev.copy_buffer == nullptr ||
         record.scale != 1 || record.may_override || decoded_beside_bc;
}

// Mips whose ETC2 blocks stay on the CPU, so a copy out of them can be
// scaled or encoded again: every mip of an upscaled image or of a colour
// image the CPU decodes, and the small mips of the rest.
bool KeepsMipBlocks(const HostDevice& dev, const ImageRecord& record,
                    std::uint32_t mip) {
  if (record.scale > 1) {
    return true;
  }
  if (!record.transcoded && IsColorFormat(record.format.etc_format) &&
      DecodesOnCpu(dev, record)) {
    return true;
  }
  return IsSmallMip(record, mip);
}

// The kept blocks that follow a copy into layer 0 of `destination`. A copy
// from another layer leaves them unknown, which a null source image records.
BlockCopy KeepCopy(VkImage source, const ImageRecord& source_record,
                   VkImage destination, const ImageRecord& destination_record,
                   const VkImageCopy& region) {
  const std::uint32_t source_mip = region.srcSubresource.mipLevel;
  BlockCopy keep;
  if (region.srcSubresource.baseArrayLayer == 0 &&
      region.srcSubresource.layerCount == 1) {
    keep.image = source;
  }
  keep.mip = source_mip;
  keep.block_bytes = EtcBlockBytes(source_record.format.etc_format);
  keep.mip_blocks_wide =
      (std::max<std::uint32_t>(1, source_record.width >> source_mip) + 3) / 4;
  keep.mip_blocks_high =
      (std::max<std::uint32_t>(1, source_record.height >> source_mip) + 3) / 4;
  keep.x = static_cast<std::uint32_t>(std::max(region.srcOffset.x, 0)) / 4;
  keep.y = static_cast<std::uint32_t>(std::max(region.srcOffset.y, 0)) / 4;
  keep.wide = (region.extent.width + 3) / 4;
  keep.high = (region.extent.height + 3) / 4;
  KeepIn(&keep, destination, destination_record,
         region.dstSubresource.mipLevel, region.dstOffset);
  return keep;
}

// A whole mip's kept blocks with `upload`'s region written in, or null when
// there are none to patch or the region does not fit them.
std::shared_ptr<const std::vector<std::uint8_t>> PatchKeptBlocks(
    const std::vector<std::uint8_t>* kept, const ImageRecord& record,
    const PendingUpload& upload, const std::uint8_t* compressed) {
  const std::uint32_t mip = upload.mip_level;
  const std::size_t block_bytes = EtcBlockBytes(upload.format);
  const std::uint32_t wide =
      (std::max<std::uint32_t>(1, record.width >> mip) + 3) / 4;
  const std::uint32_t high =
      (std::max<std::uint32_t>(1, record.height >> mip) + 3) / 4;
  const std::uint32_t x = upload.region_x / 4;
  const std::uint32_t y = upload.region_y / 4;
  const std::uint32_t region_wide = (upload.width + 3) / 4;
  const std::uint32_t region_high = (upload.height + 3) / 4;
  if (kept == nullptr || upload.layers != 1 ||
      kept->size() != std::size_t{wide} * high * block_bytes ||
      upload.region_x % 4 != 0 || upload.region_y % 4 != 0 ||
      x + region_wide > wide || y + region_high > high) {
    return nullptr;
  }
  auto patched = std::make_shared<std::vector<std::uint8_t>>(*kept);
  const std::size_t row_bytes = std::size_t{region_wide} * block_bytes;
  for (std::uint32_t row = 0; row < region_high; ++row) {
    std::memcpy(patched->data() +
                    (std::size_t{y + row} * wide + x) * block_bytes,
                compressed + row * row_bytes, row_bytes);
  }
  return patched;
}

struct CommandRecord {
  std::vector<PendingUpload> uploads;
  std::vector<BlockCopy> block_copies;
  // Recording order of the uploads and block copies above.
  std::uint64_t next_order = 0;

  void AddUploads(const std::vector<PendingUpload>& added) {
    for (const PendingUpload& upload : added) {
      uploads.push_back(upload);
      uploads.back().order = next_order++;
    }
  }

  void AddBlockCopies(const std::vector<BlockCopy>& added) {
    for (const BlockCopy& copy : added) {
      block_copies.push_back(copy);
      block_copies.back().order = next_order++;
    }
  }

  std::vector<GpuUpload> gpu_uploads;
  std::vector<DecodeCommands> decode_commands;
  std::vector<Staging> staging;
  std::vector<VkCommandBuffer> secondaries;
  // Where each of `secondaries` replays among this record's orders; its
  // uploads and block copies take that many orders from next_order.
  std::vector<std::uint64_t> secondary_orders;
  // Highest decode ticket dispatched for this command buffer. Its staging
  // must not be released before that ticket completes.
  std::uint64_t last_ticket = 0;
};

// One submit's worth of uploads, decoded off the submitting thread. The
// buffers and the upload list are owned so nothing in them depends on the
// caller's stack.
struct DecodeBatch {
  VkDevice device = VK_NULL_HANDLE;
  std::uint64_t ticket = 0;
  RawBuffer source;
  std::vector<std::uint8_t> decoded;
  // Bytes each buffer must hold. Both are grown on the dispatcher, since
  // sizing them on the submitting thread puts that cost back on the frame.
  // `decoded` stays a zeroed vector so a failed decode leaves defined bytes
  // rather than whatever the allocator handed back.
  VkDeviceSize source_bytes = 0;
  VkDeviceSize decoded_bytes = 0;
  std::vector<PendingUpload> uploads;
  // The application's mapped pointer for each upload, parallel to `uploads`.
  // Non-empty when the gather was deferred to the dispatcher, which Vulkan
  // allows: the application may not write these bytes between the submit and
  // the copy's completion. Unmapping or freeing that memory drains pending
  // decodes first, so the pointers stay dereferenceable.
  std::vector<const std::uint8_t*> deferred_sources;
  std::vector<BlockCopy> block_copies;
};

std::atomic<unsigned> g_image_logs{0};
std::atomic<unsigned> g_transcoded_image_logs{0};
std::atomic<unsigned> g_decode_logs{0};
std::atomic<unsigned> g_sampler_logs{0};
std::atomic<unsigned> g_scaled_copy_logs{0};
// Messages are literals, keyed by address.
struct FailureCounts {
  std::mutex mutex;
  std::unordered_map<const char*, std::uint64_t> counts;
};

FailureCounts& Failures() {
  static FailureCounts* failures = new FailureCounts;
  return *failures;
}

// Counts a failure; true for the first eight of each message, so a frequent
// one cannot hide a rarer one.
bool CountFailure(const char* message) {
  FailureCounts& failures = Failures();
  std::lock_guard<std::mutex> lock(failures.mutex);
  return ++failures.counts[message] <= 8;
}

void LogFailure(const char* message) {
  if (CountFailure(message)) {
    std::fprintf(stderr, "  [vulkan] ETC2 emulation: %s\n", message);
  }
}

bool CreateStagingBlock(const HostDevice& dev, VkDeviceSize size,
                        StagingBlock* block, bool device_local = false) {
  if (dev.create_buffer == nullptr || dev.allocate_memory == nullptr ||
      dev.get_buffer_memory_requirements == nullptr ||
      dev.bind_buffer_memory == nullptr || dev.map_memory == nullptr ||
      dev.destroy_buffer == nullptr || dev.free_memory == nullptr ||
      size == 0 || (device_local && dev.gpu == nullptr)) {
    return false;
  }
  VkBufferCreateInfo buffer_info{};
  buffer_info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
  buffer_info.size = size;
  buffer_info.usage =
      device_local ? VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
                         VK_BUFFER_USAGE_TRANSFER_DST_BIT |
                         VK_BUFFER_USAGE_STORAGE_BUFFER_BIT
                   : VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
  buffer_info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
  VkBuffer buffer = VK_NULL_HANDLE;
  if (dev.create_buffer(dev.device, &buffer_info, nullptr, &buffer) !=
      VK_SUCCESS) {
    return false;
  }
  VkMemoryRequirements requirements{};
  dev.get_buffer_memory_requirements(dev.device, buffer, &requirements);
  const VkMemoryPropertyFlags required =
      device_local ? VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT
                   : VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                         VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
  // Device-local staging falls back to any type the buffer allows, such as
  // host memory the GPU reads over PCIe, once video memory runs out.
  std::vector<std::uint32_t> types;
  for (const VkMemoryPropertyFlags wanted :
       {required, device_local ? VkMemoryPropertyFlags{0} : required}) {
    for (std::uint32_t index = 0; index < dev.memory.memoryTypeCount;
         ++index) {
      if ((requirements.memoryTypeBits & (1U << index)) != 0 &&
          (dev.memory.memoryTypes[index].propertyFlags & wanted) == wanted &&
          std::find(types.begin(), types.end(), index) == types.end()) {
        types.push_back(index);
      }
    }
  }
  VkDeviceMemory memory = VK_NULL_HANDLE;
  VkMemoryAllocateInfo allocate_info{};
  allocate_info.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
  allocate_info.allocationSize = requirements.size;
  void* data = nullptr;
  for (const std::uint32_t type : types) {
    allocate_info.memoryTypeIndex = type;
    if (dev.allocate_memory(dev.device, &allocate_info, nullptr, &memory) ==
        VK_SUCCESS) {
      break;
    }
    memory = VK_NULL_HANDLE;
  }
  if (memory == VK_NULL_HANDLE) {
    dev.destroy_buffer(dev.device, buffer, nullptr);
    return false;
  }
  if (dev.bind_buffer_memory(dev.device, buffer, memory, 0) != VK_SUCCESS ||
      (device_local
           ? !dev.gpu->CreateBinding(buffer, buffer, &block->binding)
           : dev.map_memory(dev.device, memory, 0, VK_WHOLE_SIZE, 0, &data) !=
                 VK_SUCCESS)) {
    dev.destroy_buffer(dev.device, buffer, nullptr);
    dev.free_memory(dev.device, memory, nullptr);
    return false;
  }
  block->device_local = device_local;
  block->device = dev.device;
  block->buffer = buffer;
  block->memory = memory;
  block->capacity = size;
  block->mapped = static_cast<std::uint8_t*>(data);
  return true;
}

#if defined(__x86_64__)
__attribute__((target("sse4.1")))
inline void CopyHostVisibleMemory(std::uint8_t* dst, const std::uint8_t* src,
                                  std::size_t bytes) {
  if ((reinterpret_cast<std::uintptr_t>(src) & 15) != 0 || bytes < 16) {
    std::memcpy(dst, src, bytes);
    return;
  }
  std::size_t i = 0;
  for (; i + 64 <= bytes; i += 64) {
    __m128i c0 = _mm_stream_load_si128(
        reinterpret_cast<__m128i*>(const_cast<std::uint8_t*>(src + i)));
    __m128i c1 = _mm_stream_load_si128(
        reinterpret_cast<__m128i*>(const_cast<std::uint8_t*>(src + i + 16)));
    __m128i c2 = _mm_stream_load_si128(
        reinterpret_cast<__m128i*>(const_cast<std::uint8_t*>(src + i + 32)));
    __m128i c3 = _mm_stream_load_si128(
        reinterpret_cast<__m128i*>(const_cast<std::uint8_t*>(src + i + 48)));
    _mm_storeu_si128(reinterpret_cast<__m128i*>(dst + i), c0);
    _mm_storeu_si128(reinterpret_cast<__m128i*>(dst + i + 16), c1);
    _mm_storeu_si128(reinterpret_cast<__m128i*>(dst + i + 32), c2);
    _mm_storeu_si128(reinterpret_cast<__m128i*>(dst + i + 48), c3);
  }
  for (; i + 16 <= bytes; i += 16) {
    __m128i c = _mm_stream_load_si128(
        reinterpret_cast<__m128i*>(const_cast<std::uint8_t*>(src + i)));
    _mm_storeu_si128(reinterpret_cast<__m128i*>(dst + i), c);
  }
  if (i < bytes) {
    std::memcpy(dst + i, src + i, bytes - i);
  }
}
#else
inline void CopyHostVisibleMemory(std::uint8_t* dst, const std::uint8_t* src,
                                  std::size_t bytes) {
  std::memcpy(dst, src, bytes);
}
#endif

// Packs each upload's compressed bytes into `destination`, dropping the row
// and layer padding the application may have asked for. Sources are parallel
// to `uploads`.
void GatherCompressed(const std::vector<PendingUpload>& uploads,
                      const std::vector<const std::uint8_t*>& sources,
                      std::uint8_t* destination) {
  VkDeviceSize offset = 0;
  for (std::size_t index = 0; index < uploads.size(); ++index) {
    const PendingUpload& upload = uploads[index];
    const std::uint8_t* source = sources[index];
    std::uint8_t* target = destination + offset;
    const VkDeviceSize compressed_layer = upload.compressed / upload.layers;
    if (upload.source_span == upload.compressed) {
      CopyHostVisibleMemory(target, source, upload.compressed);
    } else {
      const VkDeviceSize block_rows =
          (static_cast<VkDeviceSize>(upload.height) + 3) / 4;
      const VkDeviceSize packed_row = compressed_layer / block_rows;
      for (std::uint32_t layer = 0; layer < upload.layers; ++layer) {
        for (VkDeviceSize row = 0; row < block_rows; ++row) {
          CopyHostVisibleMemory(
              target + layer * compressed_layer + row * packed_row,
              source + layer * upload.source_layer_stride +
                  row * upload.source_row_stride,
              packed_row);
        }
      }
    }
    offset += upload.compressed;
  }
}

// Makes the decode's host writes to staging visible to the transfer that
// reads them. A queue submission performs the host-to-device domain operation
// only for writes that happened before it, and an asynchronous decode writes
// after the submit, so the dependency has to be recorded explicitly.
void RecordHostWriteBarrier(const HostDevice& dev,
                            VkCommandBuffer command_buffer) {
  if (dev.pipeline_barrier == nullptr) {
    return;
  }
  VkMemoryBarrier barrier{};
  barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
  barrier.srcAccessMask = VK_ACCESS_HOST_WRITE_BIT;
  barrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
  dev.pipeline_barrier(command_buffer, VK_PIPELINE_STAGE_HOST_BIT,
                       VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &barrier, 0,
                       nullptr, 0, nullptr);
}

// Freeing mapped memory unmaps it implicitly.
void DestroyStagingBlock(const HostDevice& dev, const StagingBlock& block) {
  if (block.binding.pool != VK_NULL_HANDLE && dev.gpu != nullptr) {
    dev.gpu->DestroyBinding(block.binding);
  }
  if (dev.destroy_buffer != nullptr) {
    dev.destroy_buffer(dev.device, block.buffer, nullptr);
  }
  if (dev.free_memory != nullptr) {
    dev.free_memory(dev.device, block.memory, nullptr);
  }
}

// Grows with the adaptive upscaler and shrinks with a box filter.
void ScaleRgba(const std::uint8_t* source, std::uint32_t source_width,
               std::uint32_t source_height, std::size_t stride,
               std::uint32_t width, std::uint32_t height,
               std::uint8_t* destination) {
  if (width >= source_width && height >= source_height &&
      (width > source_width || height > source_height)) {
    UpscaleRgba(source, source_width, source_height, stride, width, height,
                destination);
  } else {
    ResampleRgba(source, source_width, source_height, stride, width, height,
                 destination);
  }
}

// Maps one axis of an application region at `mip` onto the host image of a
// scaled record. A region reaching the application mip's edge reaches the
// host mip's edge; block-rounded overhang is dropped rather than scaled.
// `texels` receives the application texels inside the mip.
bool ScaledAxis(std::uint32_t base, std::uint32_t scale, std::uint32_t mip,
                std::int32_t offset, std::uint32_t extent,
                std::uint32_t* texels, std::uint32_t* host_start,
                std::uint32_t* host_end) {
  const std::uint32_t app_mip = std::max<std::uint32_t>(1, base >> mip);
  const std::uint32_t host_mip =
      std::max<std::uint32_t>(1, (base * scale) >> mip);
  if (offset < 0 || static_cast<std::uint32_t>(offset) >= app_mip) {
    return false;
  }
  const std::uint32_t app_end =
      std::min(app_mip, static_cast<std::uint32_t>(offset) + extent);
  const std::uint32_t start = static_cast<std::uint32_t>(offset) * scale;
  const std::uint32_t end =
      app_end == app_mip ? host_mip : std::min(host_mip, app_end * scale);
  if (end <= start) {
    return false;
  }
  *texels = app_end - static_cast<std::uint32_t>(offset);
  *host_start = start;
  *host_end = end;
  return true;
}

// Host-side bounds of an application region on one image; unscaled images
// keep the region as given.
bool HostRegion(const ImageRecord* record, std::uint32_t mip,
                VkOffset3D offset, VkExtent3D extent, VkOffset3D* start,
                VkOffset3D* end) {
  if (record == nullptr || record->scale <= 1) {
    *start = offset;
    *end = {offset.x + static_cast<std::int32_t>(extent.width),
            offset.y + static_cast<std::int32_t>(extent.height),
            offset.z + static_cast<std::int32_t>(extent.depth)};
    return true;
  }
  std::uint32_t texels = 0;
  std::uint32_t x0 = 0;
  std::uint32_t x1 = 0;
  std::uint32_t y0 = 0;
  std::uint32_t y1 = 0;
  if (!ScaledAxis(record->width, record->scale, mip, offset.x, extent.width,
                  &texels, &x0, &x1) ||
      !ScaledAxis(record->height, record->scale, mip, offset.y,
                  extent.height, &texels, &y0, &y1)) {
    return false;
  }
  *start = {static_cast<std::int32_t>(x0), static_cast<std::int32_t>(y0), 0};
  *end = {static_cast<std::int32_t>(x1), static_cast<std::int32_t>(y1), 1};
  return true;
}

// Splits regions of a transcoded upload so each one stages within `cap`
// bytes: first into single layers, then into bands of block rows.
template <typename Region>
bool SplitForStaging(const ImageRecord& record, std::uint32_t count,
                     const Region* regions, VkDeviceSize cap,
                     std::vector<Region>* out) {
  const auto align = [](VkDeviceSize bytes) {
    return (bytes + kStagingAlignment - 1) / kStagingAlignment *
           kStagingAlignment;
  };
  const EtcFormat format = record.format.etc_format;
  const VkDeviceSize block_bytes = EtcBlockBytes(format);
  for (std::uint32_t index = 0; index < count; ++index) {
    const Region& region = regions[index];
    const std::uint32_t width = region.imageExtent.width;
    const std::uint32_t height = region.imageExtent.height;
    const VkDeviceSize row_texels =
        region.bufferRowLength != 0 ? region.bufferRowLength : width;
    const VkDeviceSize layer_rows =
        region.bufferImageHeight != 0 ? region.bufferImageHeight : height;
    const VkDeviceSize row_stride = (row_texels + 3) / 4 * block_bytes;
    const VkDeviceSize layer_stride = row_stride * ((layer_rows + 3) / 4);
    const std::uint32_t blocks_high = (height + 3) / 4;
    const auto need = [&](std::uint32_t rows, std::uint32_t layers) {
      Etc2GpuJob job;
      job.format = format;
      job.blocks_wide = (width + 3) / 4;
      job.blocks_high = rows;
      job.layers = layers;
      job.transcode = true;
      return align((layers - 1) * layer_stride + (rows - 1) * row_stride +
                   job.blocks_wide * block_bytes) +
             align(Etc2GpuOutputBytes(job));
    };
    const std::uint32_t layers = region.imageSubresource.layerCount;
    if (width == 0 || height == 0 || layers == 0 ||
        need(blocks_high, layers) <= cap) {
      out->push_back(region);
      continue;
    }
    if (need(1, 1) > cap) {
      return false;
    }
    std::uint32_t band = 1;
    for (std::uint32_t high = blocks_high; band < high;) {
      const std::uint32_t middle = band + (high - band + 1) / 2;
      if (need(middle, 1) <= cap) {
        band = middle;
      } else {
        high = middle - 1;
      }
    }
    for (std::uint32_t layer = 0; layer < layers; ++layer) {
      for (std::uint32_t row = 0; row < blocks_high; row += band) {
        Region piece = region;
        piece.bufferOffset += layer * layer_stride + row * row_stride;
        piece.bufferImageHeight = 0;
        piece.imageSubresource.baseArrayLayer += layer;
        piece.imageSubresource.layerCount = 1;
        piece.imageOffset.y += static_cast<std::int32_t>(row * 4);
        piece.imageExtent.height = std::min(band * 4, height - row * 4);
        out->push_back(piece);
      }
    }
  }
  return true;
}

template <typename Region>
bool PlanRegions(const ImageRecord& record, VkDevice device, VkBuffer source,
                 VkImage destination, std::uint32_t count,
                 const Region* regions, std::vector<Region>* rewritten,
                 std::vector<PendingUpload>* uploads, VkDeviceSize* total) {
  *total = 0;
  if (regions == nullptr || count == 0) {
    return false;
  }
  const std::uint32_t scale = record.scale;
  for (std::uint32_t index = 0; index < count; ++index) {
    const Region& region = regions[index];
    PendingUpload upload;
    if (!Etc2UploadByteCounts(record.format.etc_format, region.imageExtent,
                              region.imageSubresource.layerCount,
                              &upload.compressed, &upload.decoded)) {
      return false;
    }
    if (scale > 1 && region.imageSubresource.layerCount != 1) {
      return false;
    }
    upload.device = device;
    upload.source = source;
    upload.source_offset = region.bufferOffset;
    upload.target_offset = *total;
    upload.format = record.format.etc_format;
    upload.image = destination;
    upload.mip_level = region.imageSubresource.mipLevel;
    upload.width = region.imageExtent.width;
    upload.height = region.imageExtent.height;
    upload.layers = region.imageSubresource.layerCount;
    upload.scale = scale;
    upload.source_width = upload.width;
    upload.source_height = upload.height;
    upload.target_width = upload.width;
    upload.target_height = upload.height;
    upload.target_bytes = upload.decoded;
    upload.region_x = static_cast<std::uint32_t>(region.imageOffset.x);
    upload.region_y = static_cast<std::uint32_t>(region.imageOffset.y);
    const VkDeviceSize row_texels =
        region.bufferRowLength != 0 ? region.bufferRowLength : upload.width;
    const VkDeviceSize layer_rows =
        region.bufferImageHeight != 0 ? region.bufferImageHeight
                                      : upload.height;
    if (row_texels < upload.width || layer_rows < upload.height) {
      return false;
    }
    const VkDeviceSize block_bytes = EtcBlockBytes(record.format.etc_format);
    const VkDeviceSize block_rows =
        (static_cast<VkDeviceSize>(upload.height) + 3) / 4;
    const VkDeviceSize packed_row =
        ((static_cast<VkDeviceSize>(upload.width) + 3) / 4) * block_bytes;
    upload.source_row_stride = ((row_texels + 3) / 4) * block_bytes;
    upload.source_layer_stride =
        upload.source_row_stride * ((layer_rows + 3) / 4);
    upload.source_span = (upload.layers - 1) * upload.source_layer_stride +
                         (block_rows - 1) * upload.source_row_stride +
                         packed_row;
    Region copy = region;
    copy.bufferOffset = *total;
    copy.bufferRowLength = 0;
    copy.bufferImageHeight = 0;
    // An upscaled image's own levels are uncompressed on the host, so a
    // block-rounded region stops at the mip's edge as a scaled one does.
    if (scale > 1 || record.mip_offset != 0) {
      const std::uint32_t mip = region.imageSubresource.mipLevel;
      const auto axis = [&](std::uint32_t base, std::int32_t offset,
                            std::uint32_t extent, std::uint32_t* source,
                            std::uint32_t* target, std::int32_t* host_offset,
                            std::uint32_t* host_extent) {
        std::uint32_t start = 0;
        std::uint32_t end = 0;
        if (!ScaledAxis(base, scale, mip, offset, extent, source, &start,
                        &end)) {
          return false;
        }
        *target = end - start;
        *host_offset = static_cast<std::int32_t>(start);
        *host_extent = end - start;
        return true;
      };
      if (!axis(record.width, region.imageOffset.x, region.imageExtent.width,
                &upload.source_width, &upload.target_width,
                &copy.imageOffset.x, &copy.imageExtent.width) ||
          !axis(record.height, region.imageOffset.y,
                region.imageExtent.height, &upload.source_height,
                &upload.target_height, &copy.imageOffset.y,
                &copy.imageExtent.height)) {
        return false;
      }
      upload.target_bytes = static_cast<VkDeviceSize>(upload.target_width) *
                            upload.target_height *
                            EtcDecodedTexelBytes(record.format.etc_format);
      upload.full_mip =
          region.imageOffset.x == 0 && region.imageOffset.y == 0 &&
          upload.source_width == std::max<std::uint32_t>(1, record.width >> mip) &&
          upload.source_height == std::max<std::uint32_t>(1, record.height >> mip);
    } else {
      const std::uint32_t mip = region.imageSubresource.mipLevel;
      upload.full_mip =
          region.imageSubresource.layerCount == 1 &&
          region.imageOffset.x == 0 && region.imageOffset.y == 0 &&
          upload.width == std::max<std::uint32_t>(1, record.width >> mip) &&
          upload.height == std::max<std::uint32_t>(1, record.height >> mip);
    }
    upload.top_level = record.mip_offset < record.top;
    rewritten->push_back(copy);
    uploads->push_back(upload);
    *total += upload.target_bytes;
  }
  return true;
}

}  // namespace

// Bumped whenever any emulation's device list changes, or a new emulation is
// built at an address a destroyed one used, so per-thread lookups stay valid.
std::atomic<std::uint64_t> g_devices_generation{1};
// Bumped with every change to an emulation's clamped samplers or top views,
// and by a new emulation, so per-thread sampler caches stay valid.
std::atomic<std::uint64_t> g_lod_generation{1};

struct VulkanEtc2Emulation::State {
  State(VkDeviceSize block_bytes, std::uint64_t idle_ns, bool background)
      : staging_block_bytes(block_bytes),
        staging_idle_ns(idle_ns),
        background_staging(background) {
    g_devices_generation.fetch_add(1, std::memory_order_acq_rel);
    g_lod_generation.fetch_add(1, std::memory_order_acq_rel);
  }

  std::mutex mutex;
  std::mutex devices_mutex;
  std::unordered_map<VkPhysicalDevice, bool> physical_devices;
  std::vector<std::unique_ptr<HostDevice>> devices;
  // A ready decoder whose VkDevice the adapter kept for the next rejoin.
  // Guarded by devices_mutex.
  struct ParkedGpuDecoder {
    VkDevice device = VK_NULL_HANDLE;
    std::unique_ptr<Etc2GpuDecoder> gpu;
    Etc2GpuSpeed speed;
    std::uint32_t decode_family = 0;
  };
  ParkedGpuDecoder parked_gpu;
  std::unordered_map<VkImage, ImageRecord> images;
  // Destroyed images a queued batch may still look up, by that batch's
  // ticket; see FindBatchImage.
  std::unordered_map<VkImage, std::uint64_t> retired_images;
  // Sum over `images`; guarded by `mutex`.
  EmulatedTextureBytes texture_bytes;
  // GPU bytes of upscaled images, and the most a small texture's upscale may
  // add to them: an eighth of video memory, 0 when unknown. Roblox sizes its
  // texture budget for the textures it sent, not for upscaled ones.
  VkDeviceSize upscaled_bytes = 0;
  VkDeviceSize upscale_budget = 0;
  // Live free video memory from VK_EXT_memory_budget, refreshed at most
  // every kVideoFreeRefreshNs. Upscales reserved since then are subtracted,
  // as the driver has not seen them yet, and KeepFree() stays free for
  // Roblox.
  VulkanEtc2Emulation::MemoryBudgetQuery budget_query;
  VkDevice budget_device = VK_NULL_HANDLE;
  std::uint32_t video_heap = VK_MAX_MEMORY_HEAPS;
  VkDeviceSize video_memory = 0;
  bool video_memory_overridden = false;
  bool video_free_known = false;
  VkDeviceSize video_free = 0;
  VkDeviceSize reserved_since_free = 0;
  std::uint64_t video_free_ns = 0;
  unsigned stepped_down_logged = 0;
  // Top level counts of upscaled images, read by every barrier the
  // application records, so it has a lock of its own. `top_images` lets a
  // session without upscaled images skip the lock.
  std::shared_mutex top_mutex;
  std::unordered_map<VkImage, std::uint32_t> top_levels;
  std::atomic<std::size_t> top_images{0};
  // Counts of `top_levels` keys per hash slot, read without the lock: a
  // barrier on an image whose slot is 0 has no top levels. 128 KiB; with 4k
  // upscaled images about 6% of other images still take the lock.
  static constexpr std::size_t kTopFilterSlots = std::size_t{1} << 16;
  std::unique_ptr<std::atomic<std::uint16_t>[]> top_filter{
      new std::atomic<std::uint16_t>[kTopFilterSlots]()};

  static std::size_t TopSlot(VkImage image) {
    std::uint64_t key = reinterpret_cast<std::uintptr_t>(image);
    key ^= key >> 29;
    return static_cast<std::size_t>((key * 0x9E3779B97F4A7C15ull) >> 48);
  }

  void AddTopLevels(VkImage image, std::uint32_t top) {
    std::unique_lock<std::shared_mutex> lock(top_mutex);
    if (top_levels.insert_or_assign(image, top).second) {
      top_filter[TopSlot(image)].fetch_add(1, std::memory_order_release);
    }
    top_images.store(top_levels.size(), std::memory_order_release);
  }

  void LogRemappedBarriers() {
    const std::uint64_t now = TraceClockNanos();
    std::uint64_t since = barrier_log_ns.load(std::memory_order_relaxed);
    if (since == 0) {
      barrier_log_ns.compare_exchange_strong(since, now,
                                             std::memory_order_relaxed);
      return;
    }
    if (now - since < kEncodeLogIntervalNs ||
        !barrier_log_ns.compare_exchange_strong(since, now,
                                                std::memory_order_relaxed)) {
      return;
    }
    std::fprintf(stderr,
                 "  [vulkan] %llu barriers on upscaled images remapped over "
                 "%.1f s\n",
                 static_cast<unsigned long long>(remapped_barriers.exchange(
                     0, std::memory_order_relaxed)),
                 static_cast<double>(now - since) / 1e9);
  }

  // Callers hold `lod_mutex` exclusively.
  void UpdatePairsPossible() {
    g_lod_generation.fetch_add(1, std::memory_order_acq_rel);
    clamped_count.store(clamped_samplers.size(), std::memory_order_release);
    pairs_possible.store(!clamped_samplers.empty() && !top_views.empty(),
                         std::memory_order_release);
  }

  // Under an exclusive `lod_mutex`, before UpdatePairsPossible.
  void AddClampedSampler(VkSampler sampler) {
    clamped_filter[ClampedSlot(sampler)].fetch_add(1,
                                                   std::memory_order_release);
  }
  void RemoveClampedSampler(VkSampler sampler) {
    clamped_filter[ClampedSlot(sampler)].fetch_sub(1,
                                                   std::memory_order_release);
  }

  // `sampler`, or its copy shifted by the top levels `view` includes.
  // Every combined image sampler write asks, so plain samplers stop at the
  // filter and repeated pairs at a per-thread cache.
  VkSampler ShiftedSampler(VkSampler sampler, VkImageView view) {
    if (clamped_filter[ClampedSlot(sampler)].load(std::memory_order_acquire) ==
        0) {
      return sampler;
    }
    struct Pair {
      const State* state = nullptr;
      std::uint64_t generation = 0;
      VkSampler sampler = VK_NULL_HANDLE;
      VkImageView view = VK_NULL_HANDLE;
      VkSampler result = VK_NULL_HANDLE;
    };
    thread_local Pair cache[16];
    const std::uint64_t generation =
        g_lod_generation.load(std::memory_order_acquire);
    Pair& slot = cache[(reinterpret_cast<std::uintptr_t>(view) >> 4 ^
                        reinterpret_cast<std::uintptr_t>(sampler) >> 4) &
                       15];
    if (slot.state == this && slot.generation == generation &&
        slot.sampler == sampler && slot.view == view) {
      return slot.result;
    }
    const VkSampler result = LookupShiftedSampler(sampler, view);
    slot = {this, generation, sampler, view, result};
    return result;
  }

  VkSampler LookupShiftedSampler(VkSampler sampler, VkImageView view) {
    std::uint32_t top = 0;
    {
      std::shared_lock<std::shared_mutex> lock(lod_mutex);
      const auto clamped = clamped_samplers.find(sampler);
      if (clamped == clamped_samplers.end()) {
        return sampler;
      }
      const auto top_view = top_views.find(view);
      NoteBound(&clamped->second, view,
                top_view == top_views.end() ? 0 : top_view->second.top);
      if (top_view == top_views.end()) {
        return sampler;
      }
      top = top_view->second.top;
      const auto it = clamped->second.shifted.find(top);
      if (it != clamped->second.shifted.end()) {
        return it->second;
      }
    }
    std::unique_lock<std::shared_mutex> lock(lod_mutex);
    const auto clamped = clamped_samplers.find(sampler);
    if (clamped == clamped_samplers.end()) {
      return sampler;
    }
    const auto it = clamped->second.shifted.find(top);
    if (it != clamped->second.shifted.end()) {
      return it->second;
    }
    const HostDevice* dev = Find(clamped->second.device);
    if (dev == nullptr || dev->create_sampler == nullptr) {
      return sampler;
    }
    // A minLod of 0 stays 0 so magnified draws still reach the top levels.
    VkSamplerCreateInfo info = clamped->second.info;
    if (info.minLod > 0) {
      info.minLod += static_cast<float>(top);
    }
    if (info.maxLod < VK_LOD_CLAMP_NONE) {
      info.maxLod += static_cast<float>(top);
    }
    VkSampler shifted = VK_NULL_HANDLE;
    if (dev->create_sampler(dev->device, &info, nullptr, &shifted) !=
        VK_SUCCESS) {
      LogFailure("could not create a sampler shifted past top levels");
      return sampler;
    }
    clamped->second.shifted.emplace(top, shifted);
    if (ShouldLog(&g_sampler_logs, 4)) {
      std::fprintf(stderr,
                   "  [vulkan] sampler lod min=%g max=%g shifted by %u for "
                   "upscaled views\n",
                   clamped->second.info.minLod, clamped->second.info.maxLod,
                   top);
    }
    return shifted;
  }

  // Logs each way a clamped sampler is bound once; a view of 0 is a
  // separate sampler descriptor. Under a shared `lod_mutex`.
  // A template only because ClampedSampler is declared further down.
  template <typename Clamped>
  void NoteBound(Clamped* clamped, VkImageView view,
                 std::uint32_t top) {
    const std::uint8_t way = view == VK_NULL_HANDLE ? kBoundSeparate
                             : top == 0             ? kBoundOwnView
                                                    : kBoundTopView;
    if ((clamped->bound_ways.fetch_or(way, std::memory_order_relaxed) &
         way) != 0 ||
        !ShouldLog(&bound_logs, kBoundLogs)) {
      return;
    }
    char how[48] = "as a separate sampler";
    if (way == kBoundOwnView) {
      std::snprintf(how, sizeof(how), "with a view without top levels");
    } else if (way == kBoundTopView) {
      std::snprintf(how, sizeof(how), "with an upscaled view (top=%u)", top);
    }
    std::fprintf(stderr, "  [vulkan] sampler lod min=%g max=%g bound %s\n",
                 clamped->info.minLod, clamped->info.maxLod, how);
  }

  // Descriptor updates also look up clamped samplers while bind logs are
  // left, even before any view has top levels.
  bool NotingBinds() const {
    return clamped_count.load(std::memory_order_acquire) != 0 &&
           bound_logs.load(std::memory_order_relaxed) < kBoundLogs;
  }

  // The application's writes, or a copy in `scratch` whose combined image
  // samplers on views with top levels use shifted samplers.
  const VkWriteDescriptorSet* ShiftWriteSamplers(
      std::uint32_t count, const VkWriteDescriptorSet* writes,
      std::vector<VkWriteDescriptorSet>* scratch,
      std::vector<std::vector<VkDescriptorImageInfo>>* images) {
    if (count == 0 || writes == nullptr ||
        (!pairs_possible.load(std::memory_order_acquire) && !NotingBinds())) {
      return writes;
    }
    for (std::uint32_t index = 0; index < count; ++index) {
      const VkWriteDescriptorSet& write = writes[index];
      const bool separate =
          write.descriptorType == VK_DESCRIPTOR_TYPE_SAMPLER;
      if ((!separate && write.descriptorType !=
                            VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER) ||
          write.pImageInfo == nullptr) {
        continue;
      }
      std::vector<VkDescriptorImageInfo> patched;
      for (std::uint32_t element = 0; element < write.descriptorCount;
           ++element) {
        const VkDescriptorImageInfo& info = write.pImageInfo[element];
        // A separate sampler's imageView is ignored and may hold anything.
        const VkSampler shifted = ShiftedSampler(
            info.sampler, separate ? VK_NULL_HANDLE : info.imageView);
        if (shifted == info.sampler) {
          continue;
        }
        if (patched.empty()) {
          patched.assign(write.pImageInfo,
                         write.pImageInfo + write.descriptorCount);
        }
        patched[element].sampler = shifted;
      }
      if (patched.empty()) {
        continue;
      }
      if (scratch->empty()) {
        scratch->assign(writes, writes + count);
        // Patched infos are pointed at, so they must not move.
        images->reserve(count);
      }
      images->push_back(std::move(patched));
      (*scratch)[index].pImageInfo = images->back().data();
    }
    return scratch->empty() ? writes : scratch->data();
  }

  // The application's template data, or a copy in `scratch` with shifted
  // samplers. Entries sit at arbitrary offsets, so they are read by memcpy.
  const void* ShiftTemplateSamplers(VkDescriptorUpdateTemplate update,
                                    const void* data,
                                    std::vector<std::uint8_t>* scratch) {
    if (data == nullptr ||
        (!pairs_possible.load(std::memory_order_acquire) && !NotingBinds())) {
      return data;
    }
    std::shared_ptr<const TemplateImages> images;
    {
      std::shared_lock<std::shared_mutex> lock(lod_mutex);
      const auto it = templates.find(update);
      if (it == templates.end()) {
        return data;
      }
      images = it->second;
    }
    const auto* bytes = static_cast<const std::uint8_t*>(data);
    for (const VkDescriptorUpdateTemplateEntry& entry : images->entries) {
      for (std::uint32_t element = 0; element < entry.descriptorCount;
           ++element) {
        const std::size_t offset = entry.offset + element * entry.stride;
        VkDescriptorImageInfo info;
        std::memcpy(&info, bytes + offset, sizeof(info));
        const VkSampler shifted = ShiftedSampler(
            info.sampler,
            entry.descriptorType == VK_DESCRIPTOR_TYPE_SAMPLER
                ? VK_NULL_HANDLE
                : info.imageView);
        if (shifted == info.sampler) {
          continue;
        }
        if (scratch->empty()) {
          scratch->assign(bytes, bytes + images->data_size);
        }
        std::memcpy(scratch->data() + offset +
                        offsetof(VkDescriptorImageInfo, sampler),
                    &shifted, sizeof(shifted));
      }
    }
    return scratch->empty() ? data : scratch->data();
  }

  // Top level count of `image`, 0 for an image without any.
  std::uint32_t TopLevelsOf(VkImage image) {
    if (top_filter[TopSlot(image)].load(std::memory_order_acquire) == 0) {
      return 0;
    }
    std::shared_lock<std::shared_mutex> lock(top_mutex);
    const auto it = top_levels.find(image);
    return it == top_levels.end() ? 0 : it->second;
  }

  void EraseTopLevels(const VkImage* images, std::size_t count) {
    if (count == 0 || top_images.load(std::memory_order_acquire) == 0) {
      return;
    }
    std::unique_lock<std::shared_mutex> lock(top_mutex);
    for (std::size_t index = 0; index < count; ++index) {
      if (top_levels.erase(images[index]) != 0) {
        top_filter[TopSlot(images[index])].fetch_sub(
            1, std::memory_order_release);
      }
    }
    top_images.store(top_levels.size(), std::memory_order_release);
  }
  // Samplers with minLod above 0, views that include top levels, and image
  // descriptor entries of update templates, all under `lod_mutex`.
  // `pairs_possible` lets descriptor updates skip the lock while either map
  // is empty.
  struct ClampedSampler {
    VkDevice device = VK_NULL_HANDLE;
    VkSamplerCreateInfo info{};
    std::map<std::uint32_t, VkSampler> shifted;
    // kBound* bits of the ways already logged.
    std::atomic<std::uint8_t> bound_ways{0};
  };
  static constexpr std::uint8_t kBoundSeparate = 1;
  static constexpr std::uint8_t kBoundOwnView = 2;
  static constexpr std::uint8_t kBoundTopView = 4;
  static constexpr std::uint8_t kBoundImmutable = 8;
  static constexpr unsigned kBoundLogs = 8;
  std::atomic<std::size_t> clamped_count{0};
  std::atomic<unsigned> bound_logs{0};
  struct TopView {
    VkDevice device = VK_NULL_HANDLE;
    std::uint32_t top = 0;
  };
  struct TemplateImages {
    VkDevice device = VK_NULL_HANDLE;
    std::size_t data_size = 0;
    std::vector<VkDescriptorUpdateTemplateEntry> entries;
  };
  std::shared_mutex lod_mutex;
  std::unordered_map<VkSampler, ClampedSampler> clamped_samplers;
  std::unordered_map<VkImageView, TopView> top_views;
  // Shared so a descriptor update reads entries without copying them.
  std::unordered_map<VkDescriptorUpdateTemplate,
                     std::shared_ptr<const TemplateImages>>
      templates;
  std::atomic<bool> pairs_possible{false};
  // Clamped samplers per hash slot, read without the lock as `top_filter`.
  static constexpr std::size_t kClampedFilterSlots = std::size_t{1} << 12;
  std::unique_ptr<std::atomic<std::uint16_t>[]> clamped_filter{
      new std::atomic<std::uint16_t>[kClampedFilterSlots]()};

  static std::size_t ClampedSlot(VkSampler sampler) {
    std::uint64_t key = reinterpret_cast<std::uintptr_t>(sampler);
    key ^= key >> 29;
    return static_cast<std::size_t>((key * 0x9E3779B97F4A7C15ull) >> 52);
  }
  // Logged every kEncodeLogIntervalNs so reporters' logs show the hook's load.
  std::atomic<std::uint64_t> remapped_barriers{0};
  std::atomic<std::uint64_t> barrier_log_ns{0};
  std::unordered_map<VkBuffer, BufferBinding> buffers;
  std::unordered_map<VkDeviceMemory, Mapping> mappings;
  std::unordered_map<VkDeviceMemory, bool> host_readable;
  std::unordered_map<VkDeviceMemory, std::uint64_t> deferred_reads;
  std::unordered_map<VkCommandBuffer, CommandRecord> commands;
  struct QueueFamily {
    VkDevice device = VK_NULL_HANDLE;
    std::uint32_t family = 0;
  };
  std::unordered_map<VkQueue, QueueFamily> queue_families;
  std::atomic<bool> has_commands{false};
  // Staging and decode commands of command buffers released before their
  // batch finished; a later release frees them once it has. Under `mutex`.
  struct ParkedRelease {
    std::uint64_t ticket = 0;
    std::vector<Staging> staging;
    std::vector<DecodeCommands> decode_commands;
  };
  std::vector<ParkedRelease> parked_releases;
  std::atomic<bool> has_parked_releases{false};
  std::optional<std::chrono::milliseconds> encoder_build_wait;
  std::atomic<int> encoders_pending{0};
  std::mutex pool_mutex;
  std::map<std::pair<VkDevice, std::uint32_t>, VkCommandPool> pools;
  // Blocks of every device, in creation order. Guarded by `mutex`; a block's
  // address is stable until it is destroyed.
  const VkDeviceSize staging_block_bytes;
  const std::uint64_t staging_idle_ns;
  const bool background_staging;
  // Blocks made by the staging thread and at an upload, for the peak log.
  std::uint64_t staging_made_ahead = 0;
  std::uint64_t staging_made_at_upload = 0;
  std::vector<std::unique_ptr<StagingBlock>> staging_blocks;
  std::atomic<bool> staging_trim_due{false};
  VkDeviceSize staging_peak_bytes = 0;
  // Heap buffers reused across submits; they only grow.
  std::mutex scratch_mutex;
  RawBuffer scratch_source;
  std::vector<std::uint8_t> scratch_decoded;
  TextureOverrides overrides = TextureOverrides::FromEnvironment();
  const std::uint32_t upscale =
      SmallTextureUpscale(std::getenv("MOCKTAIL_SMALL_TEXTURE_UPSCALE"));
  // Whether any image can have top levels.
  const bool upscales = upscale > 1 || overrides.upscales();
  const bool encode_budget =
      OnUnlessZero(std::getenv("MOCKTAIL_ETC2_ENCODE_BUDGET"));
  std::uint64_t memory_log_ns = 0;

  // What emulated textures cost, at the first image and then every
  // kEncodeLogIntervalNs while images are created, so a reporter's log
  // shows the upscale's share. Called with `mutex` held.
  std::string TakeMemoryLogLocked(std::uint64_t now) {
    if (memory_log_ns != 0 && now - memory_log_ns < kEncodeLogIntervalNs) {
      return {};
    }
    memory_log_ns = now;
    std::size_t kept = 0;
    // Small textures by the scale they got: 1x, 2x, 4x, 8x.
    std::size_t at_scale[4] = {};
    for (const auto& [image, record] : images) {
      for (const auto& blocks : record.blocks) {
        kept += blocks == nullptr ? 0 : blocks->size();
      }
      if (record.asked_scale > 1) {
        ++at_scale[std::min<std::uint32_t>(3, TopLevelCount(record.scale))];
      }
    }
    std::string budget;
    if (upscale_budget != 0) {
      budget = " (budget " + FormatBytes(upscale_budget);
      if (video_free_known) {
        budget += ", " + FormatBytes(video_free) + " free";
      }
      budget += "; ";
      if (at_scale[3] != 0) {
        budget += "8x " + std::to_string(at_scale[3]) + ", ";
      }
      budget += "4x " + std::to_string(at_scale[2]) + ", 2x " +
                std::to_string(at_scale[1]) + ", 1x " +
                std::to_string(at_scale[0]) + ")";
    }
    return "  [vulkan] ETC2 textures: " + FormatBytes(texture_bytes.decoded) +
           " on the GPU, " + FormatBytes(upscaled_bytes) + " of it upscaled" +
           budget + "; " + FormatBytes(kept) + " of blocks kept on the CPU\n";
  }

  void RefreshVideoFree() {
    VulkanEtc2Emulation::MemoryBudgetQuery query;
    std::uint32_t heap = VK_MAX_MEMORY_HEAPS;
    VkDeviceSize reserved_before = 0;
    const std::uint64_t now = TraceClockNanos();
    {
      std::lock_guard<std::mutex> lock(mutex);
      if (!budget_query || video_memory_overridden ||
          (video_free_ns != 0 && now - video_free_ns < kVideoFreeRefreshNs)) {
        return;
      }
      video_free_ns = now;
      query = budget_query;
      heap = video_heap;
      reserved_before = reserved_since_free;
    }
    VkPhysicalDeviceMemoryBudgetPropertiesEXT budget{};
    budget.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT;
    const bool known = heap < VK_MAX_MEMORY_HEAPS && query(&budget) &&
                       budget.heapBudget[heap] != 0;
    std::lock_guard<std::mutex> lock(mutex);
    video_free_known = known;
    video_free = known && budget.heapBudget[heap] > budget.heapUsage[heap]
                     ? budget.heapBudget[heap] - budget.heapUsage[heap]
                     : 0;
    // Reservations made while the query ran are not in its count.
    reserved_since_free -= std::min(reserved_since_free, reserved_before);
  }

  // Video memory upscaling leaves free: a tenth, and at least what one
  // 250 ms refresh of a loading burst can take (about 17 decoded 1024 px
  // textures with mips in a 2-core reporter's log, ~90 MiB).
  VkDeviceSize KeepFree() const {
    return std::max<VkDeviceSize>(video_memory / 10, VkDeviceSize{96} << 20);
  }

  // Free video memory under which the fallback compresses: twice
  // KeepFree(), at most 1 GiB, so a large card is not low with gigabytes
  // free. Decoded textures are up to 8x their BC size, and a 2 GB card ran
  // out at about 600 MiB of them.
  VkDeviceSize LowFree() const {
    return std::min<VkDeviceSize>(KeepFree() * 2, VkDeviceSize{1} << 30);
  }

  // With Compress Textures off, `bc_low_memory` is set under LowFree() free
  // by the driver's count and cleared over half as much again; without its
  // count, set over a fifth of video memory in textures and cleared under a
  // sixth. The gap keeps it from flipping on every image.
  void UpdateLowMemory(const HostDevice& dev) {
    if (!dev.bc_fallback || dev.gpu == nullptr || !dev.gpu->CanTranscode()) {
      return;
    }
    RefreshVideoFree();
    char text[256];
    {
      std::lock_guard<std::mutex> lock(mutex);
      const bool was = dev.bc_low_memory.load(std::memory_order_acquire);
      bool low = false;
      if (video_free_known) {
        const VkDeviceSize line = was ? LowFree() + LowFree() / 2 : LowFree();
        low = video_free < reserved_since_free + line;
      } else {
        low = video_memory != 0 &&
              texture_bytes.decoded >
                  (was ? video_memory / 6 : video_memory / 5);
      }
      if (low == was) {
        return;
      }
      dev.bc_low_memory.store(low, std::memory_order_release);
      std::snprintf(text, sizeof(text),
                    low ? "  [vulkan] video memory low (%s free, %s of "
                          "textures): compressing new textures as "
                          "BC7/BC4/BC5\n"
                        : "  [vulkan] video memory recovered (%s free, %s of "
                          "textures): new textures stay decoded again\n",
                    video_free_known ? FormatBytes(video_free).c_str()
                                     : "unknown",
                    FormatBytes(texture_bytes.decoded).c_str());
    }
    std::fputs(text, stderr);
  }

  void ReleaseUpscale(VkDeviceSize reserved) {
    std::lock_guard<std::mutex> lock(mutex);
    upscaled_bytes -= reserved;
    reserved_since_free -= std::min(reserved_since_free, reserved);
  }

  struct UpscaleRung {
    std::uint32_t scale = 1;
    VkDeviceSize cost = 0;
  };

  // Reserves the first rung that fits and returns its index, or
  // rungs.size() when none does. Unless the driver reports twice KeepFree()
  // free, textures above kSharpestMaxExtent take 4x only in the first half
  // of the budget, so the cheaper ones keep it longest.
  std::size_t ReserveUpscale(const std::vector<UpscaleRung>& rungs,
                             bool larger, std::string* log) {
    std::lock_guard<std::mutex> lock(mutex);
    std::size_t pick = 0;
    for (; pick < rungs.size(); ++pick) {
      const UpscaleRung& rung = rungs[pick];
      const auto free_after = [&](VkDeviceSize keep_free) {
        return video_free_known &&
               video_free >= reserved_since_free + rung.cost + keep_free;
      };
      const bool tight = !free_after(KeepFree() * 2);
      const VkDeviceSize limit = larger && rung.scale >= 4 && tight
                                     ? upscale_budget / 2
                                     : upscale_budget;
      const bool in_budget =
          upscale_budget == 0 || upscaled_bytes + rung.cost <= limit;
      const bool in_free = !video_free_known || free_after(KeepFree());
      if (in_budget && in_free) {
        upscaled_bytes += rung.cost;
        reserved_since_free += rung.cost;
        break;
      }
    }
    if (pick == 0) {
      return pick;
    }
    const std::uint32_t scale =
        pick < rungs.size() ? rungs[pick].scale : rungs.back().scale / 2;
    const unsigned bit = 1u << TopLevelCount(scale);
    if ((stepped_down_logged & bit) == 0) {
      stepped_down_logged |= bit;
      char text[256];
      std::snprintf(text, sizeof(text),
                    "  [vulkan] small texture upscaling stepped down to %ux: "
                    "%s of a %s budget used, %s free\n",
                    scale, FormatBytes(upscaled_bytes).c_str(),
                    FormatBytes(upscale_budget).c_str(),
                    video_free_known ? FormatBytes(video_free).c_str()
                                     : "unknown");
      *log = text;
    }
    return pick;
  }

  // Prepays an image's first full upload at probe-measured ns per block.
  // A dry budget never leaves an image decoded: it goes into debt for the
  // fast encode instead, about half the cost.
  double BudgetEncode(const HostDevice& dev, const VkImageCreateInfo& info,
                      std::uint32_t scale, bool* fast) {
    std::string line;
    double prepaid = 0;
    {
      std::lock_guard<std::mutex> lock(mutex);
      // Read under the lock so the budget and log never see time go back.
      const std::uint64_t now = TraceClockNanos();
      // The image's own levels are only transcoded; the top levels above
      // them are upscaled.
      const auto own = static_cast<double>(Etc2HostBlockCount(
          info.extent, info.mipLevels, info.arrayLayers, 1));
      const double top =
          static_cast<double>(Etc2HostBlockCount(
              info.extent, info.mipLevels, info.arrayLayers, scale)) -
          own;
      const double cost =
          own * dev.speed.transcode_ns + top * dev.speed.upscale_ns;
      CountEncode(&dev.stats, scale, info.extent, true);
      if (dev.budget.Take(cost, now)) {
        prepaid = cost;
      } else {
        // Upscales encode texels, which the fast path barely speeds up.
        prepaid = own * dev.speed.fast_transcode_ns + top * dev.speed.upscale_ns;
        dev.budget.Charge(prepaid, now);
        ++dev.stats.fast;
        *fast = true;
      }
      line = TakeEncodeLog(&dev.stats, now);
    }
    if (!line.empty()) {
      std::fputs(line.c_str(), stderr);
    }
    return prepaid;
  }

  // The application's barriers, or a copy in `scratch` whose barriers on
  // upscaled images cover their host levels.
  template <typename Barrier>
  const Barrier* RemapBarriers(std::uint32_t count, const Barrier* barriers,
                               std::vector<Barrier>* scratch) {
    if (count == 0 || barriers == nullptr ||
        top_images.load(std::memory_order_acquire) == 0) {
      return barriers;
    }
    bool candidate = false;
    for (std::uint32_t index = 0; index < count && !candidate; ++index) {
      candidate = top_filter[TopSlot(barriers[index].image)].load(
                      std::memory_order_acquire) != 0;
    }
    if (!candidate) {
      return barriers;
    }
    std::uint64_t remapped = 0;
    {
      std::shared_lock<std::shared_mutex> lock(top_mutex);
      for (std::uint32_t index = 0; index < count; ++index) {
        const auto it = top_levels.find(barriers[index].image);
        if (it == top_levels.end()) {
          continue;
        }
        if (scratch->empty()) {
          scratch->assign(barriers, barriers + count);
        }
        VkImageSubresourceRange& range = (*scratch)[index].subresourceRange;
        HostLevels(it->second, &range.baseMipLevel, &range.levelCount);
        ++remapped;
      }
    }
    if (remapped != 0) {
      remapped_barriers.fetch_add(remapped, std::memory_order_relaxed);
      LogRemappedBarriers();
    }
    return scratch->empty() ? barriers : scratch->data();
  }

  void RefundEncode(const HostDevice& dev, double prepaid,
                    std::uint32_t scale, bool fast,
                    const VkExtent3D& extent) {
    if (prepaid > 0) {
      std::lock_guard<std::mutex> lock(mutex);
      dev.budget.Refund(prepaid);
      CountEncode(&dev.stats, scale, extent, false);
      if (fast) {
        dev.stats.fast -= dev.stats.fast > 0 ? 1 : 0;
      }
    }
  }

  // Level-0 colour uploads are hashed, dumped and matched against override
  // files; the match is kept on the image so its mip levels follow.
  std::shared_ptr<const RgbaImage> FindOverride(const PendingUpload& upload,
                                                const std::uint8_t* compressed,
                                                const std::uint8_t* decoded) {
    if (!overrides.enabled() || upload.layers != 1 ||
        !IsColorFormat(upload.format)) {
      return nullptr;
    }
    std::shared_ptr<const RgbaImage> replacement;
    if (upload.mip_level == 0) {
      replacement = LookupOverride(upload, compressed, decoded);
      std::lock_guard<std::mutex> lock(mutex);
      const auto record = FindBatchImage(upload.image, upload.ticket);
      if (record != images.end()) {
        record->second.override_image = replacement;
      }
    } else {
      std::lock_guard<std::mutex> lock(mutex);
      const auto record = FindBatchImage(upload.image, upload.ticket);
      if (record != images.end()) {
        replacement = record->second.override_image;
      }
    }
    return replacement;
  }

  std::shared_ptr<const RgbaImage> LookupOverride(
      const PendingUpload& upload, const std::uint8_t* compressed,
      const std::uint8_t* decoded) {
    const std::uint64_t hash = HashBytes(compressed, upload.compressed);
    overrides.Dump(hash, upload.width, upload.height, decoded);
    return overrides.Lookup(hash);
  }

  // `picked` is level 0's override when DecodeAndEmit chose it already.
  void EmitUpload(const PendingUpload& upload, const std::uint8_t* compressed,
                  const std::uint8_t* decoded,
                  const std::shared_ptr<const RgbaImage>* picked = nullptr) {
    if (upload.keep_only) {
      StoreScaledUpload(upload, compressed);
      return;
    }
    if (upload.scale_row_blocks != 0) {
      EmitScaleSource(upload, compressed);
      return;
    }
    const std::shared_ptr<const RgbaImage> replacement =
        picked != nullptr ? *picked : FindOverride(upload, compressed, decoded);
    if (replacement != nullptr) {
      ResampleRgba(*replacement, upload.target_width, upload.target_height,
                   upload.target);
    } else if (upload.widened) {
      const std::shared_ptr<const std::vector<std::uint8_t>> blocks =
          WidenedBlocks(upload, compressed, StoreScaledUpload(upload, compressed));
      std::vector<std::uint8_t> mip(std::size_t{upload.source_width} *
                                    upload.source_height * 4);
      if (!DecodeEtcImage(upload.format, blocks->data(), blocks->size(),
                          upload.source_width, upload.source_height,
                          mip.data(), mip.size())) {
        LogFailure("could not decode a widened upload");
        return;
      }
      ScaleRgba(mip.data(), upload.source_width, upload.source_height,
                std::size_t{upload.source_width} * 4, upload.target_width,
                upload.target_height, upload.target);
    } else if (upload.scale > 1) {
      StoreScaledUpload(upload, compressed);
      ScaleRgba(decoded, upload.source_width, upload.source_height,
                std::size_t{upload.width} * 4, upload.target_width,
                upload.target_height, upload.target);
    } else {
      // The blocks are kept so a later copy into a BC image can re-encode
      // them.
      StoreScaledUpload(upload, compressed);
      if (upload.target_bytes == upload.decoded) {
        std::memcpy(upload.target, decoded, upload.decoded);
        return;
      }
      const std::size_t texel = EtcDecodedTexelBytes(upload.format);
      const std::size_t row = std::size_t{upload.target_width} * texel;
      for (std::uint32_t y = 0; y < upload.target_height; ++y) {
        std::memcpy(upload.target + y * row,
                    decoded + std::size_t{y} * upload.width * texel, row);
      }
    }
  }

  void EmitScaleSource(const PendingUpload& upload,
                       const std::uint8_t* compressed) {
    std::shared_ptr<const std::vector<std::uint8_t>> stored =
        StoreScaledUpload(upload, compressed);
    const std::size_t block_bytes = EtcBlockBytes(upload.format);
    const std::size_t pitch = std::size_t{upload.scale_row_blocks} * block_bytes;
    std::uint8_t* blocks = upload.target + kEtc2ScaleHeaderBytes;
    const std::uint32_t header[4] = {upload.source_width, upload.source_height,
                                     upload.scale_row_blocks * 4, 0};
    if (upload.widened) {
      const std::shared_ptr<const std::vector<std::uint8_t>> mip =
          WidenedBlocks(upload, compressed, std::move(stored));
      const std::size_t own = (std::size_t{upload.source_width} + 3) / 4 *
                              block_bytes;
      for (std::uint32_t row = 0; row < (upload.source_height + 3) / 4; ++row) {
        std::memcpy(blocks + row * pitch, mip->data() + row * own, own);
      }
    } else {
      const std::size_t own = (std::size_t{upload.width} + 3) / 4 * block_bytes;
      for (std::uint32_t row = 0; row < (upload.height + 3) / 4; ++row) {
        std::memcpy(blocks + row * pitch, compressed + row * own, own);
      }
    }
    std::memcpy(upload.target, header, sizeof(header));
  }

  // A widened upload's whole mip: its kept blocks with the region patched
  // in, which `stored` already is when StoreScaledUpload kept them. Without
  // kept blocks the region's edge blocks fill the rest.
  std::shared_ptr<const std::vector<std::uint8_t>> WidenedBlocks(
      const PendingUpload& upload, const std::uint8_t* compressed,
      std::shared_ptr<const std::vector<std::uint8_t>> stored) {
    if (stored != nullptr) {
      return stored;
    }
    std::shared_ptr<const std::vector<std::uint8_t>> kept;
    ImageRecord record;
    {
      std::lock_guard<std::mutex> lock(mutex);
      const auto found = FindBatchImage(upload.image, upload.ticket);
      if (found != images.end()) {
        // PatchKeptBlocks reads only the extent.
        record.width = found->second.width;
        record.height = found->second.height;
        if (upload.mip_level < found->second.blocks.size()) {
          kept = found->second.blocks[upload.mip_level];
        }
      }
    }
    const std::shared_ptr<const std::vector<std::uint8_t>> patched =
        PatchKeptBlocks(kept.get(), record, upload, compressed);
    if (patched != nullptr) {
      return patched;
    }
    LogFailure("rescaled part of an upscaled mip without its kept blocks");
    const std::size_t block_bytes = EtcBlockBytes(upload.format);
    const std::uint32_t wide = (upload.source_width + 3) / 4;
    const std::uint32_t high = (upload.source_height + 3) / 4;
    const std::uint32_t region_wide = (upload.width + 3) / 4;
    const std::uint32_t region_high = (upload.height + 3) / 4;
    const std::int32_t x = static_cast<std::int32_t>(upload.region_x / 4);
    const std::int32_t y = static_cast<std::int32_t>(upload.region_y / 4);
    auto mip =
        std::make_shared<std::vector<std::uint8_t>>(std::size_t{wide} * high * block_bytes);
    for (std::uint32_t by = 0; by < high; ++by) {
      for (std::uint32_t bx = 0; bx < wide; ++bx) {
        const std::int32_t sx = std::clamp(static_cast<std::int32_t>(bx) - x, 0,
                                           static_cast<std::int32_t>(region_wide) - 1);
        const std::int32_t sy = std::clamp(static_cast<std::int32_t>(by) - y, 0,
                                           static_cast<std::int32_t>(region_high) - 1);
        std::memcpy(mip->data() + (std::size_t{by} * wide + bx) * block_bytes,
                    compressed + (static_cast<std::size_t>(sy) * region_wide +
                                  static_cast<std::size_t>(sx)) *
                                     block_bytes,
                    block_bytes);
      }
    }
    return mip;
  }

  // Returns the patched blocks a partial upload stored, else null.
  std::shared_ptr<const std::vector<std::uint8_t>> StoreScaledUpload(
      const PendingUpload& upload, const std::uint8_t* compressed) {
    if (upload.top_level) {
      return nullptr;
    }
    if (upload.full_mip) {
      auto blocks = std::make_shared<const std::vector<std::uint8_t>>(
          compressed, compressed + upload.compressed);
      std::lock_guard<std::mutex> lock(mutex);
      const auto record = FindBatchImage(upload.image, upload.ticket);
      if (record != images.end()) {
        std::vector<std::shared_ptr<const std::vector<std::uint8_t>>>& mips =
            record->second.blocks;
        if (mips.size() <= upload.mip_level) {
          mips.resize(upload.mip_level + 1);
        }
        mips[upload.mip_level] = std::move(blocks);
      }
    } else {
      // Dropped when there is nothing to patch, so no copy reads stale
      // texels.
      std::lock_guard<std::mutex> lock(mutex);
      const auto record = FindBatchImage(upload.image, upload.ticket);
      if (record != images.end() &&
          upload.mip_level < record->second.blocks.size()) {
        std::shared_ptr<const std::vector<std::uint8_t>>& kept =
            record->second.blocks[upload.mip_level];
        kept = PatchKeptBlocks(kept.get(), record->second, upload, compressed);
        return kept;
      }
    }
    return nullptr;
  }

  struct EmitJob {
    const PendingUpload* upload = nullptr;
    const std::uint8_t* compressed = nullptr;
    const std::uint8_t* decoded = nullptr;
    bool picked = false;
    std::shared_ptr<const RgbaImage> replacement;
  };

  struct EmitQueue {
    State* state = nullptr;
    std::vector<EmitJob> jobs;
    std::atomic<std::size_t> next{0};

    void Run() {
      for (;;) {
        const std::size_t index = next.fetch_add(1, std::memory_order_relaxed);
        if (index >= jobs.size()) {
          return;
        }
        const EmitJob& job = jobs[index];
        state->EmitUpload(*job.upload, job.compressed, job.decoded,
                          job.picked ? &job.replacement : nullptr);
      }
    }
  };

  // Resampling a batch costs sixteen times the decoded texels at the default
  // upscale, so uploads are emitted across the decode worker pool. They write
  // disjoint staging ranges, and level 0 is emitted before the rest because it
  // picks the override the other mips are resampled from.
  void EmitBatch(std::vector<EmitJob> jobs, unsigned worker_count) {
    if (jobs.empty()) {
      return;
    }
    // DecodeAndEmit keeps uploads that share kept blocks in separate
    // batches, so a batch needs no order of its own.
    std::vector<EmitJob> level_zero;
    std::vector<EmitJob> rest;
    for (const EmitJob& job : jobs) {
      (job.upload->mip_level == 0 ? level_zero : rest).push_back(job);
    }
    EmitPass(std::move(level_zero), worker_count);
    EmitPass(std::move(rest), worker_count);
  }

  // Hashing level 0 is the cost, so lookups run across the decode workers.
  // The images then take their matches in order, so the last level 0 of an
  // image wins, as when they were picked one at a time.
  void PickOverrides(std::vector<EmitJob>* jobs) {
    struct Picks {
      State* state = nullptr;
      std::vector<EmitJob*> jobs;
      std::atomic<std::size_t> next{0};
    } picks;
    picks.state = this;
    for (EmitJob& job : *jobs) {
      const PendingUpload& upload = *job.upload;
      if (upload.mip_level == 0 && !upload.keep_only &&
          upload.scale_row_blocks == 0) {
        job.picked = true;
        if (upload.layers == 1 && IsColorFormat(upload.format)) {
          picks.jobs.push_back(&job);
        }
      }
    }
    if (picks.jobs.empty()) {
      return;
    }
    const auto threads = static_cast<unsigned>(std::min<std::size_t>(
        std::max(DecodeWorkerCount(), 1U), picks.jobs.size()));
    RunOnDecodeWorkers(
        [](void* context) {
          auto* picks = static_cast<Picks*>(context);
          for (;;) {
            const std::size_t index =
                picks->next.fetch_add(1, std::memory_order_relaxed);
            if (index >= picks->jobs.size()) {
              return;
            }
            EmitJob& job = *picks->jobs[index];
            job.replacement = picks->state->LookupOverride(
                *job.upload, job.compressed, job.decoded);
          }
        },
        &picks, threads);
    std::lock_guard<std::mutex> lock(mutex);
    for (const EmitJob* job : picks.jobs) {
      const auto record =
          FindBatchImage(job->upload->image, job->upload->ticket);
      if (record != images.end()) {
        record->second.override_image = job->replacement;
      }
    }
  }

  void EmitPass(std::vector<EmitJob> jobs, unsigned worker_count) {
    if (jobs.empty()) {
      return;
    }
    EmitQueue queue;
    queue.state = this;
    queue.jobs = std::move(jobs);
    const std::size_t threads =
        std::min<std::size_t>(std::max(worker_count, 1U), queue.jobs.size());
    RunOnDecodeWorkers(
        [](void* context) { static_cast<EmitQueue*>(context)->Run(); }, &queue,
        static_cast<unsigned>(threads));
  }

  VkDeviceSize MaxGpuStagingBytes() const {
    return kMaxGpuStagingBlocks * staging_block_bytes;
  }

  // Takes `size` bytes from the first block of the device with room for
  // them, or from a new block of at least `staging_block_bytes`.
  bool AcquireStaging(const HostDevice& dev, VkDeviceSize size,
                      Staging* staging, bool device_local = false) {
    const VkDeviceSize aligned =
        (size + kStagingAlignment - 1) / kStagingAlignment * kStagingAlignment;
    if (device_local && aligned > MaxGpuStagingBytes()) {
      return false;
    }
    bool taken = false;
    bool low = false;
    {
      std::lock_guard<std::mutex> lock(mutex);
      for (const auto& block : staging_blocks) {
        if (block->device == dev.device &&
            block->device_local == device_local &&
            block->capacity - block->head >= aligned) {
          *staging = {block.get(), block->head};
          block->head += aligned;
          ++block->live;
          taken = true;
          break;
        }
      }
      low = taken && StagingLow(dev.device, device_local);
    }
    if (taken) {
      if (low) {
        RequestSpare(dev.device, device_local);
      }
      return true;
    }
    // Created outside the lock, which the decode workers also take.
    auto block = std::make_unique<StagingBlock>();
    {
      const VkDeviceSize capacity = std::max(staging_block_bytes, aligned);
      TraceScope trace_scope(ActiveProfileTrace(), "etc2 staging create",
                             "texture");
      trace_scope.Arg("bytes", static_cast<std::int64_t>(capacity));
      if (!CreateStagingBlock(dev, capacity, block.get(), device_local)) {
        return false;
      }
    }
    block->head = aligned;
    block->live = 1;
    *staging = {block.get(), 0};
    if (AddStagingBlock(std::move(block), false)) {
      RequestSpare(dev.device, device_local);
    }
    return true;
  }

  // Under `mutex`. Less than half a block left of a kind leaves the staging
  // thread a burst's ~40 ms to make the next one.
  bool StagingLow(VkDevice device, bool device_local) const {
    if (!background_staging) {
      return false;
    }
    VkDeviceSize room = 0;
    for (const auto& block : staging_blocks) {
      if (block->device == device && block->device_local == device_local) {
        room += block->capacity - block->head;
      }
    }
    return room < staging_block_bytes / 2;
  }

  // Pools `block` and logs a new peak. Returns StagingLow for its kind.
  bool AddStagingBlock(std::unique_ptr<StagingBlock> block, bool ahead) {
    const VkDevice device = block->device;
    const bool device_local = block->device_local;
    char text[192] = {};
    bool low = false;
    {
      std::lock_guard<std::mutex> lock(mutex);
      ++(ahead ? staging_made_ahead : staging_made_at_upload);
      staging_blocks.push_back(std::move(block));
      VkDeviceSize total = 0;
      for (const auto& each : staging_blocks) {
        total += each->capacity;
      }
      if (total > staging_peak_bytes &&
          total > kIdleStagingBlocks * staging_block_bytes) {
        staging_peak_bytes = total;
        std::snprintf(text, sizeof(text),
                      "  [vulkan] ETC2 staging peak %s in %zu blocks (%llu "
                      "made ahead, %llu at an upload)\n",
                      FormatBytes(total).c_str(), staging_blocks.size(),
                      static_cast<unsigned long long>(staging_made_ahead),
                      static_cast<unsigned long long>(staging_made_at_upload));
      }
      low = StagingLow(device, device_local);
    }
    if (text[0] != '\0') {
      std::fputs(text, stderr);
    }
    return low;
  }

  // The staging thread. A host-visible block costs the driver 2-4 ms to make
  // and about 1 ms to free, which on the recording thread drops frames.
  // At most one spare per device and kind is pending or being made.
  struct SpareRequest {
    VkDevice device = VK_NULL_HANDLE;
    bool device_local = false;
  };
  std::mutex staging_work_mutex;
  std::condition_variable staging_work_ready;
  std::condition_variable staging_work_idle;
  // A request stays queued until its block is pooled.
  std::vector<SpareRequest> spare_requests;
  std::vector<std::unique_ptr<StagingBlock>> staging_doomed;
  bool staging_working = false;
  bool staging_stopping = false;
  std::thread staging_thread;

  // Under staging_work_mutex.
  void WakeStagingThread() {
    if (!staging_thread.joinable()) {
      staging_thread = std::thread([this] { RunStagingThread(); });
    }
    staging_work_ready.notify_one();
  }

  void RequestSpare(VkDevice device, bool device_local) {
    std::lock_guard<std::mutex> lock(staging_work_mutex);
    if (staging_stopping ||
        std::any_of(spare_requests.begin(), spare_requests.end(),
                    [&](const SpareRequest& request) {
                      return request.device == device &&
                             request.device_local == device_local;
                    })) {
      return;
    }
    spare_requests.push_back({device, device_local});
    WakeStagingThread();
  }

  void RunStagingThread() {
    std::unique_lock<std::mutex> lock(staging_work_mutex);
    for (;;) {
      staging_work_ready.wait(lock, [this] {
        return staging_stopping || !spare_requests.empty() ||
               !staging_doomed.empty();
      });
      if (!staging_doomed.empty()) {
        std::vector<std::unique_ptr<StagingBlock>> doomed;
        doomed.swap(staging_doomed);
        staging_working = true;
        lock.unlock();
        for (const auto& block : doomed) {
          TraceScope trace_scope(ActiveProfileTrace(), "etc2 staging destroy",
                                 "texture");
          if (const HostDevice* dev = Find(block->device); dev != nullptr) {
            DestroyStagingBlock(*dev, *block);
          }
        }
        lock.lock();
        staging_working = false;
      } else if (!staging_stopping) {
        const SpareRequest request = spare_requests.front();
        staging_working = true;
        lock.unlock();
        MakeSpare(request);
        lock.lock();
        spare_requests.erase(spare_requests.begin());
        staging_working = false;
      } else {
        spare_requests.clear();
        staging_work_idle.notify_all();
        return;
      }
      if (spare_requests.empty() && staging_doomed.empty()) {
        staging_work_idle.notify_all();
      }
    }
  }

  void MakeSpare(const SpareRequest& request) {
    {
      std::lock_guard<std::mutex> lock(mutex);
      if (!StagingLow(request.device, request.device_local)) {
        return;
      }
    }
    const HostDevice* dev = Find(request.device);
    if (dev == nullptr) {
      return;
    }
    auto block = std::make_unique<StagingBlock>();
    {
      TraceScope trace_scope(ActiveProfileTrace(), "etc2 staging create ahead",
                             "texture");
      if (!CreateStagingBlock(*dev, staging_block_bytes, block.get(),
                              request.device_local)) {
        return;
      }
    }
    block->idle_since_ns = TraceClockNanos();
    AddStagingBlock(std::move(block), true);
  }

  void FinishStagingWork() {
    std::unique_lock<std::mutex> lock(staging_work_mutex);
    staging_work_idle.wait(lock, [this] {
      return spare_requests.empty() && staging_doomed.empty() &&
             !staging_working;
    });
  }

  // Frees what is queued first, so no block outlives the emulation.
  void StopStagingThread() {
    std::thread worker;
    {
      std::lock_guard<std::mutex> lock(staging_work_mutex);
      staging_stopping = true;
      staging_work_ready.notify_all();
      worker = std::move(staging_thread);
    }
    if (worker.joinable()) {
      worker.join();
    }
  }

  // Returns ranges to their blocks. A block with no ranges left starts over
  // from its front.
  void ReleaseStaging(const std::vector<Staging>& released) {
    const std::uint64_t now = TraceClockNanos();
    {
      std::lock_guard<std::mutex> lock(mutex);
      for (const Staging& staging : released) {
        if (--staging.block->live == 0) {
          staging.block->head = 0;
          staging.block->idle_since_ns = now;
        }
      }
    }
    TrimIdleStaging(now);
  }

  // Keeps kIdleStagingBlocks sizes of empty blocks; frees one more per call
  // once idle staging_idle_ns, spreading driver frees over frames.
  void TrimIdleStaging(std::uint64_t now) {
    std::unique_ptr<StagingBlock> doomed;
    {
      std::lock_guard<std::mutex> lock(mutex);
      const VkDeviceSize idle_limit = kIdleStagingBlocks * staging_block_bytes;
      VkDeviceSize idle_bytes = 0;
      bool waiting = false;
      for (auto it = staging_blocks.begin(); it != staging_blocks.end();) {
        StagingBlock& block = **it;
        if (block.live != 0) {
          ++it;
          continue;
        }
        if (idle_bytes + block.capacity <= idle_limit) {
          idle_bytes += block.capacity;
          ++it;
          continue;
        }
        if (doomed == nullptr && now >= block.idle_since_ns &&
            now - block.idle_since_ns >= staging_idle_ns) {
          doomed = std::move(*it);
          it = staging_blocks.erase(it);
          continue;
        }
        waiting = true;
        ++it;
      }
      staging_trim_due.store(waiting, std::memory_order_release);
    }
    if (doomed == nullptr) {
      return;
    }
    if (background_staging) {
      std::lock_guard<std::mutex> lock(staging_work_mutex);
      if (!staging_stopping) {
        staging_doomed.push_back(std::move(doomed));
        WakeStagingThread();
        return;
      }
    }
    TraceScope trace_scope(ActiveProfileTrace(), "etc2 staging destroy",
                           "texture");
    if (const HostDevice* dev = Find(doomed->device); dev != nullptr) {
      DestroyStagingBlock(*dev, *doomed);
    }
  }

  // Every recorded barrier looks its device up, so the last hit is cached per
  // thread instead of taking `devices_mutex`.
  const HostDevice* Find(VkDevice device) {
    struct Cache {
      const State* state = nullptr;
      std::uint64_t generation = 0;
      VkDevice device = VK_NULL_HANDLE;
      const HostDevice* found = nullptr;
    };
    thread_local Cache cache;
    const std::uint64_t generation =
        g_devices_generation.load(std::memory_order_acquire);
    if (cache.state == this && cache.device == device &&
        cache.generation == generation) {
      return cache.found;
    }
    const HostDevice* found = FindMutable(device);
    cache = {this, generation, device, found};
    return found;
  }

  HostDevice* FindMutable(VkDevice device) {
    std::lock_guard<std::mutex> lock(devices_mutex);
    for (const auto& candidate : devices) {
      if (candidate->device == device) {
        return candidate.get();
      }
    }
    return nullptr;
  }

  // Stages an upload for GPU decode or transcode. Each returned copy reads
  // one device-local staging range. Decoded uploads take one range or none;
  // transcoded images have no CPU path, so their regions are split across
  // ranges under the cap.
  template <typename Region>
  bool PlanGpuUpload(const HostDevice& dev, VkCommandBuffer command_buffer,
                     const ImageRecord& record, VkBuffer source,
                     VkImage destination, std::uint32_t count,
                     const Region* regions,
                     std::vector<GpuCopy<Region>>* copies,
                     bool keep_small_mips = true) {
    copies->clear();
    if (DecodesOnCpu(dev, record)) {
      return false;
    }
    std::vector<Region> split;
    if (record.transcoded) {
      if (regions == nullptr ||
          !SplitForStaging(record, count, regions, MaxGpuStagingBytes(),
                           &split)) {
        return false;
      }
      regions = split.data();
      count = static_cast<std::uint32_t>(split.size());
    }
    std::vector<PendingUpload> uploads;
    std::vector<Region> rewritten;
    VkDeviceSize ignored = 0;
    if (!PlanRegions(record, dev.device, source, destination, count, regions,
                     &rewritten, &uploads, &ignored)) {
      return false;
    }
    std::vector<GpuUpload> gpus;
    for (const PendingUpload& upload : uploads) {
      const VkDeviceSize block_bytes = EtcBlockBytes(upload.format);
      GpuUpload gpu;
      gpu.device = dev.device;
      gpu.source = source;
      gpu.source_offset = upload.source_offset;
      gpu.source_span = upload.source_span;
      gpu.job.format = upload.format;
      gpu.job.blocks_wide = (upload.width + 3) / 4;
      gpu.job.blocks_high = (upload.height + 3) / 4;
      gpu.job.layers = upload.layers;
      gpu.job.source_row_blocks =
          static_cast<std::uint32_t>(upload.source_row_stride / block_bytes);
      gpu.job.source_layer_blocks =
          static_cast<std::uint32_t>(upload.source_layer_stride / block_bytes);
      gpu.job.transcode = record.transcoded;
      gpus.push_back(gpu);
    }
    if (!StageGpuJobs(dev, command_buffer, destination, std::move(gpus),
                      rewritten, copies)) {
      return false;
    }
    // Small mips keep their blocks on the CPU, so a copy into an upscaled
    // image can be scaled (and encoded, for BC) from them.
    std::vector<PendingUpload> kept;
    for (const PendingUpload& upload : uploads) {
      // Blocks kept by an earlier CPU fallback are refreshed, not left stale.
      if (keep_small_mips &&
          (KeepsMipBlocks(dev, record, upload.mip_level) ||
           HasKeptBlocks(destination, upload.mip_level))) {
        PendingUpload keep = upload;
        keep.keep_only = true;
        keep.decoded = 0;
        keep.target_offset = 0;
        keep.target_bytes = 0;
        keep.target = nullptr;
        kept.push_back(keep);
      }
    }
    if (!kept.empty()) {
      std::lock_guard<std::mutex> lock(mutex);
      CommandRecord& command = commands[command_buffer];
      command.AddUploads(kept);
      has_commands.store(true, std::memory_order_release);
    }
    return true;
  }

  // Ignores work still recorded in a command buffer; see BlocksWillBeKept.
  bool HasKeptBlocks(VkImage image, std::uint32_t mip) {
    std::lock_guard<std::mutex> lock(mutex);
    const auto found = images.find(image);
    return found != images.end() && mip < found->second.blocks.size() &&
           found->second.blocks[mip] != nullptr;
  }

  // Whether `image` will hold whole kept blocks of `mip` when the work
  // recorded so far in `command_buffer` replays at submit. Another command
  // buffer submitted in between is not seen; a copy then logs no blocks.
  bool BlocksWillBeKept(VkCommandBuffer command_buffer, VkImage image,
                        std::uint32_t mip) {
    std::lock_guard<std::mutex> lock(mutex);
    return BlocksWillBeKeptLocked(command_buffer, image, mip,
                                  std::numeric_limits<std::uint64_t>::max(),
                                  0);
  }

  bool BlocksWillBeKeptLocked(VkCommandBuffer command_buffer, VkImage image,
                              std::uint32_t mip, std::uint64_t before,
                              unsigned depth) {
    const auto found = images.find(image);
    if (found == images.end() || depth > 4) {
      return false;
    }
    const ImageRecord& record = found->second;
    const std::size_t bytes =
        std::size_t{(std::max<std::uint32_t>(1, record.width >> mip) + 3) / 4} *
        ((std::max<std::uint32_t>(1, record.height >> mip) + 3) / 4) *
        EtcBlockBytes(record.format.etc_format);
    bool kept = mip < record.blocks.size() && record.blocks[mip] != nullptr &&
                record.blocks[mip]->size() == bytes;
    const auto command = commands.find(command_buffer);
    if (command == commands.end()) {
      return kept;
    }
    const std::vector<PendingUpload>& uploads = command->second.uploads;
    const std::vector<BlockCopy>& copies = command->second.block_copies;
    std::size_t next_upload = 0;
    std::size_t next_copy = 0;
    while (true) {
      const bool upload_next =
          next_upload < uploads.size() &&
          uploads[next_upload].order < before &&
          (next_copy >= copies.size() ||
           uploads[next_upload].order < copies[next_copy].order);
      if (upload_next) {
        const PendingUpload& upload = uploads[next_upload++];
        if (upload.image == image && upload.mip_level == mip &&
            !upload.top_level && upload.full_mip && upload.layers == 1) {
          kept = true;
        }
        continue;
      }
      if (next_copy >= copies.size() || copies[next_copy].order >= before) {
        break;
      }
      const BlockCopy& copy = copies[next_copy++];
      if (copy.keep != image || copy.keep_mip != mip) {
        continue;
      }
      const bool whole = copy.keep_x == 0 && copy.keep_y == 0 &&
                         copy.wide == copy.keep_blocks_wide &&
                         copy.high == copy.keep_blocks_high;
      kept = (whole || kept) &&
             BlocksWillBeKeptLocked(command_buffer, copy.image, copy.mip,
                                    copy.order, depth + 1);
    }
    return kept;
  }

  // A part upload into an upscaled mip whose blocks will be kept is widened
  // to the whole mip, so the filter sees the texels around it. Overrides are
  // matched on the region, so those records are not widened.
  template <typename Region>
  void WidenPartialUploads(VkCommandBuffer command_buffer,
                           const ImageRecord& record, VkImage destination,
                           std::vector<PendingUpload>* uploads,
                           std::vector<Region>* rewritten) {
    if (record.scale <= 1 || record.may_override) {
      return;
    }
    for (std::size_t index = 0; index < uploads->size(); ++index) {
      PendingUpload& upload = (*uploads)[index];
      if (upload.full_mip || upload.layers != 1) {
        continue;
      }
      const std::uint32_t mip = upload.mip_level;
      const std::uint32_t wide = std::max<std::uint32_t>(1, record.width >> mip);
      const std::uint32_t high =
          std::max<std::uint32_t>(1, record.height >> mip);
      const bool filled_before = std::any_of(
          uploads->begin(), uploads->begin() + static_cast<std::ptrdiff_t>(index),
          [&](const PendingUpload& earlier) {
            return earlier.mip_level == mip && earlier.full_mip &&
                   earlier.layers == 1;
          });
      if (!filled_before &&
          !BlocksWillBeKept(command_buffer, destination, mip)) {
        continue;
      }
      std::uint32_t texels = 0;
      std::uint32_t start = 0;
      std::uint32_t host_wide = 0;
      std::uint32_t host_high = 0;
      if (!ScaledAxis(record.width, record.scale, mip, 0, wide, &texels,
                      &start, &host_wide) ||
          !ScaledAxis(record.height, record.scale, mip, 0, high, &texels,
                      &start, &host_high)) {
        continue;
      }
      upload.widened = true;
      upload.source_width = wide;
      upload.source_height = high;
      upload.target_width = host_wide;
      upload.target_height = host_high;
      upload.target_bytes = VkDeviceSize{host_wide} * host_high *
                            EtcDecodedTexelBytes(upload.format);
      Region& region = (*rewritten)[index];
      region.imageOffset.x = 0;
      region.imageOffset.y = 0;
      region.imageExtent.width = host_wide;
      region.imageExtent.height = host_high;
    }
  }

  // Upscaled images: the CPU only copies ETC2 blocks to staging at submit;
  // the GPU decodes, scales, then encodes BC7 for a compressed image.
  template <typename Region>
  bool PlanScaledGpuUpload(const HostDevice& dev,
                           VkCommandBuffer command_buffer,
                           const ImageRecord& record, VkBuffer source,
                           VkImage destination, std::uint32_t count,
                           const Region* regions,
                           std::vector<GpuCopy<Region>>* copies) {
    copies->clear();
    std::vector<PendingUpload> uploads;
    std::vector<Region> rewritten;
    VkDeviceSize total = 0;
    if (dev.gpu == nullptr || !dev.gpu->CanScale() ||
        dev.copy_buffer == nullptr || record.may_override ||
        !PlanRegions(record, dev.device, source, destination, count, regions,
                     &rewritten, &uploads, &total)) {
      return false;
    }
    WidenPartialUploads(command_buffer, record, destination, &uploads,
                        &rewritten);
    // Every source fits the level-0 block grid, the largest it scales from.
    const std::uint32_t row_blocks = (record.width + 3) / 4;
    const std::uint32_t rows = (record.height + 3) / 4;
    total = 0;
    for (PendingUpload& upload : uploads) {
      upload.scale_row_blocks = row_blocks;
      upload.decoded = 0;
      upload.target_offset = total;
      upload.target_bytes = kEtc2ScaleHeaderBytes +
                            VkDeviceSize{row_blocks} * rows *
                                EtcBlockBytes(upload.format);
      total += (upload.target_bytes + 3) / 4 * 4;
    }
    Staging texels;
    if (!AcquireStaging(dev, total, &texels)) {
      return false;
    }
    std::vector<GpuUpload> gpus;
    for (PendingUpload& upload : uploads) {
      upload.target =
          texels.block->mapped + texels.offset + upload.target_offset;
      GpuUpload gpu = ScaleJob(dev.device, upload.format, row_blocks, rows,
                               upload.target_width, upload.target_height,
                               record.transcoded);
      gpu.source = texels.block->buffer;
      gpu.source_offset = texels.offset + upload.target_offset;
      gpu.source_span = upload.target_bytes;
      gpus.push_back(gpu);
    }
    if (!StageGpuJobs(dev, command_buffer, destination, std::move(gpus),
                      rewritten, copies)) {
      ReleaseStaging({texels});
      return false;
    }
    Record(command_buffer, std::move(uploads), texels);
    return true;
  }

  // Uploads into an upscaled image go to its own levels, then level 0 again
  // to each top level. `emit` records a copy of host regions from staging.
  template <typename Region, typename Emit>
  void UploadImage(const HostDevice& dev, VkCommandBuffer command_buffer,
                   const ImageRecord& record, VkBuffer source,
                   VkImage destination, std::uint32_t count,
                   const Region* regions, const Emit& emit) {
    if (record.top == 0) {
      UploadRecord(dev, command_buffer, record, source, destination, count,
                   regions, emit);
      return;
    }
    UploadRecord(dev, command_buffer, NativeRecord(record), source,
                 destination, count, regions, emit);
    std::vector<Region> level_zero;
    for (std::uint32_t index = 0; regions != nullptr && index < count;
         ++index) {
      if (regions[index].imageSubresource.mipLevel == 0) {
        level_zero.push_back(regions[index]);
      }
    }
    for (std::uint32_t level = 0; !level_zero.empty() && level < record.top;
         ++level) {
      UploadRecord(dev, command_buffer, TopRecord(record, level), source,
                   destination, static_cast<std::uint32_t>(level_zero.size()),
                   level_zero.data(), emit);
    }
  }

  template <typename Region, typename Emit>
  void UploadRecord(const HostDevice& dev, VkCommandBuffer command_buffer,
                    const ImageRecord& record, VkBuffer source,
                    VkImage destination, std::uint32_t count,
                    const Region* regions, const Emit& emit) {
    const auto record_copy = [&](VkBuffer staging, std::vector<Region> host) {
      ShiftUploadLevels(&host, record.mip_offset);
      emit(staging, host);
    };
    std::vector<GpuCopy<Region>> copies;
    if (PlanGpuUpload(dev, command_buffer, record, source, destination, count,
                      regions, &copies) ||
        (record.scale > 1 &&
         PlanScaledGpuUpload(dev, command_buffer, record, source, destination,
                             count, regions, &copies))) {
      for (const GpuCopy<Region>& copy : copies) {
        record_copy(copy.staging, copy.regions);
      }
      return;
    }
    if (record.transcoded) {
      LogFailure("skipped an upload into a compressed image");
      return;
    }
    std::vector<Region> rewritten;
    std::vector<PendingUpload> uploads;
    VkDeviceSize total = 0;
    Staging staging;
    if (!PlanRegions(record, dev.device, source, destination, count, regions,
                     &rewritten, &uploads, &total)) {
      LogFailure("skipped an upload with an unsupported region");
      return;
    }
    WidenPartialUploads(command_buffer, record, destination, &uploads,
                        &rewritten);
    total = 0;
    for (std::size_t index = 0; index < uploads.size(); ++index) {
      uploads[index].target_offset = total;
      rewritten[index].bufferOffset = total;
      total += uploads[index].target_bytes;
    }
    if (!AcquireStaging(dev, total, &staging)) {
      LogFailure("could not allocate a host-visible staging buffer");
      return;
    }
    for (PendingUpload& upload : uploads) {
      upload.target =
          staging.block->mapped + staging.offset + upload.target_offset;
    }
    for (Region& region : rewritten) {
      region.bufferOffset += staging.offset;
    }
    Record(command_buffer, std::move(uploads), staging);
    RecordHostWriteBarrier(dev, command_buffer);
    record_copy(staging.block->buffer, std::move(rewritten));
  }

  // Transcoded jobs are grouped into device-local ranges under the cap.
  template <typename Region>
  bool StageGpuJobs(const HostDevice& dev, VkCommandBuffer command_buffer,
                    VkImage image, std::vector<GpuUpload> gpus,
                    const std::vector<Region>& rewritten,
                    std::vector<GpuCopy<Region>>* copies) {
    const auto align = [](VkDeviceSize bytes) {
      return (bytes + kStagingAlignment - 1) / kStagingAlignment *
             kStagingAlignment;
    };
    // Offsets are relative to the range of their group until it is staged.
    std::vector<std::vector<GpuUpload>> groups(1);
    std::vector<VkDeviceSize> totals(1, 0);
    copies->assign(1, {});
    for (std::size_t index = 0; index < gpus.size(); ++index) {
      GpuUpload& gpu = gpus[index];
      const VkDeviceSize entry_bytes =
          UsesBatch(gpu) ? align(3 * Etc2GpuDecoder::kJobEntryBytes) : 0;
      const VkDeviceSize need =
          align(gpu.source_span) +
          (gpu.decode ? align(Etc2GpuOutputBytes(gpu.decoding)) : 0) +
          align(Etc2GpuOutputBytes(gpu.job)) +
          (gpu.encode ? align(Etc2GpuOutputBytes(gpu.encoding)) : 0) +
          entry_bytes;
      if ((gpu.job.transcode || gpu.job.scale) && !groups.back().empty() &&
          totals.back() + need > MaxGpuStagingBytes()) {
        groups.emplace_back();
        totals.push_back(0);
        copies->emplace_back();
      }
      VkDeviceSize cursor = totals.back() + align(gpu.source_span);
      if (gpu.decode) {
        gpu.decoding.source_offset = totals.back() + kEtc2ScaleHeaderBytes;
        gpu.decoding.destination_offset = cursor;
        gpu.job.scale_texels_offset = cursor;
        cursor += align(Etc2GpuOutputBytes(gpu.decoding));
      }
      gpu.job.source_offset = totals.back();
      gpu.job.destination_offset = cursor;
      gpu.encoding.source_offset = gpu.job.destination_offset;
      gpu.encoding.destination_offset =
          gpu.job.destination_offset + align(Etc2GpuOutputBytes(gpu.job));
      gpu.entries = totals.back() + need - entry_bytes;
      totals.back() += need;
      const Etc2GpuJob& last = gpu.encode ? gpu.encoding : gpu.job;
      Region region = rewritten[index];
      region.bufferOffset = last.destination_offset;
      region.bufferRowLength = last.transcode || last.scale
                                   ? last.blocks_wide * 4
                                   : Etc2GpuRowTexels(last.blocks_wide);
      region.bufferImageHeight = last.blocks_high * 4;
      copies->back().regions.push_back(region);
      groups.back().push_back(gpu);
    }
    std::vector<Staging> staged;
    for (std::size_t group = 0; group < groups.size(); ++group) {
      Staging staging;
      if (!AcquireStaging(dev, totals[group], &staging, true)) {
        ReleaseStaging(staged);
        copies->clear();
        return false;
      }
      staged.push_back(staging);
      for (GpuUpload& gpu : groups[group]) {
        gpu.staging = staging.block->buffer;
        gpu.binding = staging.block->binding;
        gpu.job.source_offset += staging.offset;
        gpu.job.destination_offset += staging.offset;
        if (gpu.decode) {
          gpu.decoding.source_offset += staging.offset;
          gpu.decoding.destination_offset += staging.offset;
          gpu.job.scale_texels_offset += staging.offset;
        }
        gpu.encoding.source_offset += staging.offset;
        gpu.encoding.destination_offset += staging.offset;
        gpu.entries += staging.offset;
      }
      (*copies)[group].staging = staging.block->buffer;
      for (Region& region : (*copies)[group].regions) {
        region.bufferOffset += staging.offset;
      }
    }
    std::lock_guard<std::mutex> lock(mutex);
    const auto record = images.find(image);
    // Upscales are charged and encoded in full; only transcodes go fast.
    const bool fast = record != images.end() && record->second.fast_encode;
    double encode_ns = 0;
    double upscale_part = 0;
    const auto blocks = [](const Etc2GpuJob& job) {
      return static_cast<double>(job.blocks_wide) * job.blocks_high *
             job.layers;
    };
    for (std::vector<GpuUpload>& group : groups) {
      for (GpuUpload& gpu : group) {
        gpu.job.fast = fast;
        if (encode_budget && gpu.encode) {
          const double cost = blocks(gpu.encoding) * dev.speed.upscale_ns;
          encode_ns += cost;
          upscale_part += cost;
        } else if (encode_budget && gpu.job.transcode) {
          encode_ns += blocks(gpu.job) * (fast ? dev.speed.fast_transcode_ns
                                               : dev.speed.transcode_ns);
        }
      }
    }
    if (encode_ns > 0 && encode_budget) {
      // Re-uploads too: only the first is prepaid at creation.
      double prepaid = 0;
      if (record != images.end()) {
        prepaid = std::min(record->second.prepaid_ns, encode_ns);
        record->second.prepaid_ns -= prepaid;
      }
      dev.budget.Charge(encode_ns - prepaid, TraceClockNanos());
      dev.stats.estimated_ns += encode_ns;
      dev.stats.upscale_ns += upscale_part;
    }
    CommandRecord& command = commands[command_buffer];
    for (const std::vector<GpuUpload>& group : groups) {
      command.gpu_uploads.insert(command.gpu_uploads.end(), group.begin(),
                                 group.end());
    }
    command.staging.insert(command.staging.end(), staged.begin(),
                           staged.end());
    has_commands.store(true, std::memory_order_release);
    return true;
  }

  VkCommandBuffer RecordDecodeCommands(const HostDevice& dev,
                                       std::uint32_t family,
                                       const std::vector<GpuUpload>& uploads) {
    std::lock_guard<std::mutex> lock(pool_mutex);
    VkCommandPool& pool = pools[{dev.device, family}];
    if (pool == VK_NULL_HANDLE) {
      VkCommandPoolCreateInfo pool_info{};
      pool_info.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
      pool_info.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
      pool_info.queueFamilyIndex = family;
      if (dev.create_command_pool(dev.device, &pool_info, nullptr, &pool) !=
          VK_SUCCESS) {
        pool = VK_NULL_HANDLE;
        return VK_NULL_HANDLE;
      }
    }
    VkCommandBufferAllocateInfo allocate{};
    allocate.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    allocate.commandPool = pool;
    allocate.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    allocate.commandBufferCount = 1;
    VkCommandBuffer command_buffer = VK_NULL_HANDLE;
    if (dev.allocate_command_buffers(dev.device, &allocate, &command_buffer) !=
        VK_SUCCESS) {
      return VK_NULL_HANDLE;
    }
    VkCommandBufferBeginInfo begin{};
    begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    begin.flags = VK_COMMAND_BUFFER_USAGE_SIMULTANEOUS_USE_BIT;
    bool ok = dev.begin_command_buffer(command_buffer, &begin) == VK_SUCCESS;
    const auto barrier = [&](VkPipelineStageFlags source_stage,
                             VkAccessFlags source_access,
                             VkPipelineStageFlags destination_stage,
                             VkAccessFlags destination_access) {
      VkMemoryBarrier memory{};
      memory.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
      memory.srcAccessMask = source_access;
      memory.dstAccessMask = destination_access;
      dev.pipeline_barrier(command_buffer, source_stage, destination_stage, 0, 1,
                           &memory, 0, nullptr, 0, nullptr);
    };
    constexpr VkPipelineStageFlags kStages =
        VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
    if (ok) {
      // Host writes cover texels the CPU upscaled for an encode.
      barrier(kStages | VK_PIPELINE_STAGE_HOST_BIT,
              VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT |
                  VK_ACCESS_HOST_WRITE_BIT,
              kStages,
              VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT |
                  VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
      for (const GpuUpload& upload : uploads) {
        const VkBufferCopy copy{upload.source_offset, upload.job.source_offset,
                                upload.source_span};
        dev.copy_buffer(command_buffer, upload.source, upload.staging, 1, &copy);
      }
      // After every copy: interleaved with them, the writes cost about 1 us
      // each.
      for (const GpuUpload& upload : uploads) {
        const Etc2GpuJob entries[3] = {upload.decoding, upload.job,
                                       upload.encoding};
        if (UsesBatch(upload)) {
          ok = ok && dev.gpu->RecordJobEntries(command_buffer, upload.staging,
                                               upload.entries, entries, 3);
        }
      }
      barrier(VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
              VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
      // Small jobs share dispatches, by staging block; see RecordBatch.
      const auto record_phase = [&](std::size_t phase) {
        struct Batch {
          Etc2GpuBinding binding;
          std::vector<Etc2GpuJob> jobs;
          std::vector<VkDeviceSize> entries;
        };
        std::vector<Batch> batches;
        for (const GpuUpload& upload : uploads) {
          const Etc2GpuJob* job =
              phase == 0   ? (upload.decode ? &upload.decoding : nullptr)
              : phase == 1 ? &upload.job
                           : (upload.encode ? &upload.encoding : nullptr);
          if (job == nullptr) {
            continue;
          }
          if (!Etc2GpuDecoder::Batchable(*job)) {
            ok = ok && dev.gpu->Record(command_buffer, upload.binding, job, 1);
            continue;
          }
          auto batch = std::find_if(
              batches.begin(), batches.end(), [&](const Batch& candidate) {
                return candidate.binding.set == upload.binding.set;
              });
          if (batch == batches.end()) {
            batch = batches.insert(batches.end(), Batch{upload.binding, {}, {}});
          }
          batch->jobs.push_back(*job);
          batch->entries.push_back(upload.entries +
                                   phase * Etc2GpuDecoder::kJobEntryBytes);
        }
        for (const Batch& batch : batches) {
          ok = ok && dev.gpu->RecordBatch(command_buffer, batch.binding,
                                          batch.jobs.data(),
                                          batch.entries.data(),
                                          batch.jobs.size());
        }
      };
      record_phase(0);
      if (std::any_of(uploads.begin(), uploads.end(),
                      [](const GpuUpload& upload) { return upload.decode; })) {
        barrier(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
                VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
      }
      record_phase(1);
      if (std::any_of(uploads.begin(), uploads.end(),
                      [](const GpuUpload& upload) { return upload.encode; })) {
        barrier(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
                VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
        record_phase(2);
      }
      barrier(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
              VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT);
      ok = dev.end_command_buffer(command_buffer) == VK_SUCCESS && ok;
    }
    if (!ok) {
      dev.free_command_buffers(dev.device, pool, 1, &command_buffer);
      return VK_NULL_HANDLE;
    }
    return command_buffer;
  }

  std::vector<VkCommandBuffer> GpuDecodeCommands(
      const VkCommandBuffer* command_buffers, std::uint32_t count,
      VkQueue queue) {
    std::vector<VkCommandBuffer> out;
    ChromeTraceWriter* const trace = ActiveProfileTrace();
    const std::uint64_t start_ns = trace != nullptr ? TraceClockNanos() : 0;
    std::int64_t uploads = 0;
    std::int64_t compressed_bytes = 0;
    std::int64_t decoded_bytes = 0;
    std::int64_t recorded_buffers = 0;
    std::lock_guard<std::mutex> lock(mutex);
    const auto queue_record = queue_families.find(queue);
    const auto add = [&](VkCommandBuffer command_buffer) {
      const auto record = commands.find(command_buffer);
      if (record == commands.end() || record->second.gpu_uploads.empty()) {
        return;
      }
      if (queue_record == queue_families.end()) {
        LogFailure("GPU-decoded upload submitted to an unknown queue");
        return;
      }
      for (const GpuUpload& upload : record->second.gpu_uploads) {
        ++uploads;
        compressed_bytes += static_cast<std::int64_t>(upload.source_span);
        decoded_bytes += static_cast<std::int64_t>(Etc2GpuOutputBytes(upload.job));
      }
      const std::uint32_t family = queue_record->second.family;
      for (const DecodeCommands& recorded : record->second.decode_commands) {
        if (recorded.family == family) {
          out.push_back(recorded.buffer);
          return;
        }
      }
      ++recorded_buffers;
      const VkDevice device = record->second.gpu_uploads.front().device;
      const HostDevice* dev = Find(device);
      const VkCommandBuffer recorded =
          dev == nullptr ? VK_NULL_HANDLE
                         : RecordDecodeCommands(*dev, family,
                                                record->second.gpu_uploads);
      if (recorded == VK_NULL_HANDLE) {
        LogFailure("could not record the GPU decode commands");
        return;
      }
      record->second.decode_commands.push_back({device, family, recorded});
      out.push_back(recorded);
    };
    for (std::uint32_t index = 0; index < count; ++index) {
      add(command_buffers[index]);
      const auto record = commands.find(command_buffers[index]);
      if (record != commands.end()) {
        for (VkCommandBuffer secondary : record->second.secondaries) {
          add(secondary);
        }
      }
    }
    if (trace != nullptr && uploads > 0) {
      trace->Slice("etc2 gpu decode", "texture", start_ns, TraceClockNanos(),
                   {{"uploads", uploads},
                    {"compressed_bytes", compressed_bytes},
                    {"decoded_bytes", decoded_bytes},
                    {"recorded", recorded_buffers}});
    }
    return out;
  }

  void FreeDecodeCommands(const std::vector<DecodeCommands>& doomed) {
    if (doomed.empty()) {
      return;
    }
    std::lock_guard<std::mutex> lock(pool_mutex);
    for (const DecodeCommands& decode : doomed) {
      const HostDevice* dev = Find(decode.device);
      const auto pool = pools.find({decode.device, decode.family});
      if (dev != nullptr && pool != pools.end() &&
          dev->free_command_buffers != nullptr) {
        dev->free_command_buffers(dev->device, pool->second, 1,
                                  &decode.buffer);
      }
    }
  }

  bool RedirectImageCopy(const HostDevice& dev, VkCommandBuffer command_buffer,
                         VkImage source, VkImageLayout source_layout,
                         VkImage destination,
                         VkImageLayout destination_layout, std::uint32_t count,
                         const VkImageCopy* regions);

  // RedirectImageCopy for records already looked up. Returns false when the
  // copy can pass through with each side's mip_offset added.
  bool RedirectRecords(const HostDevice& dev, VkCommandBuffer command_buffer,
                       VkImage source, VkImageLayout source_layout,
                       const ImageRecord& source_record, bool source_found,
                       VkImage destination, VkImageLayout destination_layout,
                       const ImageRecord& destination_record,
                       bool destination_found, std::uint32_t count,
                       const VkImageCopy* regions);

  void CopyTopImageRegions(const HostDevice& dev,
                           VkCommandBuffer command_buffer, VkImage source,
                           VkImageLayout source_layout,
                           const ImageRecord& source_record, bool source_found,
                           VkImage destination,
                           VkImageLayout destination_layout,
                           const ImageRecord& destination_record,
                           bool destination_found, std::uint32_t count,
                           const VkImageCopy* regions);

  void TranscodeCopy(const HostDevice& dev, VkCommandBuffer command_buffer,
                     VkImage source_image, const ImageRecord& source,
                     VkImage destination,
                     const ImageRecord& destination_record,
                     VkImageLayout destination_layout, std::uint32_t count,
                     const VkImageCopy* regions);

  bool ScaledTranscodeCopy(const HostDevice& dev,
                           VkCommandBuffer command_buffer,
                           VkImage source_image, const ImageRecord& source,
                           VkImage destination,
                           const ImageRecord& destination_record,
                           VkImageLayout destination_layout,
                           std::uint32_t count, const VkImageCopy* regions);

  bool CopyScaledBlocks(const HostDevice& dev, VkCommandBuffer command_buffer,
                        VkImage source, VkImageLayout source_layout,
                        const ImageRecord& source_record, VkImage destination,
                        VkImageLayout destination_layout,
                        const ImageRecord& destination_record,
                        std::uint32_t count, const VkImageCopy* regions);

  bool LookupImage(const HostDevice& dev, VkImage image,
                   ImageRecord* record) {
    if (!dev.emulated) {
      return false;
    }
    std::lock_guard<std::mutex> lock(mutex);
    const auto found = images.find(image);
    if (found == images.end()) {
      return false;
    }
    *record = found->second;
    return true;
  }

  // `images.find` for batch work, with `mutex` held. A batch queued before a
  // reused handle's old image was destroyed finds nothing, so it never
  // writes that image's blocks or override into the new one.
  std::unordered_map<VkImage, ImageRecord>::iterator FindBatchImage(
      VkImage image, std::uint64_t ticket) {
    const auto found = images.find(image);
    if (found == images.end() || ticket == 0) {
      return found;
    }
    const auto retired = retired_images.find(image);
    return retired != retired_images.end() && ticket <= retired->second
               ? images.end()
               : found;
  }

  void Record(VkCommandBuffer command_buffer,
              std::vector<PendingUpload> uploads, const Staging& staging) {
    std::lock_guard<std::mutex> lock(mutex);
    CommandRecord& record = commands[command_buffer];
    record.AddUploads(uploads);
    record.staging.push_back(staging);
    has_commands.store(true, std::memory_order_release);
  }

  // Asynchronous decode. One dispatcher runs batches in the order tickets
  // were handed out, so the timeline semaphore is always signalled with an
  // increasing value and a waiter never observes a later batch's signal.
  std::mutex queue_mutex;
  std::condition_variable queue_ready;
  std::condition_variable queue_done;
  std::deque<std::unique_ptr<DecodeBatch>> queue;
  std::vector<std::unique_ptr<DecodeBatch>> spare_batches;
  std::uint64_t issued_ticket = 0;
  // Written under queue_mutex; atomic so a satisfied wait skips the lock.
  std::atomic<std::uint64_t> completed_ticket{0};
  bool stopping = false;
  std::thread dispatcher;

  // Recycles a batch's buffers; they only grow, as the scratch buffers do.
  std::unique_ptr<DecodeBatch> AcquireBatch() {
    std::lock_guard<std::mutex> lock(queue_mutex);
    if (spare_batches.empty()) {
      return std::make_unique<DecodeBatch>();
    }
    std::unique_ptr<DecodeBatch> batch = std::move(spare_batches.back());
    spare_batches.pop_back();
    batch->uploads.clear();
    return batch;
  }

  void StartDispatcher() {
    std::lock_guard<std::mutex> lock(queue_mutex);
    if (dispatcher.joinable() || stopping) {
      return;
    }
    dispatcher = std::thread([this] { RunDispatcher(); });
  }

  // Hands out the next ticket and queues the batch behind it.
  std::uint64_t Enqueue(std::unique_ptr<DecodeBatch> batch) {
    std::lock_guard<std::mutex> lock(queue_mutex);
    batch->ticket = ++issued_ticket;
    const std::uint64_t ticket = batch->ticket;
    for (PendingUpload& upload : batch->uploads) {
      upload.ticket = ticket;
    }
    for (BlockCopy& copy : batch->block_copies) {
      copy.ticket = ticket;
    }
    queue.push_back(std::move(batch));
    queue_ready.notify_one();
    return ticket;
  }

  void RunDispatcher() {
    for (;;) {
      std::unique_ptr<DecodeBatch> batch;
      {
        std::unique_lock<std::mutex> lock(queue_mutex);
        queue_ready.wait(lock, [this] { return stopping || !queue.empty(); });
        if (queue.empty()) {
          if (stopping) {
            return;
          }
          continue;
        }
        batch = std::move(queue.front());
        queue.pop_front();
      }
      RunBatch(*batch);
      {
        std::lock_guard<std::mutex> lock(queue_mutex);
        completed_ticket.store(batch->ticket, std::memory_order_release);
        if (spare_batches.size() < kMaxSpareBatches) {
          spare_batches.push_back(std::move(batch));
        }
        queue_done.notify_all();
      }
    }
  }

  void RunBatch(DecodeBatch& batch) {
    TraceScope trace_scope(ActiveProfileTrace(), "etc2 decode", "texture");
    trace_scope.Arg("uploads", static_cast<std::int64_t>(batch.uploads.size()));
    trace_scope.Arg("compressed_bytes",
                    static_cast<std::int64_t>(batch.source_bytes));
    trace_scope.Arg("decoded_bytes",
                    static_cast<std::int64_t>(batch.decoded_bytes));
    batch.source.EnsureSize(batch.source_bytes);
    if (batch.decoded.size() < batch.decoded_bytes) {
      batch.decoded.resize(batch.decoded_bytes);
    }
    if (!batch.deferred_sources.empty()) {
      GatherCompressed(batch.uploads, batch.deferred_sources,
                       batch.source.data());
      batch.deferred_sources.clear();
    }
    DecodeAndEmit(batch.uploads, batch.source.data(), batch.decoded.data(),
                  batch.block_copies);
    SignalDecoded(batch.device, batch.ticket);
  }

  void SignalDecoded(VkDevice device, std::uint64_t value) {
    const HostDevice* dev = Find(device);
    if (dev == nullptr || dev->timeline == VK_NULL_HANDLE ||
        dev->signal_semaphore == nullptr) {
      return;
    }
    VkSemaphoreSignalInfo info{};
    info.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO;
    info.semaphore = dev->timeline;
    info.value = value;
    if (dev->signal_semaphore(dev->device, &info) != VK_SUCCESS) {
      LogFailure("could not signal the decode timeline semaphore");
    }
  }

  // Decodes every layer of every upload and writes the host texels. Shared by
  // the dispatcher and by the synchronous path.
  void DecodeAndEmit(const std::vector<PendingUpload>& uploads,
                     std::uint8_t* source_base, std::uint8_t* decoded_base,
                     const std::vector<BlockCopy>& block_copies) {
    std::vector<EtcDecodeJob> jobs;
    VkDeviceSize compressed_offset = 0;
    VkDeviceSize decoded_offset = 0;
    for (const PendingUpload& upload : uploads) {
      std::uint8_t* source = source_base + compressed_offset;
      std::uint8_t* decoded = decoded_base + decoded_offset;
      const VkDeviceSize compressed_layer = upload.compressed / upload.layers;
      const VkDeviceSize decoded_layer = upload.decoded / upload.layers;
      // A widened upload decodes its whole mip when emitted; only an
      // override dump still reads the region.
      const bool decodes = upload.scale_row_blocks == 0 && !upload.keep_only &&
                           !(upload.widened && !overrides.enabled());
      for (std::uint32_t layer = 0; decodes && layer < upload.layers;
           ++layer) {
        EtcDecodeJob job;
        job.format = upload.format;
        job.source = source + layer * compressed_layer;
        job.source_bytes = compressed_layer;
        job.width = upload.width;
        job.height = upload.height;
        job.destination = decoded + layer * decoded_layer;
        job.destination_bytes = decoded_layer;
        jobs.push_back(job);
      }
      compressed_offset += upload.compressed;
      decoded_offset += upload.decoded;
      if (!upload.keep_only && ShouldLog(&g_decode_logs, 4)) {
        std::fprintf(stderr, "  [vulkan] ETC2 upload decoded %ux%u layers=%u\n",
                     upload.width, upload.height, upload.layers);
      }
    }
    DecodeEtcJobs(jobs.data(), jobs.size(), DecodeWorkerCount());
    for (const EtcDecodeJob& job : jobs) {
      if (!job.ok) {
        LogFailure("could not decode an upload layer");
      }
    }
    compressed_offset = 0;
    decoded_offset = 0;
    std::vector<EmitJob> emit_jobs;
    emit_jobs.reserve(uploads.size());
    for (const PendingUpload& upload : uploads) {
      EmitJob job;
      job.upload = &upload;
      job.compressed = source_base + compressed_offset;
      job.decoded = decoded_base + decoded_offset;
      emit_jobs.push_back(std::move(job));
      compressed_offset += upload.compressed;
      decoded_offset += upload.decoded;
    }
    // Uploads emit across the workers in runs. A run never holds two writers
    // of one mip's kept blocks, or a writer and a reader, and a copy that
    // touches a mip the run writes waits for it.
    const auto by_order = [](const auto& a, const auto& b) {
      return a.order < b.order;
    };
    std::stable_sort(emit_jobs.begin(), emit_jobs.end(),
                     [&](const EmitJob& a, const EmitJob& b) {
                       return by_order(*a.upload, *b.upload);
                     });
    // Level 0 picks the override its image's other mips are resampled from,
    // so every level 0 of the submit picks first, as when one batch emitted
    // them all ahead of the rest; runs could otherwise reorder them.
    if (overrides.enabled()) {
      PickOverrides(&emit_jobs);
    }
    std::vector<const BlockCopy*> copies;
    copies.reserve(block_copies.size());
    for (const BlockCopy& copy : block_copies) {
      copies.push_back(&copy);
    }
    std::stable_sort(copies.begin(), copies.end(),
                     [&](const BlockCopy* a, const BlockCopy* b) {
                       return by_order(*a, *b);
                     });
    using MipKey = std::pair<VkImage, std::uint32_t>;
    std::vector<EmitJob> run;
    std::set<MipKey> run_writes;
    std::set<MipKey> run_reads;
    const auto flush = [&]() {
      EmitBatch(std::move(run), DecodeWorkerCount());
      run.clear();
      run_writes.clear();
      run_reads.clear();
    };
    // Every upload but a top level's stores or patches kept blocks; a
    // widened one also reads them.
    const auto add = [&](const EmitJob& job) {
      const PendingUpload& upload = *job.upload;
      const MipKey key{upload.image, upload.mip_level};
      const bool writes = !upload.top_level;
      const bool reads = upload.widened;
      if ((writes && (run_writes.count(key) != 0 ||
                      run_reads.count(key) != 0)) ||
          (reads && run_writes.count(key) != 0)) {
        flush();
      }
      if (writes) {
        run_writes.insert(key);
      }
      if (reads) {
        run_reads.insert(key);
      }
      run.push_back(job);
    };
    std::size_t next = 0;
    for (const BlockCopy* copy : copies) {
      while (next < emit_jobs.size() &&
             emit_jobs[next].upload->order < copy->order) {
        add(emit_jobs[next++]);
      }
      const MipKey read{copy->image, copy->mip};
      const MipKey write{copy->keep, copy->keep_mip};
      if (run_writes.count(read) != 0 || run_writes.count(write) != 0 ||
          run_reads.count(write) != 0) {
        flush();
      }
      FillBlockCopy(*copy);
    }
    while (next < emit_jobs.size()) {
      add(emit_jobs[next++]);
    }
    flush();
  }

  // Writes `region` (copy.wide x copy.high blocks, or null when unknown) into
  // the destination's kept blocks. A region that covers only part of the mip
  // patches the kept blocks, and drops them when there are none to patch, so
  // no later copy reads stale texels.
  // A whole-mip `region` is moved into the kept entry.
  void KeepBlocks(const BlockCopy& copy, std::vector<std::uint8_t>* region) {
    if (copy.keep == VK_NULL_HANDLE) {
      return;
    }
    const std::size_t row_bytes = std::size_t{copy.wide} * copy.block_bytes;
    const std::size_t mip_bytes = std::size_t{copy.keep_blocks_wide} *
                                  copy.keep_blocks_high * copy.block_bytes;
    const bool fits = copy.keep_x + copy.wide <= copy.keep_blocks_wide &&
                      copy.keep_y + copy.high <= copy.keep_blocks_high;
    const bool whole = fits && copy.keep_x == 0 && copy.keep_y == 0 &&
                       copy.wide == copy.keep_blocks_wide &&
                       copy.high == copy.keep_blocks_high;
    std::lock_guard<std::mutex> lock(mutex);
    const auto record = FindBatchImage(copy.keep, copy.ticket);
    if (record == images.end()) {
      return;
    }
    auto& mips = record->second.blocks;
    if (mips.size() <= copy.keep_mip) {
      mips.resize(copy.keep_mip + 1);
    }
    std::shared_ptr<const std::vector<std::uint8_t>>& kept = mips[copy.keep_mip];
    if (region == nullptr || !fits) {
      kept = nullptr;
    } else if (whole) {
      kept = std::make_shared<const std::vector<std::uint8_t>>(
          std::move(*region));
    } else if (kept != nullptr && kept->size() == mip_bytes) {
      auto patched = std::make_shared<std::vector<std::uint8_t>>(*kept);
      for (std::uint32_t row = 0; row < copy.high; ++row) {
        std::memcpy(patched->data() +
                        (std::size_t{copy.keep_y + row} * copy.keep_blocks_wide +
                         copy.keep_x) *
                            copy.block_bytes,
                    region->data() + row * row_bytes, row_bytes);
      }
      kept = std::move(patched);
    } else {
      kept = nullptr;
    }
  }

  // Names the source of a copy written black, so a reporter's log shows
  // which textures lack kept blocks.
  void LogMissingSource(const BlockCopy& copy, const ImageRecord* source,
                        bool has_blocks) {
    if (!CountFailure("copied into a compressed image without its source")) {
      return;
    }
    if (source == nullptr) {
      std::fprintf(stderr,
                   "  [vulkan] ETC2 emulation: copied into a compressed image "
                   "without its source: %s\n",
                   copy.image == VK_NULL_HANDLE ? "a layer other than 0"
                                                : "unknown image");
      return;
    }
    const char* reason = has_blocks ? "region outside them" : "no kept blocks";
    std::fprintf(stderr,
                 "  [vulkan] ETC2 emulation: copied into a compressed image "
                 "without its source: %ux%u %s mip %u, %s\n",
                 source->width, source->height,
                 source->scale > 1
                     ? (source->transcoded ? "upscaled BC" : "upscaled RGBA8")
                     : (source->transcoded ? "BC" : "RGBA8"),
                 copy.mip, reason);
  }

  // Collected primary first, then its secondaries, so they run by order.
  void FillBlockCopies(const std::vector<BlockCopy>& block_copies) {
    std::vector<const BlockCopy*> ordered;
    ordered.reserve(block_copies.size());
    for (const BlockCopy& copy : block_copies) {
      ordered.push_back(&copy);
    }
    std::stable_sort(ordered.begin(), ordered.end(),
                     [](const BlockCopy* a, const BlockCopy* b) {
                       return a->order < b->order;
                     });
    for (const BlockCopy* copy : ordered) {
      FillBlockCopy(*copy);
    }
  }

  void FillBlockCopy(const BlockCopy& copy) {
    const std::size_t row_bytes = std::size_t{copy.wide} * copy.block_bytes;
    std::uint8_t* const target =
        copy.target == nullptr
            ? nullptr
            : copy.target + (copy.scale_header ? kEtc2ScaleHeaderBytes : 0);
    if (copy.scale_header && copy.target != nullptr) {
      const std::uint32_t header[4] = {copy.texels_wide, copy.texels_high,
                                       copy.wide * 4, 0};
      std::memcpy(copy.target, header, sizeof(header));
    }
    std::shared_ptr<const std::vector<std::uint8_t>> blocks;
    ImageRecord source;
    bool found = false;
    {
      std::lock_guard<std::mutex> lock(mutex);
      const auto record = FindBatchImage(copy.image, copy.ticket);
      if (record != images.end()) {
        found = true;
        // Only what the log names; the blocks and override stay behind.
        source.width = record->second.width;
        source.height = record->second.height;
        source.scale = record->second.scale;
        source.transcoded = record->second.transcoded;
        if (copy.mip < record->second.blocks.size()) {
          blocks = record->second.blocks[copy.mip];
        }
      }
    }
    if (blocks == nullptr || copy.x + copy.wide > copy.mip_blocks_wide ||
        copy.y + copy.high > copy.mip_blocks_high ||
        blocks->size() < std::size_t{copy.mip_blocks_wide} *
                             copy.mip_blocks_high * copy.block_bytes) {
      if (target != nullptr) {
        LogMissingSource(copy, found ? &source : nullptr, blocks != nullptr);
        std::memset(target, 0, row_bytes * copy.high);
      }
      KeepBlocks(copy, nullptr);
      return;
    }
    std::vector<std::uint8_t> region(row_bytes * copy.high);
    for (std::uint32_t row = 0; row < copy.high; ++row) {
      std::memcpy(region.data() + row * row_bytes,
                  blocks->data() +
                      (std::size_t{copy.y + row} * copy.mip_blocks_wide +
                       copy.x) *
                          copy.block_bytes,
                  row_bytes);
    }
    if (target != nullptr) {
      std::memcpy(target, region.data(), region.size());
    }
    KeepBlocks(copy, &region);
  }

  std::uint64_t IssuedTicket() {
    std::lock_guard<std::mutex> lock(queue_mutex);
    return issued_ticket;
  }

  std::uint64_t CompletedTicket() {
    return completed_ticket.load(std::memory_order_acquire);
  }

  // The last queued batch that touches an image `copies` read or write.
  std::uint64_t TicketTouching(const std::vector<BlockCopy>& copies) {
    std::lock_guard<std::mutex> lock(mutex);
    std::uint64_t ticket = 0;
    for (const BlockCopy& copy : copies) {
      for (const VkImage image : {copy.image, copy.keep}) {
        const auto found = images.find(image);
        if (found != images.end()) {
          ticket = std::max(ticket, found->second.ticket);
        }
      }
    }
    return ticket;
  }

  // Called with `mutex` held, after `ticket` is queued.
  void RememberTickets(const std::vector<VkImage>& touched,
                       std::uint64_t ticket) {
    for (const VkImage image : touched) {
      const auto found = images.find(image);
      if (found != images.end()) {
        found->second.ticket = ticket;
      }
    }
  }

  // Blocks until every batch up to `ticket` has been decoded and emitted.
  void WaitForTicket(std::uint64_t ticket) {
    // Every command-buffer reset lands here, almost always after its decode.
    if (ticket == 0 ||
        completed_ticket.load(std::memory_order_acquire) >= ticket) {
      return;
    }
    std::unique_lock<std::mutex> lock(queue_mutex);
    queue_done.wait(lock, [this, ticket] {
      return completed_ticket.load(std::memory_order_relaxed) >= ticket ||
             stopping;
    });
  }

  void WaitForReadsOf(VkDeviceMemory memory) {
    std::uint64_t ticket = 0;
    {
      std::lock_guard<std::mutex> lock(mutex);
      const auto found = deferred_reads.find(memory);
      if (found == deferred_reads.end()) {
        return;
      }
      ticket = found->second;
    }
    WaitForTicket(ticket);
    std::lock_guard<std::mutex> lock(mutex);
    const auto found = deferred_reads.find(memory);
    if (found != deferred_reads.end() && found->second <= ticket) {
      deferred_reads.erase(found);
    }
  }

  // Blocks until nothing is queued or in flight.
  void DrainDecodes() {
    std::uint64_t ticket = 0;
    {
      std::lock_guard<std::mutex> lock(queue_mutex);
      ticket = issued_ticket;
    }
    WaitForTicket(ticket);
  }

  void StopDispatcher() {
    std::thread worker;
    {
      std::lock_guard<std::mutex> lock(queue_mutex);
      stopping = true;
      queue_ready.notify_all();
      queue_done.notify_all();
      worker = std::move(dispatcher);
    }
    if (worker.joinable()) {
      worker.join();
    }
  }
};

VulkanEtc2Emulation::VulkanEtc2Emulation(VkDeviceSize staging_block_bytes,
                                         std::uint64_t staging_idle_ns,
                                         bool background_staging)
    : state_(new State(staging_block_bytes, staging_idle_ns,
                       background_staging)) {}

VulkanEtc2Emulation::~VulkanEtc2Emulation() {
  state_->StopDispatcher();
  state_->StopStagingThread();
  delete state_;
}

void VulkanEtc2Emulation::FinishStagingWork() { state_->FinishStagingWork(); }

bool VulkanEtc2Emulation::PhysicalDeviceNeedsEmulation(
    VkPhysicalDevice physical_device, PFN_vkGetPhysicalDeviceFeatures host) {
  if (EmulationDisabledByEnvironment() || host == nullptr ||
      physical_device == VK_NULL_HANDLE) {
    return false;
  }
  {
    std::lock_guard<std::mutex> lock(state_->mutex);
    const auto found = state_->physical_devices.find(physical_device);
    if (found != state_->physical_devices.end()) {
      return found->second;
    }
  }
  VkPhysicalDeviceFeatures features{};
  host(physical_device, &features);
  const bool needed = features.textureCompressionETC2 != VK_TRUE;
  std::lock_guard<std::mutex> lock(state_->mutex);
  state_->physical_devices[physical_device] = needed;
  return needed;
}

void VulkanEtc2Emulation::RegisterDevice(
    VkDevice device, VkPhysicalDevice physical_device, bool emulated,
    const VkPhysicalDeviceMemoryProperties& memory,
    PFN_vkGetDeviceProcAddr get_device_proc_addr, bool timeline_semaphore,
    bool bc_textures, bool bc_fallback) {
  static_cast<void>(physical_device);
  if (device == VK_NULL_HANDLE || get_device_proc_addr == nullptr) {
    return;
  }
  auto dev = std::make_unique<HostDevice>();
  const auto get = get_device_proc_addr;
  dev->device = device;
  dev->emulated = emulated;
  dev->bc_textures = emulated && bc_textures;
  dev->bc_fallback = emulated && !bc_textures && bc_fallback;
  dev->memory = memory;
  if (emulated) {
    VkDeviceSize video_memory = 0;
    std::uint32_t video_heap = VK_MAX_MEMORY_HEAPS;
    for (std::uint32_t heap = 0;
         heap < memory.memoryHeapCount && heap < VK_MAX_MEMORY_HEAPS; ++heap) {
      if ((memory.memoryHeaps[heap].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) !=
              0 &&
          memory.memoryHeaps[heap].size > video_memory) {
        video_memory = memory.memoryHeaps[heap].size;
        video_heap = heap;
      }
    }
    // Lets a large card act as a small one; the driver's free memory is then
    // not read.
    const std::uint64_t overridden =
        VideoMemoryOverrideMib(std::getenv("MOCKTAIL_ETC2_VIDEO_MEMORY_MB"));
    if (overridden != 0) {
      video_memory = overridden << 20;
    }
    std::lock_guard<std::mutex> lock(state_->mutex);
    state_->video_memory = video_memory;
    state_->video_heap = video_heap;
    state_->video_memory_overridden = overridden != 0;
    state_->upscale_budget = video_memory / 8;
  }
  dev->create_image = DeviceProc<PFN_vkCreateImage>(get, device, "vkCreateImage");
  dev->destroy_image =
      DeviceProc<PFN_vkDestroyImage>(get, device, "vkDestroyImage");
  dev->create_image_view =
      DeviceProc<PFN_vkCreateImageView>(get, device, "vkCreateImageView");
  dev->bind_buffer_memory =
      DeviceProc<PFN_vkBindBufferMemory>(get, device, "vkBindBufferMemory");
  dev->bind_buffer_memory2 = DeviceProc<PFN_vkBindBufferMemory2>(
      get, device, "vkBindBufferMemory2", "vkBindBufferMemory2KHR");
  dev->map_memory = DeviceProc<PFN_vkMapMemory>(get, device, "vkMapMemory");
  dev->map_memory2 = DeviceProc<PFN_vkMapMemory2>(get, device, "vkMapMemory2",
                                                  "vkMapMemory2KHR");
  dev->unmap_memory =
      DeviceProc<PFN_vkUnmapMemory>(get, device, "vkUnmapMemory");
  dev->unmap_memory2 = DeviceProc<PFN_vkUnmapMemory2>(
      get, device, "vkUnmapMemory2", "vkUnmapMemory2KHR");
  dev->free_memory = DeviceProc<PFN_vkFreeMemory>(get, device, "vkFreeMemory");
  dev->destroy_buffer =
      DeviceProc<PFN_vkDestroyBuffer>(get, device, "vkDestroyBuffer");
  dev->copy_buffer_to_image = DeviceProc<PFN_vkCmdCopyBufferToImage>(
      get, device, "vkCmdCopyBufferToImage");
  dev->copy_buffer_to_image2 = DeviceProc<PFN_vkCmdCopyBufferToImage2>(
      get, device, "vkCmdCopyBufferToImage2", "vkCmdCopyBufferToImage2KHR");
  dev->copy_image = DeviceProc<PFN_vkCmdCopyImage>(get, device, "vkCmdCopyImage");
  dev->copy_image2 = DeviceProc<PFN_vkCmdCopyImage2>(
      get, device, "vkCmdCopyImage2", "vkCmdCopyImage2KHR");
  dev->blit_image = DeviceProc<PFN_vkCmdBlitImage>(get, device, "vkCmdBlitImage");
  dev->execute_commands =
      DeviceProc<PFN_vkCmdExecuteCommands>(get, device, "vkCmdExecuteCommands");
  dev->create_buffer =
      DeviceProc<PFN_vkCreateBuffer>(get, device, "vkCreateBuffer");
  dev->allocate_memory =
      DeviceProc<PFN_vkAllocateMemory>(get, device, "vkAllocateMemory");
  dev->get_buffer_memory_requirements =
      DeviceProc<PFN_vkGetBufferMemoryRequirements>(
          get, device, "vkGetBufferMemoryRequirements");
  dev->pipeline_barrier =
      DeviceProc<PFN_vkCmdPipelineBarrier>(get, device, "vkCmdPipelineBarrier");
  dev->create_sampler =
      DeviceProc<PFN_vkCreateSampler>(get, device, "vkCreateSampler");
  dev->create_descriptor_set_layout =
      DeviceProc<PFN_vkCreateDescriptorSetLayout>(
          get, device, "vkCreateDescriptorSetLayout");
  dev->pipeline_barrier2 = DeviceProc<PFN_vkCmdPipelineBarrier2>(
      get, device, "vkCmdPipelineBarrier2", "vkCmdPipelineBarrier2KHR");
  dev->wait_events =
      DeviceProc<PFN_vkCmdWaitEvents>(get, device, "vkCmdWaitEvents");
  dev->wait_events2 = DeviceProc<PFN_vkCmdWaitEvents2>(
      get, device, "vkCmdWaitEvents2", "vkCmdWaitEvents2KHR");
  dev->set_event2 = DeviceProc<PFN_vkCmdSetEvent2>(
      get, device, "vkCmdSetEvent2", "vkCmdSetEvent2KHR");
  dev->blit_image2 = DeviceProc<PFN_vkCmdBlitImage2>(
      get, device, "vkCmdBlitImage2", "vkCmdBlitImage2KHR");
  dev->copy_image_to_buffer = DeviceProc<PFN_vkCmdCopyImageToBuffer>(
      get, device, "vkCmdCopyImageToBuffer");
  dev->copy_image_to_buffer2 = DeviceProc<PFN_vkCmdCopyImageToBuffer2>(
      get, device, "vkCmdCopyImageToBuffer2", "vkCmdCopyImageToBuffer2KHR");
  dev->destroy_sampler =
      DeviceProc<PFN_vkDestroySampler>(get, device, "vkDestroySampler");
  dev->destroy_image_view =
      DeviceProc<PFN_vkDestroyImageView>(get, device, "vkDestroyImageView");
  dev->update_descriptor_sets = DeviceProc<PFN_vkUpdateDescriptorSets>(
      get, device, "vkUpdateDescriptorSets");
  dev->push_descriptor_set = DeviceProc<PFN_vkCmdPushDescriptorSetKHR>(
      get, device, "vkCmdPushDescriptorSetKHR", "vkCmdPushDescriptorSet");
  dev->create_update_template =
      DeviceProc<PFN_vkCreateDescriptorUpdateTemplate>(
          get, device, "vkCreateDescriptorUpdateTemplate",
          "vkCreateDescriptorUpdateTemplateKHR");
  dev->destroy_update_template =
      DeviceProc<PFN_vkDestroyDescriptorUpdateTemplate>(
          get, device, "vkDestroyDescriptorUpdateTemplate",
          "vkDestroyDescriptorUpdateTemplateKHR");
  dev->update_with_template =
      DeviceProc<PFN_vkUpdateDescriptorSetWithTemplate>(
          get, device, "vkUpdateDescriptorSetWithTemplate",
          "vkUpdateDescriptorSetWithTemplateKHR");
  dev->push_with_template =
      DeviceProc<PFN_vkCmdPushDescriptorSetWithTemplateKHR>(
          get, device, "vkCmdPushDescriptorSetWithTemplateKHR",
          "vkCmdPushDescriptorSetWithTemplate");
  dev->signal_semaphore = DeviceProc<PFN_vkSignalSemaphore>(
      get, device, "vkSignalSemaphore", "vkSignalSemaphoreKHR");
  dev->destroy_semaphore =
      DeviceProc<PFN_vkDestroySemaphore>(get, device, "vkDestroySemaphore");
  dev->get_device_proc_addr = get;
  dev->copy_buffer = DeviceProc<PFN_vkCmdCopyBuffer>(get, device, "vkCmdCopyBuffer");
  dev->create_command_pool =
      DeviceProc<PFN_vkCreateCommandPool>(get, device, "vkCreateCommandPool");
  dev->destroy_command_pool =
      DeviceProc<PFN_vkDestroyCommandPool>(get, device, "vkDestroyCommandPool");
  dev->allocate_command_buffers = DeviceProc<PFN_vkAllocateCommandBuffers>(
      get, device, "vkAllocateCommandBuffers");
  dev->free_command_buffers =
      DeviceProc<PFN_vkFreeCommandBuffers>(get, device, "vkFreeCommandBuffers");
  dev->begin_command_buffer =
      DeviceProc<PFN_vkBeginCommandBuffer>(get, device, "vkBeginCommandBuffer");
  dev->end_command_buffer =
      DeviceProc<PFN_vkEndCommandBuffer>(get, device, "vkEndCommandBuffer");
  if (emulated && timeline_semaphore && dev->signal_semaphore != nullptr) {
    const auto create_semaphore =
        DeviceProc<PFN_vkCreateSemaphore>(get, device, "vkCreateSemaphore");
    VkSemaphoreTypeCreateInfo type{};
    type.sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO;
    type.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
    type.initialValue = 0;
    VkSemaphoreCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
    info.pNext = &type;
    if (create_semaphore != nullptr &&
        create_semaphore(device, &info, nullptr, &dev->timeline) !=
            VK_SUCCESS) {
      dev->timeline = VK_NULL_HANDLE;
    }
    if (dev->timeline != VK_NULL_HANDLE) {
      state_->StartDispatcher();
    }
  }
  if (emulated) {
    std::fprintf(stderr,
                 "  [vulkan] ETC2/EAC emulation enabled: compressed uploads "
                 "decode to RGBA8/R16 host images\n");
  }
  std::lock_guard<std::mutex> lock(state_->devices_mutex);
  state_->devices.erase(
      std::remove_if(state_->devices.begin(), state_->devices.end(),
                     [device](const std::unique_ptr<HostDevice>& candidate) {
                       return candidate->device == device;
                     }),
      state_->devices.end());
  state_->devices.push_back(std::move(dev));
  g_devices_generation.fetch_add(1, std::memory_order_acq_rel);
}

void VulkanEtc2Emulation::SetMemoryBudgetQuery(VkDevice device,
                                               MemoryBudgetQuery query) {
  std::lock_guard<std::mutex> lock(state_->mutex);
  state_->budget_query = std::move(query);
  state_->budget_device = device;
  state_->video_free_known = false;
  state_->video_free_ns = 0;
}

void VulkanEtc2Emulation::DropParkedGpuDecoder(VkDevice device) {
  std::unique_ptr<Etc2GpuDecoder> doomed;
  {
    std::lock_guard<std::mutex> lock(state_->devices_mutex);
    if (state_->parked_gpu.device != device) {
      return;
    }
    doomed = std::move(state_->parked_gpu.gpu);
    state_->parked_gpu = {};
  }
}

void VulkanEtc2Emulation::DestroyDevice(VkDevice device,
                                        bool park_gpu_decoder) {
  HostDevice* const building = state_->FindMutable(device);
  if (building != nullptr && building->encoder_build.valid()) {
    building->encoder_build.wait();
  }
  if (building != nullptr && building->encoder_check.valid()) {
    building->encoder_check.wait();
  }
  // An encoder that never reached EndEncoder is not in a known state.
  bool encoder_unfinished = false;
  if (building != nullptr &&
      building->encoder_pending.exchange(false, std::memory_order_acq_rel)) {
    state_->encoders_pending.fetch_sub(1, std::memory_order_acq_rel);
    encoder_unfinished = true;
  }
  // Nothing may free staging or the semaphore while a decode still writes it.
  state_->DrainDecodes();
  // A spare being made would be pooled after the blocks are collected.
  state_->FinishStagingWork();
  {
    std::lock_guard<std::mutex> lock(state_->mutex);
    if (state_->budget_device == device) {
      state_->budget_query = nullptr;
      state_->budget_device = VK_NULL_HANDLE;
      state_->video_free_known = false;
    }
  }
  std::vector<VkSampler> shifted;
  {
    std::unique_lock<std::shared_mutex> lock(state_->lod_mutex);
    const auto erase_device = [device](auto* map, auto&& on_erase) {
      for (auto it = map->begin(); it != map->end();) {
        if (it->second.device == device) {
          on_erase(it->second);
          it = map->erase(it);
        } else {
          ++it;
        }
      }
    };
    for (const auto& [sampler, clamped] : state_->clamped_samplers) {
      if (clamped.device == device) {
        state_->RemoveClampedSampler(sampler);
      }
    }
    erase_device(&state_->clamped_samplers,
                 [&shifted](const State::ClampedSampler& clamped) {
                   for (const auto& [top, copy] : clamped.shifted) {
                     shifted.push_back(copy);
                   }
                 });
    erase_device(&state_->top_views, [](const State::TopView&) {});
    for (auto it = state_->templates.begin(); it != state_->templates.end();) {
      it = it->second->device == device ? state_->templates.erase(it)
                                        : std::next(it);
    }
    state_->UpdatePairsPossible();
  }
  if (const HostDevice* dev = state_->Find(device);
      dev != nullptr && dev->destroy_sampler != nullptr) {
    for (VkSampler copy : shifted) {
      dev->destroy_sampler(device, copy, nullptr);
    }
  }
  std::vector<std::unique_ptr<StagingBlock>> doomed;
  std::vector<VkImage> destroyed;
  EmulatedTextureBytes totals;
  std::uint64_t now = 0;
  {
    std::lock_guard<std::mutex> lock(state_->mutex);
    for (auto it = state_->commands.begin(); it != state_->commands.end();) {
      const bool owned = std::any_of(
          it->second.staging.begin(), it->second.staging.end(),
          [device](const Staging& staging) {
            return staging.block->device == device;
          });
      it = owned ? state_->commands.erase(it) : std::next(it);
    }
    // Their blocks and pools go below; DrainDecodes finished their batches.
    auto& parked = state_->parked_releases;
    parked.erase(
        std::remove_if(
            parked.begin(), parked.end(),
            [device](const State::ParkedRelease& entry) {
              return std::any_of(entry.staging.begin(), entry.staging.end(),
                                 [device](const Staging& staging) {
                                   return staging.block->device == device;
                                 }) ||
                     std::any_of(entry.decode_commands.begin(),
                                 entry.decode_commands.end(),
                                 [device](const DecodeCommands& decode) {
                                   return decode.device == device;
                                 });
            }),
        parked.end());
    state_->has_parked_releases.store(!parked.empty(),
                                      std::memory_order_release);
    auto& blocks = state_->staging_blocks;
    for (auto it = blocks.begin(); it != blocks.end();) {
      if ((*it)->device == device) {
        doomed.push_back(std::move(*it));
        it = blocks.erase(it);
      } else {
        ++it;
      }
    }
    for (auto it = state_->images.begin(); it != state_->images.end();) {
      if (it->second.device == device) {
        state_->texture_bytes.compressed -= it->second.bytes.compressed;
        state_->texture_bytes.decoded -= it->second.bytes.decoded;
        if (it->second.scale > 1) {
          state_->upscaled_bytes -= it->second.bytes.decoded;
        }
        if (it->second.top != 0) {
          destroyed.push_back(it->first);
        }
        it = state_->images.erase(it);
      } else {
        ++it;
      }
    }
    for (auto it = state_->queue_families.begin();
         it != state_->queue_families.end();) {
      it = it->second.device == device ? state_->queue_families.erase(it)
                                       : std::next(it);
    }
    totals = state_->texture_bytes;
    now = TraceClockNanos();
    state_->has_commands.store(!state_->commands.empty(),
                               std::memory_order_release);
  }
  TraceTextureBytes(totals, now);
  state_->EraseTopLevels(destroyed.data(), destroyed.size());
  // Another device's submit may have trimmed one of these blocks just before.
  state_->FinishStagingWork();
  if (const HostDevice* dev = state_->Find(device); dev != nullptr) {
    {
      std::lock_guard<std::mutex> lock(state_->pool_mutex);
      for (auto it = state_->pools.begin(); it != state_->pools.end();) {
        if (it->first.first == device) {
          if (it->second != VK_NULL_HANDLE &&
              dev->destroy_command_pool != nullptr) {
            dev->destroy_command_pool(device, it->second, nullptr);
          }
          it = state_->pools.erase(it);
        } else {
          ++it;
        }
      }
    }
    for (const auto& block : doomed) {
      DestroyStagingBlock(*dev, *block);
    }
    if (dev->timeline != VK_NULL_HANDLE && dev->destroy_semaphore != nullptr) {
      dev->destroy_semaphore(device, dev->timeline, nullptr);
    }
  }
  std::lock_guard<std::mutex> lock(state_->devices_mutex);
  if (park_gpu_decoder && building != nullptr && building->gpu != nullptr &&
      !encoder_unfinished && state_->parked_gpu.gpu == nullptr) {
    state_->parked_gpu.device = device;
    state_->parked_gpu.gpu = std::move(building->gpu);
    state_->parked_gpu.speed = building->speed;
    state_->parked_gpu.decode_family = building->decode_family;
  }
  state_->devices.erase(
      std::remove_if(state_->devices.begin(), state_->devices.end(),
                     [device](const std::unique_ptr<HostDevice>& candidate) {
                       return candidate->device == device;
                     }),
      state_->devices.end());
  g_devices_generation.fetch_add(1, std::memory_order_acq_rel);
}

VkResult VulkanEtc2Emulation::CreateImage(VkDevice device,
                                          const VkImageCreateInfo* create_info,
                                          const VkAllocationCallbacks* allocator,
                                          VkImage* image) {
  const HostDevice* dev = state_->Find(device);
  if (dev == nullptr || dev->create_image == nullptr) {
    return VK_ERROR_INITIALIZATION_FAILED;
  }
  Etc2EmulatedFormat format;
  if (!dev->emulated || create_info == nullptr ||
      !LookupEmulatedEtc2Format(create_info->format, &format)) {
    return dev->create_image(device, create_info, allocator, image);
  }
  VkImageCreateInfo host_info = *create_info;
  host_info.flags &= ~static_cast<VkImageCreateFlags>(
      VK_IMAGE_CREATE_BLOCK_TEXEL_VIEW_COMPATIBLE_BIT);
  std::uint32_t scale = 1;
  std::uint32_t override_scale = 1;
  if (IsColorFormat(format.etc_format) &&
      create_info->imageType == VK_IMAGE_TYPE_2D &&
      create_info->tiling == VK_IMAGE_TILING_OPTIMAL &&
      create_info->arrayLayers == 1 && create_info->extent.depth == 1) {
    const std::uint32_t override_upscale = state_->overrides.UpscaleFor(
        create_info->extent.width, create_info->extent.height);
    scale = SmallTextureScale(create_info->extent.width,
                              create_info->extent.height, state_->upscale,
                              override_upscale);
    override_scale =
        SmallTextureScale(create_info->extent.width,
                          create_info->extent.height, 1, override_upscale);
  }
  const bool may_override =
      IsColorFormat(format.etc_format) && create_info->arrayLayers == 1 &&
      state_->overrides.MayReplace(create_info->extent.width,
                                   create_info->extent.height);
  constexpr VkImageUsageFlags kBcUsage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                                         VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                                         VK_IMAGE_USAGE_SAMPLED_BIT;
  // A mutable image may carry a view format list naming ETC2 formats, which
  // only the decoded path has always passed through. Drivers rarely support
  // BC with linear tiling.
  VkFormat bc_format = VK_FORMAT_UNDEFINED;
  const bool bc_format_known = BcHostFormat(create_info->format, &bc_format);
  if (bc_format_known) {
    state_->UpdateLowMemory(*dev);
  }
  // Read once: another thread may latch low memory while this image is sized.
  const bool compresses = CompressesTextures(*dev);
  const bool can_transcode = dev->gpu != nullptr && dev->gpu->CanTranscode();
  const auto bc_eligible = [&](std::uint32_t at_scale) {
    return bc_format_known && compresses && can_transcode && !may_override &&
           (at_scale == 1 || dev->gpu->CanScale()) &&
           create_info->imageType == VK_IMAGE_TYPE_2D &&
           create_info->tiling == VK_IMAGE_TILING_OPTIMAL &&
           (create_info->usage & ~kBcUsage) == 0 &&
           (create_info->flags & VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT) == 0;
  };
  // Over budget the scale halves, down to an override's or the texture's
  // own; the reservation is settled against the real size once created.
  const std::uint32_t asked_scale = scale;
  VkDeviceSize reserved = 0;
  const auto reserve = [&](bool bc) {
    scale = asked_scale;
    reserved = 0;
    if (scale <= override_scale) {
      return;
    }
    state_->RefreshVideoFree();
    std::vector<State::UpscaleRung> rungs;
    for (std::uint32_t rung = scale; rung > override_scale; rung /= 2) {
      rungs.push_back({rung, HostTextureBytes(format.etc_format, *create_info,
                                              rung, bc && bc_eligible(rung))});
    }
    std::string log;
    const std::size_t pick = state_->ReserveUpscale(
        rungs,
        std::max(create_info->extent.width, create_info->extent.height) >
            kSharpestMaxExtent,
        &log);
    if (pick < rungs.size()) {
      scale = rungs[pick].scale;
      reserved = rungs[pick].cost;
    } else {
      scale = override_scale;
    }
    if (!log.empty()) {
      std::fputs(log.c_str(), stderr);
    }
  };
  reserve(true);
  // Left decoded, a texture priced as BC is up to 8x larger, so its scale
  // is picked again at the decoded size and the budget holds.
  const auto reserve_decoded = [&] {
    if (reserved != 0 && bc_eligible(scale)) {
      state_->ReleaseUpscale(reserved);
      reserve(false);
    }
  };
  bool transcoded = bc_eligible(scale);
  double prepaid = 0;
  bool fast = false;
  // The fallback has no measured speed, so it never takes the fast encoder.
  if (transcoded && dev->bc_textures && state_->encode_budget &&
      dev->speed.transcode_ns > 0) {
    prepaid = state_->BudgetEncode(*dev, *create_info, scale, &fast);
  }
  if (transcoded) {
    format.host_format = bc_format;
  }
  std::uint32_t top = 0;
  const auto size_host = [&] {
    host_info.extent.width = create_info->extent.width * scale;
    host_info.extent.height = create_info->extent.height * scale;
    top = TopLevelCount(scale);
    host_info.mipLevels = create_info->mipLevels + top;
    host_info.format = format.host_format;
  };
  size_host();
  VkResult result = dev->create_image(device, &host_info, allocator, image);
  if (transcoded && result != VK_SUCCESS) {
    state_->RefundEncode(*dev, prepaid, scale, fast, create_info->extent);
    prepaid = 0;
    fast = false;
    transcoded = false;
    reserve_decoded();
    LookupEmulatedEtc2Format(create_info->format, &format);
    size_host();
    result = dev->create_image(device, &host_info, allocator, image);
  }
  if (result == VK_SUCCESS && image != nullptr) {
    EmulatedTextureBytes bytes;
    if (!Etc2ImageByteCounts(format.etc_format, create_info->extent,
                             create_info->mipLevels, create_info->arrayLayers,
                             scale, &bytes.compressed, &bytes.decoded)) {
      bytes = {};
    }
    if (transcoded) {
      bytes.decoded =
          HostTextureBytes(format.etc_format, *create_info, scale, true);
    }
    EmulatedTextureBytes totals;
    std::uint64_t now = 0;
    std::string memory_log;
    {
      std::lock_guard<std::mutex> lock(state_->mutex);
      ImageRecord& record = state_->images[*image];
      record = {};
      record.device = device;
      record.format = format;
      record.scale = scale;
      record.top = top;
      record.width = create_info->extent.width;
      record.height = create_info->extent.height;
      record.bytes = bytes;
      record.transcoded = transcoded;
      record.beside_bc = compresses;
      record.prepaid_ns = prepaid;
      record.fast_encode = fast;
      record.may_override = may_override;
      record.asked_scale = asked_scale;
      state_->texture_bytes.compressed += bytes.compressed;
      state_->texture_bytes.decoded += bytes.decoded;
      // A failed BC image creation leaves the image decoded, larger than the
      // BC size reserved, so both counts take the real size. Only the
      // difference moves reserved_since_free: a refresh since the
      // reservation may already have taken it out.
      const VkDeviceSize settled = scale > 1 ? bytes.decoded : 0;
      state_->upscaled_bytes = state_->upscaled_bytes - reserved + settled;
      if (settled >= reserved) {
        state_->reserved_since_free += settled - reserved;
      } else {
        state_->reserved_since_free -=
            std::min(state_->reserved_since_free, reserved - settled);
      }
      totals = state_->texture_bytes;
      now = TraceClockNanos();
      memory_log = state_->TakeMemoryLogLocked(now);
      if (transcoded && !dev->bc_textures) {
        ++dev->stats.low_memory;
        CountEncode(&dev->stats, scale, create_info->extent, true);
        memory_log += TakeEncodeLog(&dev->stats, now);
      }
    }
    TraceTextureBytes(totals, now);
    if (!memory_log.empty()) {
      std::fputs(memory_log.c_str(), stderr);
    }
    if (top > 0) {
      state_->AddTopLevels(*image, top);
    }
    if (ShouldLog(transcoded ? &g_transcoded_image_logs : &g_image_logs, 4)) {
      std::fprintf(stderr,
                   "  [vulkan] ETC2 image %ux%u mips=%u format=%d -> host "
                   "format=%d top=%u\n",
                   create_info->extent.width, create_info->extent.height,
                   create_info->mipLevels,
                   static_cast<int>(create_info->format),
                   static_cast<int>(format.host_format), top);
    }
  } else {
    if (reserved != 0) {
      state_->ReleaseUpscale(reserved);
    }
  }
  return result;
}

void VulkanEtc2Emulation::DestroyImage(VkDevice device, VkImage image,
                                       const VkAllocationCallbacks* allocator) {
  const HostDevice* dev = state_->Find(device);
  if (dev == nullptr || dev->destroy_image == nullptr) {
    return;
  }
  if (dev->emulated) {
    // A batch the GPU does not wait for may still keep this image's blocks;
    // FindBatchImage drops them, so destroying never waits on it.
    const std::uint64_t completed = state_->CompletedTicket();
    EmulatedTextureBytes totals;
    std::uint64_t now = 0;
    bool changed = false;
    {
      std::lock_guard<std::mutex> lock(state_->mutex);
      auto& retired = state_->retired_images;
      if (retired.size() >= 64) {
        for (auto entry = retired.begin(); entry != retired.end();) {
          entry = entry->second <= completed ? retired.erase(entry)
                                             : std::next(entry);
        }
      }
      const auto it = state_->images.find(image);
      if (it != state_->images.end()) {
        if (it->second.ticket > completed) {
          retired[image] = it->second.ticket;
        }
        dev->budget.Refund(it->second.prepaid_ns);
        state_->texture_bytes.compressed -= it->second.bytes.compressed;
        state_->texture_bytes.decoded -= it->second.bytes.decoded;
        if (it->second.scale > 1) {
          state_->upscaled_bytes -= it->second.bytes.decoded;
        }
        state_->images.erase(it);
        totals = state_->texture_bytes;
        now = TraceClockNanos();
        changed = true;
      }
    }
    if (changed) {
      TraceTextureBytes(totals, now);
    }
    state_->EraseTopLevels(&image, 1);
  }
  dev->destroy_image(device, image, allocator);
}

EmulatedTextureBytes VulkanEtc2Emulation::TextureBytes() const {
  std::lock_guard<std::mutex> lock(state_->mutex);
  return state_->texture_bytes;
}

Etc2GpuSpeed VulkanEtc2Emulation::GpuSpeed(VkDevice device) const {
  const HostDevice* dev = state_->Find(device);
  return dev == nullptr ? Etc2GpuSpeed{} : dev->speed;
}

bool VulkanEtc2Emulation::EncodesFast(VkImage image) const {
  std::lock_guard<std::mutex> lock(state_->mutex);
  const auto it = state_->images.find(image);
  return it != state_->images.end() && it->second.fast_encode;
}

VkResult VulkanEtc2Emulation::CreateImageView(
    VkDevice device, const VkImageViewCreateInfo* create_info,
    const VkAllocationCallbacks* allocator, VkImageView* view) {
  const HostDevice* dev = state_->Find(device);
  if (dev == nullptr || dev->create_image_view == nullptr) {
    return VK_ERROR_INITIALIZATION_FAILED;
  }
  Etc2EmulatedFormat format;
  if (!dev->emulated || create_info == nullptr ||
      !LookupEmulatedEtc2Format(create_info->format, &format)) {
    return dev->create_image_view(device, create_info, allocator, view);
  }
  VkImageViewCreateInfo host_info = *create_info;
  host_info.format = format.host_format;
  ImageRecord record;
  if (state_->LookupImage(*dev, create_info->image, &record)) {
    if (record.transcoded) {
      BcHostFormat(create_info->format, &host_info.format);
    }
    HostLevels(record.top, &host_info.subresourceRange.baseMipLevel,
               &host_info.subresourceRange.levelCount);
  }
  const VkResult result =
      dev->create_image_view(device, &host_info, allocator, view);
  if (result == VK_SUCCESS && record.top > 0 &&
      create_info->subresourceRange.baseMipLevel == 0) {
    std::unique_lock<std::shared_mutex> lock(state_->lod_mutex);
    state_->top_views[*view] = {device, record.top};
    state_->UpdatePairsPossible();
  }
  return result;
}

void VulkanEtc2Emulation::DestroyImageView(
    VkDevice device, VkImageView view, const VkAllocationCallbacks* allocator) {
  const HostDevice* dev = state_->Find(device);
  if (dev == nullptr || dev->destroy_image_view == nullptr) {
    return;
  }
  if (view != VK_NULL_HANDLE) {
    std::unique_lock<std::shared_mutex> lock(state_->lod_mutex);
    if (state_->top_views.erase(view) != 0) {
      state_->UpdatePairsPossible();
    }
  }
  dev->destroy_image_view(device, view, allocator);
}

VkResult VulkanEtc2Emulation::CreateSampler(
    VkDevice device, const VkSamplerCreateInfo* create_info,
    const VkAllocationCallbacks* allocator, VkSampler* sampler) {
  const HostDevice* dev = state_->Find(device);
  if (dev == nullptr || dev->create_sampler == nullptr) {
    return VK_ERROR_INITIALIZATION_FAILED;
  }
  const VkResult result =
      dev->create_sampler(device, create_info, allocator, sampler);
  // Both clamps count the application's levels; an unclamped maxLod and a
  // minLod of 0 need no shift.
  if (result != VK_SUCCESS || !dev->emulated || create_info == nullptr ||
      !state_->upscales ||
      (create_info->minLod <= 0 && create_info->maxLod >= VK_LOD_CLAMP_NONE)) {
    return result;
  }
  // Extension structs are owned by the caller, so a copy can't be made later.
  if (create_info->pNext != nullptr) {
    LogFailure("kept the LOD clamps of a sampler with extension structs");
    return result;
  }
  std::unique_lock<std::shared_mutex> lock(state_->lod_mutex);
  State::ClampedSampler& clamped = state_->clamped_samplers[*sampler];
  if (clamped.device == VK_NULL_HANDLE) {
    state_->AddClampedSampler(*sampler);
  }
  clamped.device = device;
  clamped.info = *create_info;
  state_->UpdatePairsPossible();
  return result;
}

VkResult VulkanEtc2Emulation::CreateDescriptorSetLayout(
    VkDevice device, const VkDescriptorSetLayoutCreateInfo* create_info,
    const VkAllocationCallbacks* allocator, VkDescriptorSetLayout* layout) {
  const HostDevice* dev = state_->Find(device);
  if (dev == nullptr || dev->create_descriptor_set_layout == nullptr) {
    return VK_ERROR_INITIALIZATION_FAILED;
  }
  const VkResult result = dev->create_descriptor_set_layout(
      device, create_info, allocator, layout);
  if (result != VK_SUCCESS || create_info == nullptr ||
      create_info->pBindings == nullptr ||
      state_->clamped_count.load(std::memory_order_acquire) == 0) {
    return result;
  }
  std::shared_lock<std::shared_mutex> lock(state_->lod_mutex);
  for (std::uint32_t index = 0; index < create_info->bindingCount; ++index) {
    const VkDescriptorSetLayoutBinding& binding = create_info->pBindings[index];
    if ((binding.descriptorType != VK_DESCRIPTOR_TYPE_SAMPLER &&
         binding.descriptorType !=
             VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER) ||
        binding.pImmutableSamplers == nullptr) {
      continue;
    }
    for (std::uint32_t element = 0; element < binding.descriptorCount;
         ++element) {
      const auto it =
          state_->clamped_samplers.find(binding.pImmutableSamplers[element]);
      if (it == state_->clamped_samplers.end() ||
          (it->second.bound_ways.fetch_or(State::kBoundImmutable,
                                          std::memory_order_relaxed) &
           State::kBoundImmutable) != 0 ||
          !ShouldLog(&state_->bound_logs, State::kBoundLogs)) {
        continue;
      }
      std::fprintf(stderr,
                   "  [vulkan] sampler lod min=%g max=%g is immutable in a "
                   "descriptor set layout (binding %u), so it keeps its "
                   "clamps\n",
                   it->second.info.minLod, it->second.info.maxLod,
                   binding.binding);
    }
  }
  return result;
}

void VulkanEtc2Emulation::DestroySampler(
    VkDevice device, VkSampler sampler, const VkAllocationCallbacks* allocator) {
  const HostDevice* dev = state_->Find(device);
  if (dev == nullptr || dev->destroy_sampler == nullptr) {
    return;
  }
  std::vector<VkSampler> shifted;
  if (sampler != VK_NULL_HANDLE) {
    std::unique_lock<std::shared_mutex> lock(state_->lod_mutex);
    const auto it = state_->clamped_samplers.find(sampler);
    if (it != state_->clamped_samplers.end()) {
      for (const auto& [top, copy] : it->second.shifted) {
        shifted.push_back(copy);
      }
      state_->clamped_samplers.erase(it);
      state_->RemoveClampedSampler(sampler);
      state_->UpdatePairsPossible();
    }
  }
  for (VkSampler copy : shifted) {
    dev->destroy_sampler(device, copy, nullptr);
  }
  dev->destroy_sampler(device, sampler, allocator);
}

void VulkanEtc2Emulation::UpdateDescriptorSets(
    VkDevice device, std::uint32_t write_count,
    const VkWriteDescriptorSet* writes, std::uint32_t copy_count,
    const VkCopyDescriptorSet* copies) {
  const HostDevice* dev = state_->Find(device);
  if (dev == nullptr || dev->update_descriptor_sets == nullptr) {
    return;
  }
  std::vector<VkWriteDescriptorSet> scratch;
  std::vector<std::vector<VkDescriptorImageInfo>> images;
  dev->update_descriptor_sets(
      device, write_count,
      state_->ShiftWriteSamplers(write_count, writes, &scratch, &images),
      copy_count, copies);
}

void VulkanEtc2Emulation::CmdPushDescriptorSet(
    VkDevice device, VkCommandBuffer command_buffer,
    VkPipelineBindPoint bind_point, VkPipelineLayout layout,
    std::uint32_t set, std::uint32_t write_count,
    const VkWriteDescriptorSet* writes) {
  const HostDevice* dev = state_->Find(device);
  if (dev == nullptr || dev->push_descriptor_set == nullptr) {
    return;
  }
  std::vector<VkWriteDescriptorSet> scratch;
  std::vector<std::vector<VkDescriptorImageInfo>> images;
  dev->push_descriptor_set(
      command_buffer, bind_point, layout, set, write_count,
      state_->ShiftWriteSamplers(write_count, writes, &scratch, &images));
}

namespace {

// Bytes one template entry reads from the update data, 0 when unknown.
std::size_t TemplateEntryEnd(const VkDescriptorUpdateTemplateEntry& entry) {
  if (entry.descriptorCount == 0) {
    return entry.offset;
  }
  std::size_t element = 0;
  switch (entry.descriptorType) {
    case VK_DESCRIPTOR_TYPE_SAMPLER:
    case VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER:
    case VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE:
    case VK_DESCRIPTOR_TYPE_STORAGE_IMAGE:
    case VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT:
      element = sizeof(VkDescriptorImageInfo);
      break;
    case VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER:
    case VK_DESCRIPTOR_TYPE_STORAGE_BUFFER:
    case VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC:
    case VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC:
      element = sizeof(VkDescriptorBufferInfo);
      break;
    case VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER:
    case VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER:
      element = sizeof(VkBufferView);
      break;
    case VK_DESCRIPTOR_TYPE_INLINE_UNIFORM_BLOCK:
      return entry.offset + entry.descriptorCount;
    default:
      return 0;
  }
  return entry.offset + (entry.descriptorCount - 1) * entry.stride + element;
}

}  // namespace

VkResult VulkanEtc2Emulation::CreateDescriptorUpdateTemplate(
    VkDevice device, const VkDescriptorUpdateTemplateCreateInfo* create_info,
    const VkAllocationCallbacks* allocator,
    VkDescriptorUpdateTemplate* update_template) {
  const HostDevice* dev = state_->Find(device);
  if (dev == nullptr || dev->create_update_template == nullptr) {
    return VK_ERROR_INITIALIZATION_FAILED;
  }
  const VkResult result = dev->create_update_template(device, create_info,
                                                      allocator, update_template);
  if (result != VK_SUCCESS || !dev->emulated || create_info == nullptr ||
      !state_->upscales) {
    return result;
  }
  State::TemplateImages images;
  images.device = device;
  for (std::uint32_t index = 0; index < create_info->descriptorUpdateEntryCount;
       ++index) {
    const VkDescriptorUpdateTemplateEntry& entry =
        create_info->pDescriptorUpdateEntries[index];
    const std::size_t end = TemplateEntryEnd(entry);
    if (end == 0 && entry.descriptorCount != 0) {
      LogFailure("kept the samplers of a template with unknown descriptors");
      return result;
    }
    images.data_size = std::max(images.data_size, end);
    if (entry.descriptorType == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER ||
        entry.descriptorType == VK_DESCRIPTOR_TYPE_SAMPLER) {
      images.entries.push_back(entry);
    }
  }
  if (!images.entries.empty()) {
    std::unique_lock<std::shared_mutex> lock(state_->lod_mutex);
    state_->templates[*update_template] =
        std::make_shared<const State::TemplateImages>(std::move(images));
  }
  return result;
}

void VulkanEtc2Emulation::DestroyDescriptorUpdateTemplate(
    VkDevice device, VkDescriptorUpdateTemplate update_template,
    const VkAllocationCallbacks* allocator) {
  const HostDevice* dev = state_->Find(device);
  if (dev == nullptr || dev->destroy_update_template == nullptr) {
    return;
  }
  if (update_template != VK_NULL_HANDLE) {
    std::unique_lock<std::shared_mutex> lock(state_->lod_mutex);
    state_->templates.erase(update_template);
  }
  dev->destroy_update_template(device, update_template, allocator);
}

void VulkanEtc2Emulation::UpdateDescriptorSetWithTemplate(
    VkDevice device, VkDescriptorSet set,
    VkDescriptorUpdateTemplate update_template, const void* data) {
  const HostDevice* dev = state_->Find(device);
  if (dev == nullptr || dev->update_with_template == nullptr) {
    return;
  }
  std::vector<std::uint8_t> scratch;
  dev->update_with_template(
      device, set, update_template,
      state_->ShiftTemplateSamplers(update_template, data, &scratch));
}

void VulkanEtc2Emulation::CmdPushDescriptorSetWithTemplate(
    VkDevice device, VkCommandBuffer command_buffer,
    VkDescriptorUpdateTemplate update_template, VkPipelineLayout layout,
    std::uint32_t set, const void* data) {
  const HostDevice* dev = state_->Find(device);
  if (dev == nullptr || dev->push_with_template == nullptr) {
    return;
  }
  std::vector<std::uint8_t> scratch;
  dev->push_with_template(
      command_buffer, update_template, layout, set,
      state_->ShiftTemplateSamplers(update_template, data, &scratch));
}

std::uint64_t Etc2FailureCount(const char* message) {
  FailureCounts& failures = Failures();
  std::lock_guard<std::mutex> lock(failures.mutex);
  std::uint64_t total = 0;
  for (const auto& [key, count] : failures.counts) {
    if (std::strcmp(key, message) == 0) {
      total += count;
    }
  }
  return total;
}

void VulkanEtc2Emulation::TrackAllocation(VkDevice device,
                                          const VkMemoryAllocateInfo* info,
                                          VkDeviceMemory memory) {
  const HostDevice* dev = state_->Find(device);
  if (dev == nullptr || !dev->emulated || info == nullptr ||
      memory == VK_NULL_HANDLE ||
      info->memoryTypeIndex >= dev->memory.memoryTypeCount) {
    return;
  }
  const bool readable =
      (dev->memory.memoryTypes[info->memoryTypeIndex].propertyFlags &
       VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) != 0;
  std::lock_guard<std::mutex> lock(state_->mutex);
  state_->host_readable[memory] = readable;
}

VkResult VulkanEtc2Emulation::BindBufferMemory(VkDevice device, VkBuffer buffer,
                                               VkDeviceMemory memory,
                                               VkDeviceSize offset) {
  const HostDevice* dev = state_->Find(device);
  if (dev == nullptr || dev->bind_buffer_memory == nullptr) {
    return VK_ERROR_INITIALIZATION_FAILED;
  }
  const VkResult result =
      dev->bind_buffer_memory(device, buffer, memory, offset);
  if (result == VK_SUCCESS && dev->emulated) {
    std::lock_guard<std::mutex> lock(state_->mutex);
    state_->buffers[buffer] = {memory, offset};
  }
  return result;
}

VkResult VulkanEtc2Emulation::BindBufferMemory2(
    VkDevice device, std::uint32_t count, const VkBindBufferMemoryInfo* infos) {
  const HostDevice* dev = state_->Find(device);
  if (dev == nullptr || dev->bind_buffer_memory2 == nullptr) {
    return VK_ERROR_INITIALIZATION_FAILED;
  }
  const VkResult result = dev->bind_buffer_memory2(device, count, infos);
  if (result == VK_SUCCESS && dev->emulated && infos != nullptr) {
    std::lock_guard<std::mutex> lock(state_->mutex);
    for (std::uint32_t index = 0; index < count; ++index) {
      state_->buffers[infos[index].buffer] = {infos[index].memory,
                                              infos[index].memoryOffset};
    }
  }
  return result;
}

VkResult VulkanEtc2Emulation::MapMemory(VkDevice device, VkDeviceMemory memory,
                                        VkDeviceSize offset, VkDeviceSize size,
                                        VkMemoryMapFlags flags, void** data) {
  const HostDevice* dev = state_->Find(device);
  if (dev == nullptr || dev->map_memory == nullptr) {
    return VK_ERROR_INITIALIZATION_FAILED;
  }
  const VkResult result =
      dev->map_memory(device, memory, offset, size, flags, data);
  if (result == VK_SUCCESS && dev->emulated && data != nullptr) {
    std::lock_guard<std::mutex> lock(state_->mutex);
    state_->mappings[memory] = {*data, offset, size};
  }
  return result;
}

VkResult VulkanEtc2Emulation::MapMemory2(VkDevice device,
                                         const VkMemoryMapInfo* info,
                                         void** data) {
  const HostDevice* dev = state_->Find(device);
  if (dev == nullptr || dev->map_memory2 == nullptr) {
    return VK_ERROR_INITIALIZATION_FAILED;
  }
  const VkResult result = dev->map_memory2(device, info, data);
  if (result == VK_SUCCESS && dev->emulated && info != nullptr &&
      data != nullptr) {
    std::lock_guard<std::mutex> lock(state_->mutex);
    state_->mappings[info->memory] = {*data, info->offset, info->size};
  }
  return result;
}

void VulkanEtc2Emulation::UnmapMemory(VkDevice device, VkDeviceMemory memory) {
  const HostDevice* dev = state_->Find(device);
  if (dev == nullptr || dev->unmap_memory == nullptr) {
    return;
  }
  if (dev->emulated) {
    // A deferred gather reads this mapping on a worker, so it must finish
    // before the pointer stops being valid.
    state_->WaitForReadsOf(memory);
    std::lock_guard<std::mutex> lock(state_->mutex);
    state_->mappings.erase(memory);
  }
  dev->unmap_memory(device, memory);
}

VkResult VulkanEtc2Emulation::UnmapMemory2(VkDevice device,
                                           const VkMemoryUnmapInfo* info) {
  const HostDevice* dev = state_->Find(device);
  if (dev == nullptr || dev->unmap_memory2 == nullptr) {
    return VK_ERROR_INITIALIZATION_FAILED;
  }
  if (dev->emulated && info != nullptr) {
    state_->WaitForReadsOf(info->memory);
    std::lock_guard<std::mutex> lock(state_->mutex);
    state_->mappings.erase(info->memory);
  }
  return dev->unmap_memory2(device, info);
}

void VulkanEtc2Emulation::FreeMemory(VkDevice device, VkDeviceMemory memory,
                                     const VkAllocationCallbacks* allocator) {
  const HostDevice* dev = state_->Find(device);
  if (dev == nullptr || dev->free_memory == nullptr) {
    return;
  }
  if (dev->emulated) {
    state_->WaitForReadsOf(memory);
    std::lock_guard<std::mutex> lock(state_->mutex);
    state_->mappings.erase(memory);
    state_->host_readable.erase(memory);
  }
  dev->free_memory(device, memory, allocator);
}

void VulkanEtc2Emulation::DestroyBuffer(VkDevice device, VkBuffer buffer,
                                        const VkAllocationCallbacks* allocator) {
  const HostDevice* dev = state_->Find(device);
  if (dev == nullptr || dev->destroy_buffer == nullptr) {
    return;
  }
  if (dev->emulated) {
    std::lock_guard<std::mutex> lock(state_->mutex);
    state_->buffers.erase(buffer);
  }
  dev->destroy_buffer(device, buffer, allocator);
}

void VulkanEtc2Emulation::CmdCopyBufferToImage(
    VkDevice device, VkCommandBuffer command_buffer, VkBuffer source,
    VkImage destination, VkImageLayout layout, std::uint32_t region_count,
    const VkBufferImageCopy* regions) {
  const HostDevice* dev = state_->Find(device);
  if (dev == nullptr || dev->copy_buffer_to_image == nullptr) {
    return;
  }
  ImageRecord record;
  if (!state_->LookupImage(*dev, destination, &record)) {
    dev->copy_buffer_to_image(command_buffer, source, destination, layout,
                              region_count, regions);
    return;
  }
  state_->UploadImage(
      *dev, command_buffer, record, source, destination, region_count, regions,
      [&](VkBuffer staging, const std::vector<VkBufferImageCopy>& host) {
        dev->copy_buffer_to_image(command_buffer, staging, destination, layout,
                                  static_cast<std::uint32_t>(host.size()),
                                  host.data());
      });
}

void VulkanEtc2Emulation::CmdCopyBufferToImage2(
    VkDevice device, VkCommandBuffer command_buffer,
    const VkCopyBufferToImageInfo2* info) {
  const HostDevice* dev = state_->Find(device);
  if (dev == nullptr || dev->copy_buffer_to_image2 == nullptr ||
      info == nullptr) {
    return;
  }
  ImageRecord record;
  if (!state_->LookupImage(*dev, info->dstImage, &record)) {
    dev->copy_buffer_to_image2(command_buffer, info);
    return;
  }
  state_->UploadImage(
      *dev, command_buffer, record, info->srcBuffer, info->dstImage,
      info->regionCount, info->pRegions,
      [&](VkBuffer staging, const std::vector<VkBufferImageCopy2>& host) {
        VkCopyBufferToImageInfo2 host_info = *info;
        host_info.srcBuffer = staging;
        host_info.regionCount = static_cast<std::uint32_t>(host.size());
        host_info.pRegions = host.data();
        dev->copy_buffer_to_image2(command_buffer, &host_info);
      });
}

// Re-encodes the compressed blocks kept for a scaled source into a BC
// destination, through the same GPU transcode as an upload.
void VulkanEtc2Emulation::State::TranscodeCopy(
    const HostDevice& dev, VkCommandBuffer command_buffer,
    VkImage source_image, const ImageRecord& source, VkImage destination,
    const ImageRecord& destination_record, VkImageLayout destination_layout,
    std::uint32_t count, const VkImageCopy* regions) {
  const VkDeviceSize block_bytes = EtcBlockBytes(source.format.etc_format);
  if (dev.copy_buffer_to_image == nullptr ||
      source.format.etc_format != destination_record.format.etc_format) {
    LogFailure("skipped a copy between different ETC2 formats");
    return;
  }
  std::vector<BlockCopy> pieces;
  std::vector<VkBufferImageCopy> uploads;
  VkDeviceSize total = 0;
  for (std::uint32_t index = 0; index < count; ++index) {
    const VkImageCopy& region = regions[index];
    const std::uint32_t mip = region.srcSubresource.mipLevel;
    const std::uint32_t mip_wide =
        (std::max<std::uint32_t>(1, source.width >> mip) + 3) / 4;
    const std::uint32_t mip_high =
        (std::max<std::uint32_t>(1, source.height >> mip) + 3) / 4;
    BlockCopy piece;
    piece.image = source_image;
    piece.mip = mip;
    piece.block_bytes = block_bytes;
    piece.mip_blocks_wide = mip_wide;
    piece.mip_blocks_high = mip_high;
    piece.wide = (region.extent.width + 3) / 4;
    piece.high = (region.extent.height + 3) / 4;
    if (region.srcSubresource.layerCount != 1 ||
        region.dstSubresource.layerCount != 1 || region.srcOffset.x < 0 ||
        region.srcOffset.y < 0 || region.srcOffset.x % 4 != 0 ||
        region.srcOffset.y % 4 != 0 || piece.wide == 0 || piece.high == 0) {
      LogFailure("skipped a copy into a compressed image with a bad region");
      continue;
    }
    piece.x = static_cast<std::uint32_t>(region.srcOffset.x) / 4;
    piece.y = static_cast<std::uint32_t>(region.srcOffset.y) / 4;
    if (piece.x + piece.wide > mip_wide || piece.y + piece.high > mip_high) {
      LogFailure("skipped a copy into a compressed image with a bad region");
      continue;
    }
    // Kept blocks hold layer 0 only.
    if (region.dstSubresource.baseArrayLayer == 0 &&
        KeepsMipBlocks(dev, destination_record,
                       region.dstSubresource.mipLevel)) {
      KeepIn(&piece, destination, destination_record,
             region.dstSubresource.mipLevel, region.dstOffset);
    }
    VkBufferImageCopy upload{};
    upload.bufferOffset = total;
    upload.imageSubresource = region.dstSubresource;
    upload.imageOffset = region.dstOffset;
    upload.imageExtent = region.extent;
    uploads.push_back(upload);
    pieces.push_back(piece);
    total += VkDeviceSize{piece.wide} * piece.high * block_bytes;
  }
  Staging staging;
  if (uploads.empty() || !AcquireStaging(dev, total, &staging)) {
    return;
  }
  for (std::size_t index = 0; index < pieces.size(); ++index) {
    pieces[index].target =
        staging.block->mapped + staging.offset + uploads[index].bufferOffset;
    uploads[index].bufferOffset += staging.offset;
  }
  std::vector<GpuCopy<VkBufferImageCopy>> copies;
  if (!PlanGpuUpload(dev, command_buffer, destination_record,
                     staging.block->buffer, destination,
                     static_cast<std::uint32_t>(uploads.size()),
                     uploads.data(), &copies, false)) {
    ReleaseStaging({staging});
    LogFailure("skipped a copy into a compressed image");
    return;
  }
  {
    std::lock_guard<std::mutex> lock(mutex);
    CommandRecord& command = commands[command_buffer];
    command.staging.push_back(staging);
    command.AddBlockCopies(pieces);
    has_commands.store(true, std::memory_order_release);
  }
  for (GpuCopy<VkBufferImageCopy>& copy : copies) {
    ShiftUploadLevels(&copy.regions, destination_record.mip_offset);
    dev.copy_buffer_to_image(command_buffer, copy.staging, destination,
                             destination_layout,
                             static_cast<std::uint32_t>(copy.regions.size()),
                             copy.regions.data());
  }
}

// A copy from an unscaled image that fills a whole mip of an upscaled image
// is decoded and scaled on the GPU from the source mip's kept blocks, and
// encoded when the destination is BC. The destination mip then keeps the
// blocks as its own. False when the copy does not fit; a decoded
// destination then falls back to a blit.
bool VulkanEtc2Emulation::State::ScaledTranscodeCopy(
    const HostDevice& dev, VkCommandBuffer command_buffer,
    VkImage source_image, const ImageRecord& source, VkImage destination,
    const ImageRecord& destination_record, VkImageLayout destination_layout,
    std::uint32_t count, const VkImageCopy* regions) {
  const bool encode = destination_record.transcoded;
  const auto fail = [encode](const char* why) {
    if (encode) {
      LogFailure(why);
    }
    return false;
  };
  const EtcFormat format = source.format.etc_format;
  if (dev.copy_buffer_to_image == nullptr || dev.gpu == nullptr ||
      !dev.gpu->CanScale() || dev.copy_buffer == nullptr ||
      format != destination_record.format.etc_format) {
    return fail("skipped a copy into an upscaled compressed image");
  }
  const VkDeviceSize block_bytes = EtcBlockBytes(format);
  std::vector<BlockCopy> pieces;
  // Offset of each piece's scale source in the texel staging.
  std::vector<VkDeviceSize> offsets;
  std::vector<VkBufferImageCopy> rewritten;
  std::vector<GpuUpload> gpus;
  VkDeviceSize total = 0;
  for (std::uint32_t index = 0; index < count; ++index) {
    const VkImageCopy& region = regions[index];
    const std::uint32_t source_mip = region.srcSubresource.mipLevel;
    const std::uint32_t destination_mip = region.dstSubresource.mipLevel;
    // The region fills the whole destination mip from a block-aligned part
    // of the source mip.
    const std::uint32_t wide = std::max<std::uint32_t>(
        1, destination_record.width >> destination_mip);
    const std::uint32_t high = std::max<std::uint32_t>(
        1, destination_record.height >> destination_mip);
    const std::uint32_t source_wide =
        std::max<std::uint32_t>(1, source.width >> source_mip);
    const std::uint32_t source_high =
        std::max<std::uint32_t>(1, source.height >> source_mip);
    // Kept blocks are read as layer 0.
    if (region.srcSubresource.layerCount != 1 ||
        region.srcSubresource.baseArrayLayer != 0 ||
        region.dstSubresource.layerCount != 1 || region.srcOffset.x < 0 ||
        region.srcOffset.y < 0 || region.srcOffset.x % 4 != 0 ||
        region.srcOffset.y % 4 != 0 || region.dstOffset.x != 0 ||
        region.dstOffset.y != 0 || region.extent.width < wide ||
        region.extent.height < high ||
        static_cast<std::uint32_t>(region.srcOffset.x) + wide > source_wide ||
        static_cast<std::uint32_t>(region.srcOffset.y) + high >
            source_high) {
      return fail("skipped a copy into an upscaled compressed image");
    }
    if (!KeepsMipBlocks(dev, source, source_mip)) {
      return fail("skipped a copy from a mip too large to keep");
    }
    // A decoded destination blits instead when the blocks will be missing,
    // which would otherwise write black.
    if (!encode &&
        !BlocksWillBeKept(command_buffer, source_image, source_mip)) {
      return false;
    }
    VkBufferImageCopy app{};
    app.imageSubresource = region.dstSubresource;
    app.imageExtent = {wide, high, 1};
    std::vector<VkBufferImageCopy> host;
    std::vector<PendingUpload> planned;
    VkDeviceSize ignored = 0;
    if (!PlanRegions(destination_record, dev.device, VK_NULL_HANDLE,
                     destination, 1, &app, &host, &planned, &ignored)) {
      return fail("skipped a copy into an upscaled compressed image");
    }
    BlockCopy piece;
    piece.image = source_image;
    piece.mip = source_mip;
    piece.block_bytes = block_bytes;
    piece.mip_blocks_wide = (source_wide + 3) / 4;
    piece.mip_blocks_high = (source_high + 3) / 4;
    piece.x = static_cast<std::uint32_t>(region.srcOffset.x) / 4;
    piece.y = static_cast<std::uint32_t>(region.srcOffset.y) / 4;
    piece.wide = (wide + 3) / 4;
    piece.high = (high + 3) / 4;
    KeepIn(&piece, destination, destination_record, destination_mip,
           {0, 0, 0});
    piece.scale_header = true;
    piece.texels_wide = wide;
    piece.texels_high = high;
    const VkDeviceSize bytes =
        kEtc2ScaleHeaderBytes +
        VkDeviceSize{piece.wide} * piece.high * block_bytes;
    GpuUpload gpu = ScaleJob(dev.device, format, piece.wide, piece.high,
                             planned.front().target_width,
                             planned.front().target_height, encode);
    gpu.source_offset = total;
    gpu.source_span = bytes;
    gpus.push_back(gpu);
    rewritten.push_back(host.front());
    pieces.push_back(piece);
    offsets.push_back(total);
    total += (bytes + 3) / 4 * 4;
  }
  Staging texels;
  if (gpus.empty() || !AcquireStaging(dev, total, &texels)) {
    return fail("skipped a copy into an upscaled compressed image");
  }
  for (std::size_t index = 0; index < pieces.size(); ++index) {
    pieces[index].target = texels.block->mapped + texels.offset + offsets[index];
  }
  for (GpuUpload& gpu : gpus) {
    gpu.source = texels.block->buffer;
    gpu.source_offset += texels.offset;
  }
  std::vector<GpuCopy<VkBufferImageCopy>> copies;
  if (!StageGpuJobs(dev, command_buffer, destination, std::move(gpus),
                    rewritten, &copies)) {
    ReleaseStaging({texels});
    return fail("skipped a copy into an upscaled compressed image");
  }
  {
    std::lock_guard<std::mutex> lock(mutex);
    CommandRecord& command = commands[command_buffer];
    command.staging.push_back(texels);
    command.AddBlockCopies(pieces);
    has_commands.store(true, std::memory_order_release);
  }
  for (GpuCopy<VkBufferImageCopy>& copy : copies) {
    ShiftUploadLevels(&copy.regions, destination_record.mip_offset);
    dev.copy_buffer_to_image(command_buffer, copy.staging, destination,
                             destination_layout,
                             static_cast<std::uint32_t>(copy.regions.size()),
                             copy.regions.data());
  }
  return true;
}

// Copies between upscaled BC7 images of one scale move whole blocks on host
// bounds, and update the destination's kept blocks to match.
bool VulkanEtc2Emulation::State::CopyScaledBlocks(
    const HostDevice& dev, VkCommandBuffer command_buffer, VkImage source,
    VkImageLayout source_layout, const ImageRecord& source_record,
    VkImage destination, VkImageLayout destination_layout,
    const ImageRecord& destination_record, std::uint32_t count,
    const VkImageCopy* regions) {
  if (dev.copy_image == nullptr) {
    LogFailure("skipped a copy between upscaled compressed images");
    return true;
  }
  std::vector<VkImageCopy> copies;
  copies.reserve(count);
  std::vector<BlockCopy> kept;
  for (std::uint32_t index = 0; index < count; ++index) {
    // Kept blocks hold layer 0 only.
    if (regions[index].dstSubresource.baseArrayLayer == 0) {
      kept.push_back(KeepCopy(source, source_record, destination,
                              destination_record, regions[index]));
    }
    VkImageCopy copy = regions[index];
    VkOffset3D source_end{};
    VkOffset3D destination_end{};
    if (!HostRegion(&source_record, copy.srcSubresource.mipLevel,
                    regions[index].srcOffset, regions[index].extent,
                    &copy.srcOffset, &source_end) ||
        !HostRegion(&destination_record, copy.dstSubresource.mipLevel,
                    regions[index].dstOffset, regions[index].extent,
                    &copy.dstOffset, &destination_end)) {
      LogFailure("skipped an image copy with an unsupported region");
      return true;
    }
    copy.extent = {
        static_cast<std::uint32_t>(std::min(source_end.x - copy.srcOffset.x,
                                            destination_end.x -
                                                copy.dstOffset.x)),
        static_cast<std::uint32_t>(std::min(source_end.y - copy.srcOffset.y,
                                            destination_end.y -
                                                copy.dstOffset.y)),
        1};
    copy.srcSubresource.mipLevel += source_record.mip_offset;
    copy.dstSubresource.mipLevel += destination_record.mip_offset;
    copies.push_back(copy);
  }
  if (!kept.empty()) {
    std::lock_guard<std::mutex> lock(mutex);
    CommandRecord& command = commands[command_buffer];
    command.AddBlockCopies(kept);
    has_commands.store(true, std::memory_order_release);
  }
  dev.copy_image(command_buffer, source, source_layout, destination,
                 destination_layout, static_cast<std::uint32_t>(copies.size()),
                 copies.data());
  return true;
}

// Copies between host images that differ in scale or block size: a scaled
// side becomes a blit onto its own host bounds, a BC source is decompressed
// by a blit, and a BC destination is transcoded again. Returns false when the
// copy can pass through unchanged.
bool VulkanEtc2Emulation::State::RedirectImageCopy(
    const HostDevice& dev, VkCommandBuffer command_buffer, VkImage source,
    VkImageLayout source_layout, VkImage destination,
    VkImageLayout destination_layout, std::uint32_t count,
    const VkImageCopy* regions) {
  ImageRecord source_record;
  ImageRecord destination_record;
  const bool source_found = LookupImage(dev, source, &source_record);
  const bool destination_found =
      LookupImage(dev, destination, &destination_record);
  if (regions == nullptr || (!source_found && !destination_found)) {
    return false;
  }
  if (source_record.top != 0 || destination_record.top != 0) {
    CopyTopImageRegions(dev, command_buffer, source, source_layout,
                        source_record, source_found, destination,
                        destination_layout, destination_record,
                        destination_found, count, regions);
    return true;
  }
  return RedirectRecords(dev, command_buffer, source, source_layout,
                         source_record, source_found, destination,
                         destination_layout, destination_record,
                         destination_found, count, regions);
}

namespace {

// Clamps a copy to the edges of both mips. A side without a record is left
// as given.
bool ClampToMips(const ImageRecord* source, const ImageRecord* destination,
                 VkImageCopy* copy) {
  const auto clamp = [](const ImageRecord* record,
                        const VkImageSubresourceLayers& layers,
                        const VkOffset3D& offset, VkExtent3D* extent) {
    std::uint32_t texels = 0;
    std::uint32_t start = 0;
    std::uint32_t end = 0;
    if (record == nullptr) {
      return true;
    }
    if (!ScaledAxis(record->width, 1, layers.mipLevel, offset.x,
                    extent->width, &texels, &start, &end)) {
      return false;
    }
    extent->width = end - start;
    if (!ScaledAxis(record->height, 1, layers.mipLevel, offset.y,
                    extent->height, &texels, &start, &end)) {
      return false;
    }
    extent->height = end - start;
    return true;
  };
  VkExtent3D source_extent = copy->extent;
  VkExtent3D destination_extent = copy->extent;
  if (!clamp(source, copy->srcSubresource, copy->srcOffset, &source_extent) ||
      !clamp(destination, copy->dstSubresource, copy->dstOffset,
             &destination_extent)) {
    return false;
  }
  copy->extent.width = std::min(source_extent.width, destination_extent.width);
  copy->extent.height =
      std::min(source_extent.height, destination_extent.height);
  return true;
}

}  // namespace

// An upscaled image's own levels copy as unscaled ones below its top levels.
// A copy into level 0 also refills the destination's top levels: copied from
// the source's when it has the same ones, scaled from the copy otherwise.
void VulkanEtc2Emulation::State::CopyTopImageRegions(
    const HostDevice& dev, VkCommandBuffer command_buffer, VkImage source,
    VkImageLayout source_layout, const ImageRecord& source_record,
    bool source_found, VkImage destination, VkImageLayout destination_layout,
    const ImageRecord& destination_record, bool destination_found,
    std::uint32_t count, const VkImageCopy* regions) {
  const ImageRecord source_native = NativeRecord(source_record);
  const ImageRecord destination_native = NativeRecord(destination_record);
  std::vector<VkImageCopy> native;
  native.reserve(count);
  for (std::uint32_t index = 0; index < count; ++index) {
    VkImageCopy copy = regions[index];
    if (!ClampToMips(source_found ? &source_record : nullptr,
                     destination_found ? &destination_record : nullptr,
                     &copy)) {
      LogFailure("skipped an image copy with an unsupported region");
      continue;
    }
    native.push_back(copy);
  }
  if (native.empty()) {
    return;
  }
  const auto native_count = static_cast<std::uint32_t>(native.size());
  if (!RedirectRecords(dev, command_buffer, source, source_layout,
                       source_native, source_found, destination,
                       destination_layout, destination_native,
                       destination_found, native_count, native.data())) {
    std::vector<VkImageCopy> host = native;
    for (VkImageCopy& copy : host) {
      copy.srcSubresource.mipLevel += source_native.mip_offset;
      copy.dstSubresource.mipLevel += destination_native.mip_offset;
    }
    if (dev.copy_image != nullptr) {
      dev.copy_image(command_buffer, source, source_layout, destination,
                     destination_layout, native_count, host.data());
    }
  }
  for (const VkImageCopy& region : native) {
    if (region.dstSubresource.mipLevel != 0 || destination_record.top == 0) {
      continue;
    }
    const bool same_top =
        source_record.top == destination_record.top &&
        region.srcSubresource.mipLevel == 0 &&
        source_record.transcoded == destination_record.transcoded;
    // Rebuilding BC top levels re-encodes the source's kept blocks; without
    // them the top levels keep their old content. Logged once, not per level.
    if (!same_top && destination_record.transcoded && source_found &&
        !KeepsMipBlocks(dev, source_record, region.srcSubresource.mipLevel)) {
      LogFailure("skipped a copy from a mip too large to keep");
      continue;
    }
    // The native pass already logged an unknown source.
    if (!same_top && destination_record.transcoded && !source_found) {
      continue;
    }
    for (std::uint32_t level = 0; level < destination_record.top; ++level) {
      const ImageRecord destination_top = TopRecord(destination_record, level);
      if (same_top) {
        CopyScaledBlocks(dev, command_buffer, source, source_layout,
                         TopRecord(source_record, level), destination,
                         destination_layout, destination_top, 1, &region);
      } else {
        RedirectRecords(dev, command_buffer, source, source_layout,
                        source_native, source_found, destination,
                        destination_layout, destination_top,
                        destination_found, 1, &region);
      }
    }
  }
}

bool VulkanEtc2Emulation::State::RedirectRecords(
    const HostDevice& dev, VkCommandBuffer command_buffer, VkImage source,
    VkImageLayout source_layout, const ImageRecord& source_record,
    bool source_found, VkImage destination, VkImageLayout destination_layout,
    const ImageRecord& destination_record, bool destination_found,
    std::uint32_t count, const VkImageCopy* regions) {
  const bool source_scaled = source_record.scale > 1;
  const bool destination_scaled = destination_record.scale > 1;
  const bool decompress = source_record.transcoded && destination_found &&
                          !destination_record.transcoded;
  // Kept blocks follow copies between BC images below top levels too.
  const bool shifted =
      source_record.mip_offset != 0 || destination_record.mip_offset != 0;
  // The first few copies into an upscaled image, so a reporter's log shows
  // whether Roblox fills textures this way and which filter they got.
  const auto log_scaled_copy = [&](const char* filter) {
    if (!destination_scaled || source_scaled || count == 0 ||
        !ShouldLog(&g_scaled_copy_logs, 8)) {
      return;
    }
    std::fprintf(stderr,
                 "  [vulkan] copy into a %ux upscaled %ux%u image, mip %u from "
                 "%ux%u mip %u: %s\n",
                 destination_record.scale, destination_record.width,
                 destination_record.height, regions[0].dstSubresource.mipLevel,
                 source_record.width, source_record.height,
                 regions[0].srcSubresource.mipLevel, filter);
  };
  // A plain copy between unscaled images: the destination's kept blocks
  // follow it, so a later copy into an upscaled image scales the new ones.
  const auto keep_plain_copy = [&]() {
    std::vector<BlockCopy> kept;
    for (std::uint32_t index = 0; destination_found && index < count;
         ++index) {
      const VkImageCopy& region = regions[index];
      if (region.dstSubresource.baseArrayLayer == 0 &&
          (KeepsMipBlocks(dev, destination_record,
                          region.dstSubresource.mipLevel) ||
           HasKeptBlocks(destination, region.dstSubresource.mipLevel))) {
        kept.push_back(KeepCopy(source, source_record, destination,
                                destination_record, region));
      }
    }
    if (!kept.empty()) {
      std::lock_guard<std::mutex> lock(mutex);
      CommandRecord& command = commands[command_buffer];
      command.AddBlockCopies(kept);
      has_commands.store(true, std::memory_order_release);
    }
  };
  if (destination_record.transcoded) {
    if (source_record.transcoded &&
        source_record.scale == destination_record.scale) {
      if (!source_scaled && !shifted) {
        keep_plain_copy();
        return false;
      }
      return CopyScaledBlocks(dev, command_buffer, source, source_layout,
                              source_record, destination, destination_layout,
                              destination_record, count, regions);
    }
    if (!destination_scaled && source_found &&
        (source_scaled || !source_record.transcoded)) {
      TranscodeCopy(dev, command_buffer, source, source_record, destination,
                    destination_record, destination_layout, count, regions);
    } else if (destination_scaled && source_found && !source_scaled) {
      log_scaled_copy(ScaledTranscodeCopy(dev, command_buffer, source,
                                          source_record, destination,
                                          destination_record,
                                          destination_layout, count, regions)
                          ? "sharp, BC"
                          : "skipped");
    } else {
      LogFailure("skipped a copy into a compressed image");
    }
    return true;
  }
  if (!source_scaled && !destination_scaled && !decompress) {
    keep_plain_copy();
    return false;
  }
  // Into an upscaled decoded image with the same filter as an upload, not a
  // bilinear stretch.
  if (destination_scaled && source_found && !source_scaled &&
      !source_record.transcoded &&
      ScaledTranscodeCopy(dev, command_buffer, source, source_record,
                          destination, destination_record, destination_layout,
                          count, regions)) {
    log_scaled_copy("sharp");
    return true;
  }
  log_scaled_copy("bilinear blit");
  if (dev.blit_image == nullptr) {
    LogFailure("skipped an image copy that needs a blit");
    return true;
  }
  // A blit must stay inside the mip, where a compressed copy may run to the
  // end of the edge block.
  const auto clamp = [decompress](const ImageRecord& record, std::uint32_t mip,
                                  VkOffset3D* end) {
    if (decompress && record.width != 0 && record.scale == 1) {
      end->x = std::min<std::int32_t>(
          end->x, std::max<std::uint32_t>(1, record.width >> mip));
      end->y = std::min<std::int32_t>(
          end->y, std::max<std::uint32_t>(1, record.height >> mip));
    }
  };
  std::vector<VkImageBlit> blits;
  blits.reserve(count);
  for (std::uint32_t index = 0; index < count; ++index) {
    const VkImageCopy& region = regions[index];
    VkImageBlit blit{};
    blit.srcSubresource = region.srcSubresource;
    blit.dstSubresource = region.dstSubresource;
    if (!HostRegion(source_scaled ? &source_record : nullptr,
                    region.srcSubresource.mipLevel, region.srcOffset,
                    region.extent, &blit.srcOffsets[0], &blit.srcOffsets[1]) ||
        !HostRegion(destination_scaled ? &destination_record : nullptr,
                    region.dstSubresource.mipLevel, region.dstOffset,
                    region.extent, &blit.dstOffsets[0], &blit.dstOffsets[1])) {
      LogFailure("skipped an image copy with an unsupported region");
      return true;
    }
    clamp(source_record, region.srcSubresource.mipLevel, &blit.srcOffsets[1]);
    clamp(destination_record, region.dstSubresource.mipLevel,
          &blit.dstOffsets[1]);
    blit.srcSubresource.mipLevel += source_record.mip_offset;
    blit.dstSubresource.mipLevel += destination_record.mip_offset;
    blits.push_back(blit);
  }
  // The blit does not carry kept blocks, so they follow it here; a later copy
  // into a BC image otherwise has no source and writes black. Top levels
  // share their image's level 0 blocks. A top level's record sits below its
  // image's own levels.
  const bool top_level =
      destination_record.mip_offset < destination_record.top;
  if (!top_level) {
    keep_plain_copy();
  }
  const bool same_scale = source_record.scale == destination_record.scale;
  dev.blit_image(command_buffer, source, source_layout, destination,
                 destination_layout, static_cast<std::uint32_t>(blits.size()),
                 blits.data(), same_scale ? VK_FILTER_NEAREST : VK_FILTER_LINEAR);
  return true;
}

void VulkanEtc2Emulation::CmdCopyImage(
    VkDevice device, VkCommandBuffer command_buffer, VkImage source,
    VkImageLayout source_layout, VkImage destination,
    VkImageLayout destination_layout, std::uint32_t region_count,
    const VkImageCopy* regions) {
  const HostDevice* dev = state_->Find(device);
  if (dev == nullptr || dev->copy_image == nullptr) {
    return;
  }
  if (dev->emulated &&
      state_->RedirectImageCopy(*dev, command_buffer, source, source_layout,
                                destination, destination_layout, region_count,
                                regions)) {
    return;
  }
  dev->copy_image(command_buffer, source, source_layout, destination,
                  destination_layout, region_count, regions);
}

void VulkanEtc2Emulation::CmdCopyImage2(VkDevice device,
                                        VkCommandBuffer command_buffer,
                                        const VkCopyImageInfo2* info) {
  const HostDevice* dev = state_->Find(device);
  if (dev == nullptr || dev->copy_image2 == nullptr || info == nullptr) {
    return;
  }
  if (dev->emulated && info->pRegions != nullptr) {
    std::vector<VkImageCopy> regions;
    regions.reserve(info->regionCount);
    for (std::uint32_t index = 0; index < info->regionCount; ++index) {
      const VkImageCopy2& region = info->pRegions[index];
      regions.push_back({region.srcSubresource, region.srcOffset,
                         region.dstSubresource, region.dstOffset,
                         region.extent});
    }
    if (state_->RedirectImageCopy(*dev, command_buffer, info->srcImage,
                                  info->srcImageLayout, info->dstImage,
                                  info->dstImageLayout, info->regionCount,
                                  regions.data())) {
      return;
    }
  }
  dev->copy_image2(command_buffer, info);
}

namespace {

// The app's regions, or a copy in `scratch` with `shift` applied to each.
template <typename Region, typename Shift>
const Region* ShiftRegions(std::uint32_t count, const Region* regions,
                           bool any, std::vector<Region>* scratch,
                           Shift shift) {
  if (!any || count == 0 || regions == nullptr) {
    return regions;
  }
  scratch->assign(regions, regions + count);
  for (Region& region : *scratch) {
    shift(&region);
  }
  return scratch->data();
}

}  // namespace

void VulkanEtc2Emulation::CmdCopyImageToBuffer(
    VkDevice device, VkCommandBuffer command_buffer, VkImage source,
    VkImageLayout layout, VkBuffer destination, std::uint32_t region_count,
    const VkBufferImageCopy* regions) {
  const HostDevice* dev = state_->Find(device);
  if (dev == nullptr || dev->copy_image_to_buffer == nullptr) {
    return;
  }
  const std::uint32_t top = state_->TopLevelsOf(source);
  std::vector<VkBufferImageCopy> shifted;
  dev->copy_image_to_buffer(
      command_buffer, source, layout, destination, region_count,
      ShiftRegions(region_count, regions, top != 0, &shifted,
                   [top](VkBufferImageCopy* region) {
                     region->imageSubresource.mipLevel += top;
                   }));
}

void VulkanEtc2Emulation::CmdCopyImageToBuffer2(
    VkDevice device, VkCommandBuffer command_buffer,
    const VkCopyImageToBufferInfo2* info) {
  const HostDevice* dev = state_->Find(device);
  if (dev == nullptr || dev->copy_image_to_buffer2 == nullptr) {
    return;
  }
  const std::uint32_t top =
      info == nullptr ? 0 : state_->TopLevelsOf(info->srcImage);
  if (top == 0) {
    dev->copy_image_to_buffer2(command_buffer, info);
    return;
  }
  std::vector<VkBufferImageCopy2> shifted;
  VkCopyImageToBufferInfo2 copy = *info;
  copy.pRegions = ShiftRegions(info->regionCount, info->pRegions, true,
                               &shifted, [top](VkBufferImageCopy2* region) {
                                 region->imageSubresource.mipLevel += top;
                               });
  dev->copy_image_to_buffer2(command_buffer, &copy);
}

void VulkanEtc2Emulation::CmdBlitImage(
    VkDevice device, VkCommandBuffer command_buffer, VkImage source,
    VkImageLayout source_layout, VkImage destination,
    VkImageLayout destination_layout, std::uint32_t region_count,
    const VkImageBlit* regions, VkFilter filter) {
  const HostDevice* dev = state_->Find(device);
  if (dev == nullptr || dev->blit_image == nullptr) {
    return;
  }
  const std::uint32_t source_top = state_->TopLevelsOf(source);
  const std::uint32_t destination_top = state_->TopLevelsOf(destination);
  std::vector<VkImageBlit> shifted;
  dev->blit_image(
      command_buffer, source, source_layout, destination, destination_layout,
      region_count,
      ShiftRegions(region_count, regions,
                   source_top != 0 || destination_top != 0, &shifted,
                   [&](VkImageBlit* region) {
                     region->srcSubresource.mipLevel += source_top;
                     region->dstSubresource.mipLevel += destination_top;
                   }),
      filter);
}

void VulkanEtc2Emulation::CmdBlitImage2(VkDevice device,
                                        VkCommandBuffer command_buffer,
                                        const VkBlitImageInfo2* info) {
  const HostDevice* dev = state_->Find(device);
  if (dev == nullptr || dev->blit_image2 == nullptr) {
    return;
  }
  const std::uint32_t source_top =
      info == nullptr ? 0 : state_->TopLevelsOf(info->srcImage);
  const std::uint32_t destination_top =
      info == nullptr ? 0 : state_->TopLevelsOf(info->dstImage);
  if (source_top == 0 && destination_top == 0) {
    dev->blit_image2(command_buffer, info);
    return;
  }
  std::vector<VkImageBlit2> shifted;
  VkBlitImageInfo2 blit = *info;
  blit.pRegions = ShiftRegions(info->regionCount, info->pRegions, true,
                               &shifted, [&](VkImageBlit2* region) {
                                 region->srcSubresource.mipLevel += source_top;
                                 region->dstSubresource.mipLevel +=
                                     destination_top;
                               });
  dev->blit_image2(command_buffer, &blit);
}

void VulkanEtc2Emulation::CmdPipelineBarrier(
    VkDevice device, VkCommandBuffer command_buffer,
    VkPipelineStageFlags source_stage, VkPipelineStageFlags destination_stage,
    VkDependencyFlags flags, std::uint32_t memory_count,
    const VkMemoryBarrier* memory, std::uint32_t buffer_count,
    const VkBufferMemoryBarrier* buffers, std::uint32_t image_count,
    const VkImageMemoryBarrier* images) {
  const HostDevice* dev = state_->Find(device);
  if (dev == nullptr || dev->pipeline_barrier == nullptr) {
    return;
  }
  std::vector<VkImageMemoryBarrier> remapped;
  dev->pipeline_barrier(command_buffer, source_stage, destination_stage, flags,
                        memory_count, memory, buffer_count, buffers,
                        image_count,
                        state_->RemapBarriers(image_count, images, &remapped));
}

namespace {

const VkDependencyInfo* RemapDependency(VulkanEtc2Emulation::State* state,
                                        const VkDependencyInfo* dependency,
                                        VkDependencyInfo* scratch,
                                        std::vector<VkImageMemoryBarrier2>* barriers);

}  // namespace

void VulkanEtc2Emulation::CmdPipelineBarrier2(
    VkDevice device, VkCommandBuffer command_buffer,
    const VkDependencyInfo* dependency) {
  const HostDevice* dev = state_->Find(device);
  if (dev == nullptr || dev->pipeline_barrier2 == nullptr) {
    return;
  }
  VkDependencyInfo remapped{};
  std::vector<VkImageMemoryBarrier2> barriers;
  dev->pipeline_barrier2(
      command_buffer,
      RemapDependency(state_, dependency, &remapped, &barriers));
}

void VulkanEtc2Emulation::CmdWaitEvents(
    VkDevice device, VkCommandBuffer command_buffer, std::uint32_t event_count,
    const VkEvent* events, VkPipelineStageFlags source_stage,
    VkPipelineStageFlags destination_stage, std::uint32_t memory_count,
    const VkMemoryBarrier* memory, std::uint32_t buffer_count,
    const VkBufferMemoryBarrier* buffers, std::uint32_t image_count,
    const VkImageMemoryBarrier* images) {
  const HostDevice* dev = state_->Find(device);
  if (dev == nullptr || dev->wait_events == nullptr) {
    return;
  }
  std::vector<VkImageMemoryBarrier> remapped;
  dev->wait_events(command_buffer, event_count, events, source_stage,
                   destination_stage, memory_count, memory, buffer_count,
                   buffers, image_count,
                   state_->RemapBarriers(image_count, images, &remapped));
}

void VulkanEtc2Emulation::CmdWaitEvents2(
    VkDevice device, VkCommandBuffer command_buffer, std::uint32_t event_count,
    const VkEvent* events, const VkDependencyInfo* dependencies) {
  const HostDevice* dev = state_->Find(device);
  if (dev == nullptr || dev->wait_events2 == nullptr) {
    return;
  }
  if (dependencies == nullptr ||
      state_->top_images.load(std::memory_order_acquire) == 0) {
    dev->wait_events2(command_buffer, event_count, events, dependencies);
    return;
  }
  // Copied only once a dependency names an upscaled image.
  std::vector<VkDependencyInfo> infos;
  std::vector<std::vector<VkImageMemoryBarrier2>> barriers;
  for (std::uint32_t index = 0; index < event_count; ++index) {
    VkDependencyInfo remapped{};
    std::vector<VkImageMemoryBarrier2> local;
    if (RemapDependency(state_, &dependencies[index], &remapped, &local) ==
        &dependencies[index]) {
      continue;
    }
    if (infos.empty()) {
      infos.assign(dependencies, dependencies + event_count);
      barriers.resize(event_count);
    }
    // Moving keeps the buffer `remapped` points at.
    barriers[index] = std::move(local);
    infos[index] = remapped;
  }
  dev->wait_events2(command_buffer, event_count, events,
                    infos.empty() ? dependencies : infos.data());
}

void VulkanEtc2Emulation::CmdSetEvent2(VkDevice device,
                                       VkCommandBuffer command_buffer,
                                       VkEvent event,
                                       const VkDependencyInfo* dependency) {
  const HostDevice* dev = state_->Find(device);
  if (dev == nullptr || dev->set_event2 == nullptr) {
    return;
  }
  VkDependencyInfo remapped{};
  std::vector<VkImageMemoryBarrier2> barriers;
  dev->set_event2(command_buffer, event,
                  RemapDependency(state_, dependency, &remapped, &barriers));
}

namespace {

const VkDependencyInfo* RemapDependency(VulkanEtc2Emulation::State* state,
                                        const VkDependencyInfo* dependency,
                                        VkDependencyInfo* scratch,
                                        std::vector<VkImageMemoryBarrier2>* barriers) {
  if (dependency == nullptr) {
    return dependency;
  }
  const VkImageMemoryBarrier2* remapped = state->RemapBarriers(
      dependency->imageMemoryBarrierCount, dependency->pImageMemoryBarriers,
      barriers);
  if (remapped == dependency->pImageMemoryBarriers) {
    return dependency;
  }
  *scratch = *dependency;
  scratch->pImageMemoryBarriers = remapped;
  return scratch;
}

}  // namespace

void VulkanEtc2Emulation::CmdExecuteCommands(
    VkDevice device, VkCommandBuffer command_buffer, std::uint32_t count,
    const VkCommandBuffer* secondaries) {
  const HostDevice* dev = state_->Find(device);
  if (dev == nullptr || dev->execute_commands == nullptr) {
    return;
  }
  if (dev->emulated && secondaries != nullptr &&
      state_->has_commands.load(std::memory_order_acquire)) {
    std::lock_guard<std::mutex> lock(state_->mutex);
    for (std::uint32_t index = 0; index < count; ++index) {
      const auto secondary = state_->commands.find(secondaries[index]);
      if (secondary != state_->commands.end()) {
        const std::uint64_t span = secondary->second.next_order;
        CommandRecord& primary = state_->commands[command_buffer];
        primary.secondaries.push_back(secondaries[index]);
        primary.secondary_orders.push_back(primary.next_order);
        primary.next_order += span;
      }
    }
  }
  dev->execute_commands(command_buffer, count, secondaries);
}

void VulkanEtc2Emulation::RegisterQueue(VkDevice device, VkQueue queue,
                                        std::uint32_t queue_family) {
  if (device == VK_NULL_HANDLE || queue == VK_NULL_HANDLE) {
    return;
  }
  std::lock_guard<std::mutex> lock(state_->mutex);
  state_->queue_families[queue] = {device, queue_family};
}

void VulkanEtc2Emulation::SetEncoderBuildWait(std::chrono::milliseconds wait) {
  state_->encoder_build_wait = wait;
}

namespace {

void ReportEncoder(HostDevice& dev, Etc2GpuDecoder& decoder, VkQueue queue,
                   std::uint32_t queue_family, bool encode_budget,
                   std::uint32_t upscale) {
  std::string error;
  if (dev.bc_textures) {
    std::fprintf(stderr,
                 decoder.TranscodeBuilt()
                     ? "  [vulkan] ETC2/EAC textures stay compressed as "
                       "BC7/BC4/BC5\n"
                     : "  [vulkan] BC transcode unavailable or failed its "
                       "self-test; "
                       "textures stay decoded\n");
  } else if (dev.bc_fallback) {
    std::fprintf(stderr,
                 decoder.TranscodeBuilt()
                     ? "  [vulkan] ETC2/EAC textures stay decoded until video "
                       "memory runs low\n"
                     : "  [vulkan] BC transcode unavailable or failed its "
                       "self-test; textures stay decoded even when video "
                       "memory runs low\n");
  }
  if (dev.bc_textures && decoder.TranscodeBuilt() && decoder.CanScale() &&
      encode_budget) {
    Etc2GpuSpeed speed;
    if (decoder.MeasureSpeed(queue, queue_family, dev.memory, true, &speed,
                             &error)) {
      dev.speed = speed;
      std::fprintf(stderr,
                   "  [vulkan] BC encode speed: transcode %.1f ns/block "
                   "(fast %.1f), upscale %.1f ns/block; small texture upscale "
                   "%ux; encode budget on\n",
                   speed.transcode_ns, speed.fast_transcode_ns,
                   speed.upscale_ns, upscale);
    } else {
      std::fprintf(stderr,
                   "  [vulkan] BC encode speed probe failed (%s); encodes "
                   "are not budgeted\n",
                   error.c_str());
    }
  } else if (dev.bc_textures && !encode_budget) {
    std::fprintf(stderr, "  [vulkan] BC encode budget off\n");
  }
}

std::function<bool()> StartEncoder(HostDevice& dev, VkQueue queue,
                                   bool encode_budget, std::uint32_t upscale) {
  const auto started = std::chrono::steady_clock::now();
  Etc2GpuDecoder& decoder = *dev.gpu;
  const bool built = dev.encoder_build.get();
  decoder.UseBuiltTranscode();
  std::function<bool()> check;
  std::string error;
  if (built && !decoder.SelfTest(queue, dev.decode_family, dev.memory, &error,
                                 &check)) {
    decoder.DisableTranscode();
  }
  ReportEncoder(dev, decoder, queue, dev.decode_family, encode_budget,
                upscale);
  dev.encoder_blocking += std::chrono::steady_clock::now() - started;
  return check;
}

void EndEncoder(HostDevice& dev, bool passed) {
  Etc2GpuDecoder& decoder = *dev.gpu;
  if (passed) {
    decoder.EnableTranscode();
  } else {
    decoder.DisableTranscode();
  }
  const auto ms = [](auto span) {
    return static_cast<long long>(
        std::chrono::duration_cast<std::chrono::milliseconds>(span).count());
  };
  std::fprintf(stderr,
               "  [vulkan] BC7 encoder %s %lld ms after the device started; "
               "setup held the queue for %lld ms\n",
               decoder.CanTranscode() ? "ready" : "failed its self-test",
               ms(std::chrono::steady_clock::now() - dev.encoder_started),
               ms(dev.encoder_blocking));
}

}

bool VulkanEtc2Emulation::EnableGpuDecode(VkDevice device, VkQueue queue,
                                          std::uint32_t queue_family) {
  HostDevice* dev = state_->FindMutable(device);
  if (dev == nullptr || !dev->emulated || queue == VK_NULL_HANDLE) {
    return false;
  }
  if (GpuDecodeDisabledByEnvironment()) {
    std::fprintf(stderr,
                 "  [vulkan] ETC2 GPU decode off (MOCKTAIL_ETC2_GPU_DECODE=0)\n");
    return false;
  }
  if (dev->copy_buffer == nullptr || dev->create_command_pool == nullptr ||
      dev->destroy_command_pool == nullptr ||
      dev->allocate_command_buffers == nullptr ||
      dev->free_command_buffers == nullptr ||
      dev->begin_command_buffer == nullptr ||
      dev->end_command_buffer == nullptr || dev->pipeline_barrier == nullptr) {
    return false;
  }
  {
    std::lock_guard<std::mutex> lock(state_->devices_mutex);
    if (state_->parked_gpu.device == device &&
        state_->parked_gpu.decode_family == queue_family) {
      dev->gpu = std::move(state_->parked_gpu.gpu);
      dev->speed = state_->parked_gpu.speed;
      dev->decode_family = queue_family;
      state_->parked_gpu = {};
    }
  }
  if (dev->gpu != nullptr) {
    std::fprintf(stderr,
                 "  [vulkan] ETC2 GPU decode enabled; reusing the decoder%s of "
                 "the kept device\n",
                 dev->gpu->TranscodeBuilt() ? " and BC encoder" : "");
    return true;
  }
  const bool any_bc = dev->bc_textures || dev->bc_fallback;
  const bool background = any_bc && state_->encoder_build_wait.has_value();
  std::string error;
  std::unique_ptr<Etc2GpuDecoder> decoder = Etc2GpuDecoder::Create(
      device, dev->get_device_proc_addr, &error, any_bc && !background);
  if (decoder != nullptr && !any_bc) {
    // Create leaves an unbuilt encoder awaited; nothing will build it.
    decoder->DisableTranscode();
    std::fprintf(stderr, "  [vulkan] BC7 encoder not built; no texture is "
                         "kept as BC on this device\n");
  }
  if (decoder == nullptr ||
      !decoder->SelfTest(queue, queue_family, dev->memory, &error)) {
    std::fprintf(stderr,
                 "  [vulkan] ETC2 GPU decode unavailable (%s); decoding on "
                 "the CPU\n",
                 error.c_str());
    return false;
  }
  std::fprintf(stderr, "  [vulkan] ETC2 GPU decode enabled\n");
  dev->decode_family = queue_family;
  if (!background) {
    ReportEncoder(*dev, *decoder, queue, queue_family, state_->encode_budget,
                  state_->upscale);
    dev->gpu = std::move(decoder);
    return true;
  }
  Etc2GpuDecoder* const building = decoder.get();
  dev->encoder_started = std::chrono::steady_clock::now();
  dev->encoder_build = std::async(std::launch::async, [building] {
    return building->BuildTranscode();
  });
  dev->gpu = std::move(decoder);
  const std::chrono::milliseconds wait = *state_->encoder_build_wait;
  if (wait.count() > 0 &&
      dev->encoder_build.wait_for(wait) == std::future_status::ready) {
    const std::function<bool()> check =
        StartEncoder(*dev, queue, state_->encode_budget, state_->upscale);
    EndEncoder(*dev, check && check());
    return true;
  }
  dev->encoder_pending.store(true, std::memory_order_release);
  state_->encoders_pending.fetch_add(1, std::memory_order_acq_rel);
  std::fprintf(stderr,
               "  [vulkan] BC7 encoder still compiling after %lld ms; textures "
               "load uncompressed until it is ready\n",
               static_cast<long long>(wait.count()));
  return true;
}

bool VulkanEtc2Emulation::EncoderBuilding(VkDevice device) {
  const HostDevice* dev = state_->FindMutable(device);
  if (dev == nullptr) {
    return false;
  }
  const auto running = [](const std::future<bool>& future) {
    return future.valid() &&
           future.wait_for(std::chrono::seconds(0)) != std::future_status::ready;
  };
  return running(dev->encoder_build) || running(dev->encoder_check);
}

bool VulkanEtc2Emulation::EncoderPending() const {
  return state_->encoders_pending.load(std::memory_order_acquire) > 0;
}

void VulkanEtc2Emulation::FinishEncoder(VkQueue queue) {
  if (queue == VK_NULL_HANDLE || !EncoderPending()) {
    return;
  }
  const auto ready = [](const std::future<bool>& future) {
    return future.wait_for(std::chrono::seconds(0)) ==
           std::future_status::ready;
  };
  State::QueueFamily owner;
  {
    std::lock_guard<std::mutex> lock(state_->mutex);
    const auto found = state_->queue_families.find(queue);
    if (found == state_->queue_families.end()) {
      return;
    }
    owner = found->second;
  }
  HostDevice* const dev = state_->FindMutable(owner.device);
  if (dev == nullptr ||
      !dev->encoder_pending.load(std::memory_order_acquire) ||
      owner.family != dev->decode_family ||
      dev->encoder_busy.exchange(true, std::memory_order_acq_rel)) {
    return;
  }
  struct Release {
    std::atomic<bool>& busy;
    ~Release() { busy.store(false, std::memory_order_release); }
  } release{dev->encoder_busy};
  bool passed = false;
  if (dev->encoder_check.valid()) {
    if (!ready(dev->encoder_check)) {
      return;
    }
    passed = dev->encoder_check.get();
  } else {
    if (!ready(dev->encoder_build)) {
      return;
    }
    std::function<bool()> check =
        StartEncoder(*dev, queue, state_->encode_budget, state_->upscale);
    if (check) {
      dev->encoder_check = std::async(std::launch::async, std::move(check));
      return;
    }
  }
  if (dev->encoder_pending.exchange(false, std::memory_order_acq_rel)) {
    state_->encoders_pending.fetch_sub(1, std::memory_order_acq_rel);
  }
  EndEncoder(*dev, passed);
}

Etc2SubmitWait VulkanEtc2Emulation::PrepareSubmit(
    const VkCommandBuffer* command_buffers, std::uint32_t count,
    bool allow_async, VkQueue queue) {
  Etc2SubmitWait result;
  if (state_->staging_trim_due.load(std::memory_order_acquire)) {
    state_->TrimIdleStaging(TraceClockNanos());
  }
  if (command_buffers == nullptr || count == 0 ||
      !state_->has_commands.load(std::memory_order_acquire)) {
    return result;
  }
  result.decode_commands =
      state_->GpuDecodeCommands(command_buffers, count, queue);
  struct Work {
    PendingUpload upload;
    std::uint8_t* source = nullptr;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkDeviceSize memory_offset = 0;
    VkDeviceMemory source_memory = VK_NULL_HANDLE;
  };
  std::vector<Work> work;
  std::vector<BlockCopy> block_copies;
  // Orders are per command buffer; command buffers follow in submit order.
  std::uint64_t submit_order = 0;
  {
    std::lock_guard<std::mutex> lock(state_->mutex);
    // A secondary's orders sit where vkCmdExecuteCommands recorded it.
    auto collect = [this, &work, &block_copies](VkCommandBuffer command_buffer,
                                                std::uint64_t base) {
      const auto record = state_->commands.find(command_buffer);
      if (record == state_->commands.end()) {
        return;
      }
      for (const BlockCopy& copy : record->second.block_copies) {
        block_copies.push_back(copy);
        block_copies.back().order += base;
      }
      for (const PendingUpload& upload : record->second.uploads) {
        const auto binding = state_->buffers.find(upload.source);
        if (binding == state_->buffers.end()) {
          LogFailure("upload source buffer has no tracked memory binding");
          continue;
        }
        Work item;
        item.upload = upload;
        item.upload.order += base;
        item.source_memory = binding->second.memory;
        const VkDeviceSize absolute =
            binding->second.offset + upload.source_offset;
        const auto mapping = state_->mappings.find(binding->second.memory);
        const auto readable =
            state_->host_readable.find(binding->second.memory);
        if (mapping == state_->mappings.end() &&
            readable != state_->host_readable.end() && !readable->second) {
          LogFailure(upload.keep_only
                         ? "kept no blocks of an upload the host cannot read"
                         : "upload source is in memory the host cannot read");
          continue;
        }
        if (mapping == state_->mappings.end()) {
          item.memory = binding->second.memory;
          item.memory_offset = absolute;
        } else if (absolute >= mapping->second.offset &&
                   (mapping->second.size == VK_WHOLE_SIZE ||
                    (absolute - mapping->second.offset <=
                         mapping->second.size &&
                     upload.source_span <= mapping->second.size -
                                               (absolute -
                                                mapping->second.offset)))) {
          item.source = static_cast<std::uint8_t*>(mapping->second.data) +
                        (absolute - mapping->second.offset);
        } else {
          LogFailure("upload source lies outside the mapped range");
          continue;
        }
        work.push_back(item);
      }
    };
    for (std::uint32_t index = 0; index < count; ++index) {
      const auto record = state_->commands.find(command_buffers[index]);
      if (record == state_->commands.end()) {
        continue;
      }
      const std::uint64_t base = submit_order;
      submit_order += record->second.next_order;
      collect(command_buffers[index], base);
      const CommandRecord& primary = record->second;
      for (std::size_t inner = 0; inner < primary.secondaries.size();
           ++inner) {
        collect(primary.secondaries[inner],
                base + primary.secondary_orders[inner]);
      }
    }
  }
  if (work.empty() && block_copies.empty()) {
    return result;
  }
  VkDevice batch_device = VK_NULL_HANDLE;
  if (work.empty()) {
    {
      std::lock_guard<std::mutex> lock(state_->mutex);
      const auto found = state_->images.find(block_copies.front().image);
      if (found != state_->images.end()) {
        batch_device = found->second.device;
      }
    }
    // Copies behind a running decode queue after it, so the GPU waits
    // instead of this thread.
    const HostDevice* dev = state_->Find(batch_device);
    const std::uint64_t ticket = state_->TicketTouching(block_copies);
    if (!allow_async || dev == nullptr || dev->timeline == VK_NULL_HANDLE ||
        dev->signal_semaphore == nullptr ||
        ticket <= state_->CompletedTicket()) {
      state_->WaitForTicket(ticket);
      state_->FillBlockCopies(block_copies);
      return result;
    }
  } else {
    batch_device = work.front().upload.device;
  }
  // A submit carries one device, but a batch that somehow spans two cannot be
  // signalled by a single timeline, so it decodes on this thread instead.
  bool single_device = true;
  for (const Work& item : work) {
    if (item.upload.device != batch_device) {
      single_device = false;
      break;
    }
  }
  const HostDevice* batch_dev = state_->Find(batch_device);
  const bool async = allow_async && single_device && batch_dev != nullptr &&
                     batch_dev->timeline != VK_NULL_HANDLE &&
                     batch_dev->signal_semaphore != nullptr;
  // Copies that touch no mip this batch keeps blocks of run now, as they do
  // in a submit without uploads, so kept blocks alone never hold the GPU.
  if (async && !work.empty() && !block_copies.empty() &&
      std::all_of(work.begin(), work.end(),
                  [](const Work& item) { return item.upload.keep_only; })) {
    std::set<std::pair<VkImage, std::uint32_t>> kept;
    for (const Work& item : work) {
      kept.emplace(item.upload.image, item.upload.mip_level);
    }
    const bool apart = std::none_of(
        block_copies.begin(), block_copies.end(), [&](const BlockCopy& copy) {
          return kept.count({copy.image, copy.mip}) != 0 ||
                 kept.count({copy.keep, copy.keep_mip}) != 0;
        });
    // A copy that depends on a batch still running leaves the GPU to wait
    // instead of blocking this thread.
    if (apart && state_->TicketTouching(block_copies) <=
                     state_->CompletedTicket()) {
      state_->FillBlockCopies(block_copies);
      block_copies.clear();
    }
  }
  // Kept blocks feed only later copies, which run after them in ticket
  // order, so a batch that only keeps blocks writes nothing the GPU reads.
  // Its bytes are gathered now, so the GPU need not wait for it.
  const bool gpu_waits =
      !block_copies.empty() ||
      std::any_of(work.begin(), work.end(),
                  [](const Work& item) { return !item.upload.keep_only; });
  std::vector<VkImage> touched;
  touched.reserve(work.size() + 2 * block_copies.size());
  for (const Work& item : work) {
    touched.push_back(item.upload.image);
  }
  for (const BlockCopy& copy : block_copies) {
    touched.push_back(copy.image);
    touched.push_back(copy.keep);
  }
  std::sort(touched.begin(), touched.end());
  touched.erase(std::unique(touched.begin(), touched.end()), touched.end());
  touched.erase(std::remove(touched.begin(), touched.end(), VK_NULL_HANDLE),
                touched.end());

  TraceScope trace_scope(ActiveProfileTrace(),
                         async ? "etc2 gather" : "etc2 decode", "texture");
  // Mapped Vulkan memory is uncached or write-combined, which makes the
  // decoder's scattered byte reads and writes tens of times slower than on
  // heap memory. Compressed bytes are streamed into a heap scratch buffer,
  // decoded heap to heap, and the result streamed into the staging buffer.
  // Vulkan forbids mapping one memory object twice, so each unmapped source
  // memory is mapped once for the whole batch and unmapped after copying.
  struct TemporaryMapping {
    const HostDevice* dev = nullptr;
    std::uint8_t* data = nullptr;
  };
  std::unordered_map<VkDeviceMemory, TemporaryMapping> temporary;
  struct Copy {
    const std::uint8_t* source = nullptr;
    VkDeviceSize compressed = 0;
    VkDeviceSize decoded = 0;
  };
  std::vector<Copy> copies;
  std::vector<const PendingUpload*> copied_uploads;
  VkDeviceSize compressed_total = 0;
  VkDeviceSize decoded_total = 0;
  for (const Work& item : work) {
    const PendingUpload& upload = item.upload;
    const std::uint8_t* source = item.source;
    if (source == nullptr) {
      auto found = temporary.find(item.memory);
      if (found == temporary.end()) {
        const HostDevice* dev = state_->Find(upload.device);
        void* data = nullptr;
        if (dev == nullptr || dev->map_memory == nullptr ||
            dev->map_memory(dev->device, item.memory, 0, VK_WHOLE_SIZE, 0,
                            &data) != VK_SUCCESS) {
          LogFailure("could not map an unmapped upload source");
          continue;
        }
        found = temporary
                    .emplace(item.memory,
                             TemporaryMapping{
                                 dev, static_cast<std::uint8_t*>(data)})
                    .first;
      }
      source = found->second.data + item.memory_offset;
    }
    copies.push_back({source, upload.compressed, upload.decoded});
    copied_uploads.push_back(&upload);
    compressed_total += upload.compressed;
    decoded_total += upload.decoded;
  }
  trace_scope.Arg("uploads", static_cast<std::int64_t>(copies.size()));
  trace_scope.Arg("compressed_bytes",
                  static_cast<std::int64_t>(compressed_total));
  trace_scope.Arg("decoded_bytes", static_cast<std::int64_t>(decoded_total));

  std::unique_ptr<DecodeBatch> batch;
  if (async) {
    batch = state_->AcquireBatch();
    batch->device = batch_device;
  }
  // Owned copies, so the decode never reads the caller's stack.
  std::vector<PendingUpload> uploads;
  uploads.reserve(copied_uploads.size());
  for (const PendingUpload* upload : copied_uploads) {
    uploads.push_back(*upload);
  }
  std::vector<const std::uint8_t*> sources;
  sources.reserve(copies.size());
  for (const Copy& copy : copies) {
    sources.push_back(copy.source);
  }

  // Reading the application's staging means reading write-combined memory,
  // which is slow enough to show in a frame. When nothing had to be mapped
  // for this batch, the application's own mapping stays valid until the copy
  // completes, so the gather moves to the dispatcher with the decode and the
  // submitting thread keeps only the bookkeeping.
  const bool defer_gather = async && temporary.empty() && gpu_waits;

  if (!async) {
    std::lock_guard<std::mutex> scratch_lock(state_->scratch_mutex);
    state_->scratch_source.EnsureSize(compressed_total);
    if (state_->scratch_decoded.size() < decoded_total) {
      state_->scratch_decoded.resize(decoded_total);
    }
    GatherCompressed(uploads, sources, state_->scratch_source.data());
    for (const auto& [memory, mapping] : temporary) {
      if (mapping.dev->unmap_memory != nullptr) {
        mapping.dev->unmap_memory(mapping.dev->device, memory);
      }
    }
    state_->WaitForTicket(state_->IssuedTicket());
    state_->DecodeAndEmit(uploads, state_->scratch_source.data(),
                          state_->scratch_decoded.data(), block_copies);
    return result;
  }

  batch->source_bytes = compressed_total;
  batch->decoded_bytes = decoded_total;
  if (defer_gather) {
    batch->deferred_sources = std::move(sources);
  } else {
    batch->source.EnsureSize(compressed_total);
    GatherCompressed(uploads, sources, batch->source.data());
    for (const auto& [memory, mapping] : temporary) {
      if (mapping.dev->unmap_memory != nullptr) {
        mapping.dev->unmap_memory(mapping.dev->device, memory);
      }
    }
  }

  batch->uploads = std::move(uploads);
  batch->block_copies = std::move(block_copies);
  // The staging these uploads write into must outlive the decode, so the
  // command buffers that own it remember the ticket. The batch is queued
  // while the state lock is held, so a concurrent ReleaseCommandBuffer cannot
  // read a stale ticket and recycle staging the dispatcher is still writing.
  // Tickets only ever go up, so a record keeps the highest one it has seen.
  std::uint64_t ticket = 0;
  {
    std::lock_guard<std::mutex> lock(state_->mutex);
    ticket = state_->Enqueue(std::move(batch));
    state_->RememberTickets(touched, ticket);
    if (!gpu_waits) {
      return result;
    }
    if (defer_gather) {
      for (const Work& item : work) {
        state_->deferred_reads[item.source_memory] = ticket;
      }
    }
    const auto remember = [this, ticket](VkCommandBuffer command_buffer) {
      const auto record = state_->commands.find(command_buffer);
      if (record != state_->commands.end()) {
        record->second.last_ticket =
            std::max(record->second.last_ticket, ticket);
      }
    };
    for (std::uint32_t index = 0; index < count; ++index) {
      const auto record = state_->commands.find(command_buffers[index]);
      if (record == state_->commands.end()) {
        continue;
      }
      record->second.last_ticket =
          std::max(record->second.last_ticket, ticket);
      for (VkCommandBuffer secondary : record->second.secondaries) {
        remember(secondary);
      }
    }
  }
  trace_scope.Arg("ticket", static_cast<std::int64_t>(ticket));
  result.semaphore = batch_dev->timeline;
  result.value = ticket;
  return result;
}

bool VulkanEtc2Emulation::HasCommands() const {
  return state_->has_commands.load(std::memory_order_acquire) ||
         state_->has_parked_releases.load(std::memory_order_acquire);
}

void VulkanEtc2Emulation::ReleaseCommandBuffer(VkCommandBuffer command_buffer) {
  if (!state_->has_commands.load(std::memory_order_acquire) &&
      !state_->has_parked_releases.load(std::memory_order_acquire)) {
    return;
  }
  // A batch still decoding writes this staging and these command buffers,
  // so they are parked, not waited for: this runs on every reset.
  std::vector<Staging> doomed;
  std::vector<DecodeCommands> decode_commands;
  bool released = false;
  {
    std::lock_guard<std::mutex> lock(state_->mutex);
    const std::uint64_t completed = state_->CompletedTicket();
    const auto take = [&](std::vector<Staging>* staging,
                          std::vector<DecodeCommands>* decode) {
      doomed.insert(doomed.end(), staging->begin(), staging->end());
      decode_commands.insert(decode_commands.end(), decode->begin(),
                             decode->end());
      released = true;
    };
    auto& parked = state_->parked_releases;
    for (auto it = parked.begin(); it != parked.end();) {
      if (it->ticket > completed) {
        ++it;
        continue;
      }
      take(&it->staging, &it->decode_commands);
      it = parked.erase(it);
    }
    const auto record = state_->commands.find(command_buffer);
    if (record != state_->commands.end()) {
      CommandRecord& command = record->second;
      if (command.last_ticket > completed) {
        parked.push_back({command.last_ticket, std::move(command.staging),
                          std::move(command.decode_commands)});
      } else {
        take(&command.staging, &command.decode_commands);
      }
      state_->commands.erase(record);
      state_->has_commands.store(!state_->commands.empty(),
                                 std::memory_order_release);
    }
    state_->has_parked_releases.store(!parked.empty(),
                                      std::memory_order_release);
  }
  if (released) {
    state_->FreeDecodeCommands(decode_commands);
    state_->ReleaseStaging(doomed);
  }
}

}  // namespace mocktail::graphics
