#include "vulkan_etc2_policy.h"

#include "mocktail/graphics/texture_override.h"
#include "mocktail/graphics/vulkan_etc2_emulation.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <iterator>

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

std::uint32_t TopLevelCount(std::uint32_t scale) {
  std::uint32_t top = 0;
  while ((2u << top) <= scale) {
    ++top;
  }
  return top;
}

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

// Unset or anything but "0" means on.
bool OnUnlessZero(const char* value) {
  return value == nullptr || std::strcmp(value, "0") != 0;
}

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

}  // namespace mocktail::graphics
