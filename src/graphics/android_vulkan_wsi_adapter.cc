#include "mocktail/graphics/android_vulkan_wsi_adapter.h"

#include <algorithm>

namespace mocktail {
namespace graphics {
namespace {

bool Contains(const std::vector<std::string>& values,
              const std::string& candidate) {
  return std::find(values.begin(), values.end(), candidate) != values.end();
}

Status AppendUniqueExtension(const std::string& extension,
                             std::vector<std::string>* output) {
  if (extension.empty()) {
    return Status::Error(StatusCode::kInvalidArgument,
                         "Vulkan extension names must not be empty");
  }
  if (!Contains(*output, extension)) {
    output->push_back(extension);
  }
  return Status::Ok();
}

}  // namespace

VkResult NormalizeAndroidSwapchainResult(VkResult result) {
  return result == VK_SUBOPTIMAL_KHR ? VK_SUCCESS : result;
}

Status TranslateAndroidVulkanInstanceExtensions(
    const std::vector<std::string>& android_extensions,
    const std::vector<std::string>& host_wsi_extensions,
    std::vector<std::string>* host_extensions) {
  if (host_extensions == nullptr) {
    return Status::Error(StatusCode::kInvalidArgument,
                         "Vulkan extension output is required");
  }

  std::vector<std::string> translated;
  translated.reserve(android_extensions.size() + host_wsi_extensions.size());
  bool requested_android_surface = false;
  for (const std::string& extension : android_extensions) {
    if (extension == kAndroidSurfaceExtension) {
      requested_android_surface = true;
      continue;
    }
    Status status = AppendUniqueExtension(extension, &translated);
    if (!status.ok()) {
      return status;
    }
  }

  if (requested_android_surface) {
    if (host_wsi_extensions.empty()) {
      return Status::Error(
          StatusCode::kFailedPrecondition,
          "Android Vulkan surface requested without host WSI extensions");
    }
    for (const std::string& extension : host_wsi_extensions) {
      Status status = AppendUniqueExtension(extension, &translated);
      if (!status.ok()) {
        return status;
      }
    }
  }

  *host_extensions = std::move(translated);
  return Status::Ok();
}

}  // namespace graphics
}  // namespace mocktail
