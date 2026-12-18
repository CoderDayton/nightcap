#include "mocktail/vr/openxr_backend.h"
#include "mocktail/vr/vr_perf.h"
#include "mocktail/vr/vr_pose_math.h"

#include "vr/gles_transport.h"
#include "vr/vr_shaders_spirv.h"
// SMAA's precomputed area and search lookup textures (third_party/smaa).
#include "Textures/AreaTex.h"
#include "Textures/SearchTex.h"
#include <EGL/egl.h>
#include <GLES3/gl3.h>

#include <openxr/openxr.h>
#include <openxr/openxr_platform.h>

#include <dlfcn.h>
#include <link.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <thread>
#include <vector>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

namespace mocktail::vr {
namespace {

using Clock = std::chrono::steady_clock;
using SynchronizedQueueSubmit = VkResult(VKAPI_PTR *)(PFN_vkQueueSubmit,
                                                      VkDevice, VkQueue,
                                                      std::uint32_t,
                                                      const VkSubmitInfo *,
                                                      VkFence);
std::atomic<SynchronizedQueueSubmit> g_queue_submit_adapter{nullptr};
using SynchronizedDeviceIdle = VkResult(VKAPI_PTR *)(PFN_vkDeviceWaitIdle,
                                                     VkDevice);
std::atomic<SynchronizedDeviceIdle> g_device_idle_adapter{nullptr};

VkResult IdleHostDevice(PFN_vkDeviceWaitIdle raw, VkDevice device) {
  const auto synchronized =
      g_device_idle_adapter.load(std::memory_order_acquire);
  return synchronized ? synchronized(raw, device) : raw(device);
}

VkResult SubmitHostQueue(PFN_vkQueueSubmit raw, VkDevice device, VkQueue queue,
                         std::uint32_t count, const VkSubmitInfo *submits,
                         VkFence fence) {
  const auto synchronized =
      g_queue_submit_adapter.load(std::memory_order_acquire);
  return synchronized ? synchronized(raw, device, queue, count, submits, fence)
                      : raw(queue, count, submits, fence);
}

void Log(const char *format, ...) {
  va_list arguments;
  va_start(arguments, format);
  std::vfprintf(stderr, format, arguments);
  va_end(arguments);
  std::fflush(stderr);
}

void Require(bool condition, const std::string& message) {
  if (!condition) {
    throw std::runtime_error(message);
  }
}

template <typename T>
T XrInfo(XrStructureType type) {
  T value{};
  value.type = type;
  return value;
}

std::uint64_t EnvUnsigned(const char* name, std::uint64_t fallback) {
  const char* value = std::getenv(name);
  if (value == nullptr || value[0] == '\0') {
    return fallback;
  }
  const unsigned long long parsed = std::strtoull(value, nullptr, 10);
  return parsed > 0 ? static_cast<std::uint64_t>(parsed) : fallback;
}

double EnvDouble(const char* name, double fallback) {
  const char* value = std::getenv(name);
  if (value == nullptr || value[0] == '\0') {
    return fallback;
  }
  return std::strtod(value, nullptr);
}

std::string EnvString(const char* name, const char* fallback) {
  const char* value = std::getenv(name);
  return value != nullptr && value[0] != '\0' ? std::string(value)
                                              : std::string(fallback);
}

#ifndef MOCKTAIL_VR_DIAGNOSTICS
#define MOCKTAIL_VR_DIAGNOSTICS 0
#endif
// Desktop/acceptance diagnostics (scripted head pose, eye evidence dumps)
// exist only in builds configured with -DMOCKTAIL_VR_DIAGNOSTICS=ON; in
// normal builds their environment variables have no effect. Read once: the
// frame cycle consults them every frame.
const std::string& EvidenceDirectory() {
  static const std::string directory =
      MOCKTAIL_VR_DIAGNOSTICS ? EnvString("MOCKTAIL_VR_XR_EVIDENCE_DIR", "")
                              : std::string();
  return directory;
}
std::uint64_t EvidenceInterval() {
  static const std::uint64_t interval = std::max<std::uint64_t>(
      1, EnvUnsigned("MOCKTAIL_VR_XR_EVIDENCE_INTERVAL", 20));
  return interval;
}
const std::string& PoseSource() {
  static const std::string source =
      MOCKTAIL_VR_DIAGNOSTICS ? EnvString("MOCKTAIL_VR_POSE_SOURCE", "runtime")
                              : std::string("runtime");
  return source;
}

// Coordinate and pose math is shared with the unit tests through
// vr_pose_math.h, which documents every space and unit in the camera path, so
// the audited conventions cannot silently diverge from the backend.
using pose::Pose;
using pose::PoseInverse;
using pose::PoseMultiply;
using pose::Quat;
using pose::QuatFromYawPitch;
using pose::Vec3;

Pose XrToPose(const XrPosef& pose) {
  Pose result;
  result.position = Vec3{pose.position.x, pose.position.y, pose.position.z};
  result.orientation =
      Quat{pose.orientation.x, pose.orientation.y, pose.orientation.z,
           pose.orientation.w};
  return result;
}

// Bridge provenance exports (same-process direct linkage; the evidence layer
// resolves the identical symbols through dlsym).
extern "C" void* mocktail_vr_initializing_object();
extern "C" bool mocktail_vr_current_eye(void** self, int* eye,
                                        void** framebuffer);
extern "C" void mocktail_vr_consume_eye();

bool IsColorFormat(VkFormat format) {
  switch (format) {
    case VK_FORMAT_D16_UNORM:
    case VK_FORMAT_D16_UNORM_S8_UINT:
    case VK_FORMAT_D24_UNORM_S8_UINT:
    case VK_FORMAT_D32_SFLOAT:
    case VK_FORMAT_D32_SFLOAT_S8_UINT:
    case VK_FORMAT_X8_D24_UNORM_PACK32:
      return false;
    default:
      return true;
  }
}

VkFormat LinearTwin(VkFormat format) {
  switch (format) {
    case VK_FORMAT_R8G8B8A8_SRGB:
      return VK_FORMAT_R8G8B8A8_UNORM;
    case VK_FORMAT_B8G8R8A8_SRGB:
      return VK_FORMAT_B8G8R8A8_UNORM;
    default:
      return format;
  }
}

bool PreferSrgbSwapchain(const std::string &runtime_name) {
  static const std::string setting = EnvString("MOCKTAIL_VR_SRGB", "auto");
  return PreferSrgbEyeSwapchain(setting, runtime_name);
}

bool FormatIsCopyCompatible(VkFormat a, VkFormat b) {
  if (a == b) return true;
  if ((a == VK_FORMAT_R8G8B8A8_UNORM && b == VK_FORMAT_R8G8B8A8_SRGB) ||
      (a == VK_FORMAT_R8G8B8A8_SRGB && b == VK_FORMAT_R8G8B8A8_UNORM)) {
    return true;
  }
  if ((a == VK_FORMAT_B8G8R8A8_UNORM && b == VK_FORMAT_B8G8R8A8_SRGB) ||
      (a == VK_FORMAT_B8G8R8A8_SRGB && b == VK_FORMAT_B8G8R8A8_UNORM)) {
    return true;
  }
  return false;
}

VkFormat OtherChannelOrder(VkFormat format) {
  switch (format) {
    case VK_FORMAT_R8G8B8A8_UNORM: return VK_FORMAT_B8G8R8A8_UNORM;
    case VK_FORMAT_R8G8B8A8_SRGB: return VK_FORMAT_B8G8R8A8_SRGB;
    case VK_FORMAT_B8G8R8A8_UNORM: return VK_FORMAT_R8G8B8A8_UNORM;
    case VK_FORMAT_B8G8R8A8_SRGB: return VK_FORMAT_R8G8B8A8_SRGB;
    default: return VK_FORMAT_UNDEFINED;
  }
}

VkFormat SrgbSibling(VkFormat format) {
  switch (format) {
    case VK_FORMAT_R8G8B8A8_UNORM: return VK_FORMAT_R8G8B8A8_SRGB;
    case VK_FORMAT_R8G8B8A8_SRGB: return VK_FORMAT_R8G8B8A8_UNORM;
    case VK_FORMAT_B8G8R8A8_UNORM: return VK_FORMAT_B8G8R8A8_SRGB;
    case VK_FORMAT_B8G8R8A8_SRGB: return VK_FORMAT_B8G8R8A8_UNORM;
    default: return VK_FORMAT_UNDEFINED;
  }
}

OpenXrBackend* g_backend = nullptr;
// Read by the Vulkan adapter through mocktail_vr_xr_queue_sharing_requested().
std::atomic<bool> g_queue_sharing_requested{false};
std::mutex g_backend_slot_mutex;

}  // namespace

struct OpenXrBackend::VkProcs {
  PFN_vkGetInstanceProcAddr get_instance_proc_addr = nullptr;
  PFN_vkGetDeviceProcAddr get_device_proc_addr = nullptr;
  PFN_vkCreateBuffer CreateBuffer = nullptr;
  PFN_vkDestroyBuffer DestroyBuffer = nullptr;
  PFN_vkGetBufferMemoryRequirements GetBufferMemoryRequirements = nullptr;
  PFN_vkAllocateMemory AllocateMemory = nullptr;
  PFN_vkFreeMemory FreeMemory = nullptr;
  PFN_vkBindBufferMemory BindBufferMemory = nullptr;
  PFN_vkMapMemory MapMemory = nullptr;
  PFN_vkUnmapMemory UnmapMemory = nullptr;
  PFN_vkCmdCopyImageToBuffer CmdCopyImageToBuffer = nullptr;
  PFN_vkCmdCopyBufferToImage CmdCopyBufferToImage = nullptr;
  PFN_vkCreateImageView CreateImageView = nullptr;
  PFN_vkDestroyImageView DestroyImageView = nullptr;
  PFN_vkCreateCommandPool CreateCommandPool = nullptr;
  PFN_vkDestroyCommandPool DestroyCommandPool = nullptr;
  PFN_vkAllocateCommandBuffers AllocateCommandBuffers = nullptr;
  PFN_vkResetCommandBuffer ResetCommandBuffer = nullptr;
  PFN_vkBeginCommandBuffer BeginCommandBuffer = nullptr;
  PFN_vkEndCommandBuffer EndCommandBuffer = nullptr;
  PFN_vkCmdPipelineBarrier CmdPipelineBarrier = nullptr;
  PFN_vkCmdCopyImage CmdCopyImage = nullptr;
  PFN_vkCmdBlitImage CmdBlitImage = nullptr;
  PFN_vkCmdClearColorImage CmdClearColorImage = nullptr;
  PFN_vkGetPhysicalDeviceFormatProperties GetPhysicalDeviceFormatProperties = nullptr;
  PFN_vkCreateFence CreateFence = nullptr;
  PFN_vkDestroyFence DestroyFence = nullptr;
  PFN_vkCreateSemaphore CreateSemaphore = nullptr;
  PFN_vkDestroySemaphore DestroySemaphore = nullptr;
  PFN_vkResetFences ResetFences = nullptr;
  PFN_vkWaitForFences WaitForFences = nullptr;
  PFN_vkQueueSubmit QueueSubmit = nullptr;
  PFN_vkGetDeviceQueue GetDeviceQueue = nullptr;
  PFN_vkDeviceWaitIdle DeviceWaitIdle = nullptr;
  PFN_vkGetPhysicalDeviceMemoryProperties GetPhysicalDeviceMemoryProperties =
      nullptr;
  PFN_vkGetPhysicalDeviceQueueFamilyProperties
      GetPhysicalDeviceQueueFamilyProperties = nullptr;
  PFN_vkGetPhysicalDeviceProperties GetPhysicalDeviceProperties = nullptr;
  // FXAA and SMAA passes.
  PFN_vkCreateImage CreateImage = nullptr;
  PFN_vkDestroyImage DestroyImage = nullptr;
  PFN_vkGetImageMemoryRequirements GetImageMemoryRequirements = nullptr;
  PFN_vkBindImageMemory BindImageMemory = nullptr;
  PFN_vkCreateShaderModule CreateShaderModule = nullptr;
  PFN_vkDestroyShaderModule DestroyShaderModule = nullptr;
  PFN_vkCreateRenderPass CreateRenderPass = nullptr;
  PFN_vkDestroyRenderPass DestroyRenderPass = nullptr;
  PFN_vkCreateFramebuffer CreateFramebuffer = nullptr;
  PFN_vkDestroyFramebuffer DestroyFramebuffer = nullptr;
  PFN_vkCreatePipelineLayout CreatePipelineLayout = nullptr;
  PFN_vkDestroyPipelineLayout DestroyPipelineLayout = nullptr;
  PFN_vkCreateGraphicsPipelines CreateGraphicsPipelines = nullptr;
  PFN_vkDestroyPipeline DestroyPipeline = nullptr;
  PFN_vkCreateDescriptorSetLayout CreateDescriptorSetLayout = nullptr;
  PFN_vkDestroyDescriptorSetLayout DestroyDescriptorSetLayout = nullptr;
  PFN_vkCreateDescriptorPool CreateDescriptorPool = nullptr;
  PFN_vkDestroyDescriptorPool DestroyDescriptorPool = nullptr;
  PFN_vkAllocateDescriptorSets AllocateDescriptorSets = nullptr;
  PFN_vkUpdateDescriptorSets UpdateDescriptorSets = nullptr;
  PFN_vkCreateSampler CreateSampler = nullptr;
  PFN_vkDestroySampler DestroySampler = nullptr;
  PFN_vkCmdBeginRenderPass CmdBeginRenderPass = nullptr;
  PFN_vkCmdEndRenderPass CmdEndRenderPass = nullptr;
  PFN_vkCmdBindPipeline CmdBindPipeline = nullptr;
  PFN_vkCmdBindDescriptorSets CmdBindDescriptorSets = nullptr;
  PFN_vkCmdPushConstants CmdPushConstants = nullptr;
  PFN_vkCmdSetViewport CmdSetViewport = nullptr;
  PFN_vkCmdSetScissor CmdSetScissor = nullptr;
  PFN_vkCmdDraw CmdDraw = nullptr;
};

namespace {

// Records elapsed monotonic time into the opt-in perf collector. A no-op
// unless MOCKTAIL_VR_PERF is set, so the steady-state path is unaffected.
class ScopedStageTimer final {
 public:
  explicit ScopedStageTimer(perf::Stage stage)
      : stage_(stage), start_(perf::Enabled() ? perf::NowNs() : 0) {}
  ~ScopedStageTimer() {
    if (start_ != 0) {
      const std::uint64_t end = perf::NowNs();
      if (end >= start_) {
        perf::ProcessCollector().Record(stage_, end - start_);
      }
    }
  }
  ScopedStageTimer(const ScopedStageTimer&) = delete;
  ScopedStageTimer& operator=(const ScopedStageTimer&) = delete;

 private:
  perf::Stage stage_;
  std::uint64_t start_;
};

std::string XrResultText(XrInstance instance, XrResult result) {
  char text[XR_MAX_RESULT_STRING_SIZE]{};
  if (instance != XR_NULL_HANDLE) {
    (void)xrResultToString(instance, result, text);
  }
  if (!text[0]) {
    return std::to_string(static_cast<int>(result));
  }
  return text;
}

struct XrCallError : std::runtime_error {
  XrResult result;
  XrCallError(XrResult value, const std::string& message)
      : std::runtime_error(message), result(value) {}
};

void CheckXr(XrInstance instance, XrResult result, const char* operation) {
  if (XR_SUCCEEDED(result)) {
    return;
  }
  std::string message =
      std::string(operation) + " failed: " + XrResultText(instance, result);
  throw XrCallError(result, message);
}

}  // namespace

OpenXrBackend::~OpenXrBackend() { Disarm(); }

OpenXrBackend* ActiveVrBackend() {
  std::lock_guard<std::mutex> lock(g_backend_slot_mutex);
  return g_backend;
}

std::vector<std::string> LoadedSharedObjects() {
  std::vector<std::string> paths;
  dl_iterate_phdr(
      [](dl_phdr_info* info, std::size_t, void* data) {
        if (info->dlpi_name != nullptr && info->dlpi_name[0] != '\0') {
          static_cast<std::vector<std::string>*>(data)->emplace_back(
              info->dlpi_name);
        }
        return 0;
      },
      &paths);
  return paths;
}

std::vector<std::string> SharedObjectsLoadedSince(
    const std::vector<std::string>& before) {
  std::vector<std::string> added;
  for (const auto& path : LoadedSharedObjects()) {
    if (std::find(before.begin(), before.end(), path) == before.end()) {
      added.push_back(path);
    }
  }
  return added;
}

DeepBoundLibraries::DeepBoundLibraries(
    const std::vector<std::string>& paths) {
  for (const auto& path : paths) {
    if (void* handle =
            dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL | RTLD_DEEPBIND)) {
      handles_.push_back(handle);
    }
  }
}

DeepBoundLibraries::~DeepBoundLibraries() {
  for (auto it = handles_.rbegin(); it != handles_.rend(); ++it) {
    dlclose(*it);
  }
}

void OpenXrBackend::DestroyXrInstanceLocked() {
  {
    std::lock_guard<std::mutex> lock(controller_mutex_);
    actions_.Destroy();
    actions_created_ = false;
  }
  if (xr_instance_ != nullptr) {
    const auto instance = static_cast<XrInstance>(xr_instance_);
    (void)xrDestroyInstance(instance);
    xr_instance_ = nullptr;
  }
  xr_system_ = 0;
  xr_instance_used_ = false;
}

bool OpenXrBackend::EnsureXrInstanceLocked(std::string* error) {
  if (xr_instance_ != nullptr) {
    return true;
  }
  try {
    const auto libraries_before_runtime = LoadedSharedObjects();
    const DeepBoundLibraries runtime_libraries(runtime_libraries_);
    const char *vk_extensions[] = {XR_KHR_VULKAN_ENABLE2_EXTENSION_NAME};
    const char *gl_extensions[] = {XR_KHR_OPENGL_ES_ENABLE_EXTENSION_NAME,
                                   XR_MNDX_EGL_ENABLE_EXTENSION_NAME};
    std::vector<const char *> extensions =
        graphics_api_ == VrGraphicsApi::kVulkan
            ? std::vector<const char *>{vk_extensions[0]}
            : std::vector<const char *>{gl_extensions[0], gl_extensions[1]};
    std::uint32_t extension_count = 0;
    CheckXr(XR_NULL_HANDLE,
            xrEnumerateInstanceExtensionProperties(nullptr, 0, &extension_count,
                                                   nullptr),
            "xrEnumerateInstanceExtensionProperties count");
    Require(extension_count <= 4096, "OpenXR extension list is too large");
    std::vector<XrExtensionProperties> available(
        extension_count,
        XrInfo<XrExtensionProperties>(XR_TYPE_EXTENSION_PROPERTIES));
    if (extension_count != 0) {
      CheckXr(XR_NULL_HANDLE,
              xrEnumerateInstanceExtensionProperties(
                  nullptr, extension_count, &extension_count, available.data()),
              "xrEnumerateInstanceExtensionProperties");
    }
    for (const char *optional :
         {XR_FB_TOUCH_CONTROLLER_PRO_EXTENSION_NAME,
          XR_META_TOUCH_CONTROLLER_PLUS_EXTENSION_NAME}) {
      if (std::any_of(available.begin(), available.end(),
                      [&](const auto &entry) {
                        return std::strcmp(entry.extensionName, optional) == 0;
                      })) {
        extensions.push_back(optional);
      }
    }
    auto info = XrInfo<XrInstanceCreateInfo>(XR_TYPE_INSTANCE_CREATE_INFO);
    std::strcpy(info.applicationInfo.applicationName, "Mocktail Roblox VR");
    std::strcpy(info.applicationInfo.engineName, "Mocktail");
    info.applicationInfo.apiVersion = XR_MAKE_VERSION(1, 1, 0);
    info.enabledExtensionCount = static_cast<std::uint32_t>(extensions.size());
    info.enabledExtensionNames = extensions.data();
    XrInstance instance = XR_NULL_HANDLE;
    XrResult instance_result = xrCreateInstance(&info, &instance);
    if (instance_result == XR_ERROR_API_VERSION_UNSUPPORTED) {
      info.applicationInfo.apiVersion = XR_MAKE_VERSION(1, 0, 0);
      instance = XR_NULL_HANDLE;
      instance_result = xrCreateInstance(&info, &instance);
    }
    if (instance_result == XR_ERROR_RUNTIME_UNAVAILABLE) {
      throw std::runtime_error("xrCreateInstance: " +
          VrRuntimeUnavailableHint(!user_manifest_.empty(), runtime_manifest_));
    }
    if (instance_result == XR_ERROR_EXTENSION_NOT_PRESENT &&
        graphics_api_ == VrGraphicsApi::kOpenGles) {
      throw std::runtime_error(
          "OpenGL VR requires runtime extensions XR_KHR_opengl_es_enable and "
          "XR_MNDX_egl_enable; select direct-vulkan if the runtime does not "
          "support EGL.");
    }
    CheckXr(XR_NULL_HANDLE, instance_result, "xrCreateInstance");
    xr_instance_ = instance;
    if (runtime_libraries_.empty()) {
      runtime_libraries_ = SharedObjectsLoadedSince(libraries_before_runtime);
    }

    XrInstanceProperties properties =
        XrInfo<XrInstanceProperties>(XR_TYPE_INSTANCE_PROPERTIES);
    if (XR_SUCCEEDED(xrGetInstanceProperties(instance, &properties))) {
      runtime_name_ = properties.runtimeName;
      Log("  [vr-backend] OpenXR runtime: %s %u.%u.%u\n",
          properties.runtimeName,
          XR_VERSION_MAJOR(properties.runtimeVersion),
          XR_VERSION_MINOR(properties.runtimeVersion),
          XR_VERSION_PATCH(properties.runtimeVersion));
    }

    auto system = XrInfo<XrSystemGetInfo>(XR_TYPE_SYSTEM_GET_INFO);
    system.formFactor = XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY;
    const XrResult system_result =
        xrGetSystem(instance, &system, &xr_system_);
    if (system_result == XR_ERROR_FORM_FACTOR_UNAVAILABLE) {
      // The runtime answered but exposes no HMD: with WiVRn this is the exact
      // state while the server runs with no headset connected.
      throw std::runtime_error(
          "The OpenXR runtime is reachable but reports no connected headset "
          "(XR_ERROR_FORM_FACTOR_UNAVAILABLE). Start WiVRn or SteamVR with "
          "ALVR "
          "and connect the headset first; VR applications can only run while "
          "the headset connection is established.");
    }
    CheckXr(instance, system_result, "xrGetSystem");
    Require(xr_system_ != XR_NULL_SYSTEM_ID,
            "The OpenXR runtime exposes no head-mounted display system");

    if (graphics_api_ == VrGraphicsApi::kVulkan) {
      auto graphics_requirements = XrInfo<XrGraphicsRequirementsVulkan2KHR>(
          XR_TYPE_GRAPHICS_REQUIREMENTS_VULKAN2_KHR);
      auto get_requirements =
          reinterpret_cast<PFN_xrGetVulkanGraphicsRequirements2KHR>(
              ResolveFunction("xrGetVulkanGraphicsRequirements2KHR"));
      CheckXr(instance,
              get_requirements(instance, xr_system_, &graphics_requirements),
              "xrGetVulkanGraphicsRequirements2KHR");
      Log("  [vr-backend] runtime Vulkan requirement: %u.%u - %u.%u\n",
          XR_VERSION_MAJOR(graphics_requirements.minApiVersionSupported),
          XR_VERSION_MINOR(graphics_requirements.minApiVersionSupported),
          XR_VERSION_MAJOR(graphics_requirements.maxApiVersionSupported),
          XR_VERSION_MINOR(graphics_requirements.maxApiVersionSupported));

    } else {
      auto requirements = XrInfo<XrGraphicsRequirementsOpenGLESKHR>(
          XR_TYPE_GRAPHICS_REQUIREMENTS_OPENGL_ES_KHR);
      auto get = reinterpret_cast<PFN_xrGetOpenGLESGraphicsRequirementsKHR>(
          ResolveFunction("xrGetOpenGLESGraphicsRequirementsKHR"));
      CheckXr(instance, get(instance, xr_system_, &requirements),
              "xrGetOpenGLESGraphicsRequirementsKHR");
      gl_min_version_ = requirements.minApiVersionSupported;
      gl_max_version_ = requirements.maxApiVersionSupported;
    }
    // Controller actions are instance-level: create them once here so every
    // session (including a recreated one) can attach without re-suggesting
    // bindings. A failure degrades to no controller input, not to no XR.
    std::lock_guard<std::mutex> controller_lock(controller_mutex_);
    const Status actions_status = actions_.Create(instance);
    actions_created_ = actions_status.ok();
    if (!actions_created_) {
      Log("  [vr-backend] controller actions unavailable: %s (XR output "
          "continues without controller input)\n",
          actions_status.message().c_str());
    }
    return true;
  } catch (const std::exception& err) {
    if (error != nullptr) {
      *error = err.what();
    }
    DestroyXrInstanceLocked();
    return false;
  }
}

void internal::RequestVulkanQueueSharing() {
  g_queue_sharing_requested.store(true, std::memory_order_release);
}

Status OpenXrBackend::Arm(VrGraphicsApi graphics_api) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (armed_.load(std::memory_order_acquire)) {
    return Status::Ok();
  }
  {
    std::lock_guard<std::mutex> slot_lock(g_backend_slot_mutex);
    if (g_backend != nullptr && g_backend != this) {
      return Status::Error(StatusCode::kFailedPrecondition,
                           "another OpenXR backend owns the process");
    }
    g_backend = this;
  }
  try {
    user_manifest_ = EnvString("XR_RUNTIME_JSON", "");
    const auto preference = EnvString("MOCKTAIL_VR_RUNTIME", "auto");
    Require(
        preference == "auto" || preference == "system" ||
            preference == "wivrn" || preference == "monado" ||
            preference == "steamvr" || preference == "alvr",
        "MOCKTAIL_VR_RUNTIME must be auto, system, wivrn, monado, steamvr, "
        "or alvr");
    const auto discovery =
        user_manifest_.empty()
            ? DiscoverVrRuntime(
                  preference, EnvString("HOME", ""),
                  EnvString("XDG_CONFIG_HOME", ""),
                  EnvString("XDG_CONFIG_DIRS", ""),
                  EnvString("XDG_RUNTIME_DIR",
                            ("/run/user/" + std::to_string(getuid())).c_str()))
            : VrRuntimeDiscovery{{}, "explicit XR_RUNTIME_JSON override"};
    runtime_manifest_ =
        SelectVrRuntimeManifest(user_manifest_, discovery.candidates);
    Log("  [vr-backend] runtime selection: %s\n", discovery.reason.c_str());
    Require(!runtime_manifest_.empty() ||
                (preference != "steamvr" && preference != "alvr" &&
                 preference != "wivrn" && preference != "monado"),
            "Selected VR runtime was not found. For ALVR, install SteamVR and "
            "set XR_RUNTIME_JSON "
            "to its steamxr_linux64.json if automatic discovery cannot find "
            "the installation. "
            "For WiVRn, install its native runtime or select its manifest "
            "explicitly.");
    if (!runtime_manifest_.empty()) {
      Require(setenv("XR_RUNTIME_JSON", runtime_manifest_.c_str(), 1) == 0,
              "Cannot select the OpenXR runtime");
      Log("  [vr-backend] runtime manifest: %s\n", runtime_manifest_.c_str());
    } else {
      Log("  [vr-backend] using registered OpenXR runtime; connect the headset "
          "in WiVRn or SteamVR/ALVR first\n");
    }
    graphics_api_ = graphics_api;
    if (graphics_api_ == VrGraphicsApi::kVulkan) {
      vk_loader_ = dlopen("libvulkan.so.1", RTLD_NOW | RTLD_LOCAL);
      Require(vk_loader_ != nullptr,
              "Cannot load the host Vulkan loader libvulkan.so.1");
      auto loader_gipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(
          dlsym(vk_loader_, "vkGetInstanceProcAddr"));
      Require(loader_gipa != nullptr, "Host vkGetInstanceProcAddr is missing");
    }
    std::string err;
    if (!EnsureXrInstanceLocked(&err)) {
      throw std::runtime_error(err);
    }
    armed_.store(true, std::memory_order_release);
    // From here the runtime and the eye copies share the guest's queue, so
    // the Vulkan adapter must serialize queue calls. Armed before Roblox
    // creates its device, so no queue call ever started unlocked.
    internal::RequestVulkanQueueSharing();
    Log("  [vr-backend] armed: OpenXR instance/system ready; awaiting guest "
        "%s\n",
        graphics_api_ == VrGraphicsApi::kVulkan ? "Vulkan device"
                                                : "OpenGL ES / EGL context");
    return Status::Ok();
  } catch (const std::exception& error) {
    DisarmLocked();
    return Status::Error(StatusCode::kUnavailable, error.what());
  }
}

void OpenXrBackend::Disarm() {
  // Lock order: frame_mutex_, then mutex_ (see NoteHostPresent).
  std::lock_guard<std::mutex> frame(frame_mutex_);
  std::lock_guard<std::mutex> lock(mutex_);
  DisarmLocked();
}

void OpenXrBackend::DisarmLocked() {
  TeardownSessionLocked("disarm");
  DestroyXrInstanceLocked();
  if (gles_)
    gles_->Destroy();
  delete gles_;
  gles_ = nullptr;
  runtime_name_.clear();
  vk_instance_ = VK_NULL_HANDLE;
  if (vk_loader_ != nullptr) {
    dlclose(vk_loader_);
    vk_loader_ = nullptr;
  }
  user_manifest_.clear();
  runtime_manifest_.clear();
  armed_.store(false, std::memory_order_release);
  recording_.store(false, std::memory_order_release);
  eyes_bound_.store(false, std::memory_order_release);
  {
    std::lock_guard<std::mutex> slot_lock(g_backend_slot_mutex);
    if (g_backend == this) {
      g_backend = nullptr;
    }
  }
}

std::string OpenXrBackend::runtime_name() const {
  std::lock_guard<std::mutex> lock(mutex_);
  // Captured once at xrCreateInstance; reporting the cached value avoids a
  // second xrGetInstanceProperties call and re-entrancy from the bind-time
  // diagnostics that already hold the mutex.
  return runtime_name_;
}

void* OpenXrBackend::ResolveFunction(const char* name) const {
  PFN_xrVoidFunction function = nullptr;
  CheckXr(static_cast<XrInstance>(xr_instance_),
          xrGetInstanceProcAddr(static_cast<XrInstance>(xr_instance_), name,
                                &function),
          name);
  Require(function != nullptr, std::string("Missing OpenXR function: ") + name);
  return reinterpret_cast<void*>(function);
}

bool OpenXrBackend::CreateVulkanInstance(
    const VkInstanceCreateInfo* create_info,
    const VkAllocationCallbacks* allocator, VkInstance* instance,
    VkResult* result) {
  // Lock order: frame_mutex_, then mutex_ (see NoteHostPresent).
  std::lock_guard<std::mutex> frame(frame_mutex_);
  std::lock_guard<std::mutex> lock(mutex_);
  if (!armed_.load(std::memory_order_acquire) || vk_loader_ == nullptr) {
    return false;
  }
  try {
    if (xr_instance_used_ || vk_instance_ != VK_NULL_HANDLE ||
        xr_session_ != nullptr) {
      TeardownSessionLocked("recycling OpenXR instance for new Vulkan instance");
      DestroyXrInstanceLocked();
      vk_instance_ = VK_NULL_HANDLE;
    }
    if (xr_instance_ == nullptr) {
      std::string err;
      if (!EnsureXrInstanceLocked(&err)) {
        Log("  [vr-backend] failed to recreate OpenXR instance: %s\n",
            err.c_str());
        return false;
      }
    }
    auto loader_gipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(
        dlsym(vk_loader_, "vkGetInstanceProcAddr"));
    Require(loader_gipa != nullptr, "Host vkGetInstanceProcAddr is missing");
    auto xr_create = reinterpret_cast<PFN_xrCreateVulkanInstanceKHR>(
        ResolveFunction("xrCreateVulkanInstanceKHR"));
    auto xr_info = XrInfo<XrVulkanInstanceCreateInfoKHR>(
        XR_TYPE_VULKAN_INSTANCE_CREATE_INFO_KHR);
    xr_info.systemId = xr_system_;
    xr_info.pfnGetInstanceProcAddr = loader_gipa;
    xr_info.vulkanCreateInfo = create_info;
    VkInstance created = VK_NULL_HANDLE;
    VkResult vk_result = VK_ERROR_INITIALIZATION_FAILED;
    CheckXr(static_cast<XrInstance>(xr_instance_),
            xr_create(static_cast<XrInstance>(xr_instance_), &xr_info,
                      &created, &vk_result),
            "xrCreateVulkanInstanceKHR");
    if (vk_result != VK_SUCCESS) {
      *result = vk_result;
      *instance = VK_NULL_HANDLE;
      return true;
    }
    vk_instance_ = created;
    xr_instance_used_ = true;
    *instance = created;
    *result = VK_SUCCESS;
    Log("  [vr-backend] guest VkInstance created through the OpenXR runtime\n");
    return true;
  } catch (const std::exception& error) {
    Log("  [vr-backend] XR instance creation hook failed: %s; falling back "
        "to the plain host loader path\n",
        error.what());
    return false;
  }
}

bool OpenXrBackend::CreateVulkanDevice(VkPhysicalDevice physical_device,
                                       const VkDeviceCreateInfo* create_info,
                                       const VkAllocationCallbacks* allocator,
                                       VkDevice* device, VkResult* result) {
  // Lock order: frame_mutex_, then mutex_ (see NoteHostPresent).
  std::lock_guard<std::mutex> frame(frame_mutex_);
  std::lock_guard<std::mutex> lock(mutex_);
  if (!armed_.load(std::memory_order_acquire) || xr_instance_ == nullptr ||
      vk_instance_ == VK_NULL_HANDLE || vk_loader_ == nullptr) {
    return false;
  }
  try {
    auto loader_gipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(
        dlsym(vk_loader_, "vkGetInstanceProcAddr"));
    Require(loader_gipa != nullptr, "Host vkGetInstanceProcAddr is missing");

    auto get_graphics_device =
        reinterpret_cast<PFN_xrGetVulkanGraphicsDevice2KHR>(
            ResolveFunction("xrGetVulkanGraphicsDevice2KHR"));
    auto device_get_info = XrInfo<XrVulkanGraphicsDeviceGetInfoKHR>(
        XR_TYPE_VULKAN_GRAPHICS_DEVICE_GET_INFO_KHR);
    device_get_info.systemId = xr_system_;
    device_get_info.vulkanInstance = vk_instance_;
    VkPhysicalDevice runtime_device = VK_NULL_HANDLE;
    CheckXr(static_cast<XrInstance>(xr_instance_),
            get_graphics_device(static_cast<XrInstance>(xr_instance_),
                                &device_get_info, &runtime_device),
            "xrGetVulkanGraphicsDevice2KHR");
    if (runtime_device != physical_device) {
      // The runtime can only share images on its own GPU. Using it for
      // Roblox is not possible here (Roblox already chose its device, queue
      // families and memory types), so let the plain loader create Roblox's
      // device and keep playing without headset output.
      const auto properties_of =
          reinterpret_cast<PFN_vkGetPhysicalDeviceProperties>(
              loader_gipa(vk_instance_, "vkGetPhysicalDeviceProperties"));
      VkPhysicalDeviceProperties guest_gpu{}, runtime_gpu{};
      if (properties_of != nullptr) {
        properties_of(physical_device, &guest_gpu);
        if (runtime_device != VK_NULL_HANDLE)
          properties_of(runtime_device, &runtime_gpu);
      }
      Log("  [vr-backend] XR OUTPUT UNAVAILABLE: Roblox renders on '%s' but "
          "the OpenXR runtime uses '%s'. Continuing without headset output; "
          "select the runtime's GPU for Roblox (e.g. DRI_PRIME or "
          "MESA_VK_DEVICE_SELECT) to use VR.\n",
          guest_gpu.deviceName[0] ? guest_gpu.deviceName : "unknown GPU",
          runtime_gpu.deviceName[0] ? runtime_gpu.deviceName : "unknown GPU");
      return false;
    }

    auto xr_create = reinterpret_cast<PFN_xrCreateVulkanDeviceKHR>(
        ResolveFunction("xrCreateVulkanDeviceKHR"));
    auto xr_info = XrInfo<XrVulkanDeviceCreateInfoKHR>(
        XR_TYPE_VULKAN_DEVICE_CREATE_INFO_KHR);
    xr_info.systemId = xr_system_;
    xr_info.pfnGetInstanceProcAddr = loader_gipa;
    xr_info.vulkanPhysicalDevice = physical_device;
    xr_info.vulkanCreateInfo = create_info;
    VkDevice created = VK_NULL_HANDLE;
    VkResult vk_result = VK_ERROR_INITIALIZATION_FAILED;
    CheckXr(static_cast<XrInstance>(xr_instance_),
            xr_create(static_cast<XrInstance>(xr_instance_), &xr_info, &created,
                      &vk_result),
            "xrCreateVulkanDeviceKHR");
    if (vk_result != VK_SUCCESS) {
      *result = vk_result;
      *device = VK_NULL_HANDLE;
      return true;
    }
    *device = created;
    *result = VK_SUCCESS;
    // From here the runtime-created device is the guest device; never fall
    // back to a second plain vkCreateDevice. Session setup failures degrade
    // to the native-stereo diagnostic path with an explicit log.
    try {
      SetupDeviceAfterCreationLocked(physical_device, created, create_info);
    } catch (const std::exception& setup_error) {
      Log("  [vr-backend] XR OUTPUT UNAVAILABLE: %s. Roblox continues in "
          "native-stereo diagnostic mode.\n",
          setup_error.what());
    }
    return true;
  } catch (const std::exception& error) {
    Log("  [vr-backend] XR device creation hook failed: %s; falling back to "
        "the plain host loader path\n",
        error.what());
    return false;
  }
}

void OpenXrBackend::SetupDeviceAfterCreationLocked(
    VkPhysicalDevice physical_device, VkDevice created,
    const VkDeviceCreateInfo *create_info) {
  vk_device_ = created;
  vk_physical_device_ = physical_device;
  auto loader_gipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(
      dlsym(vk_loader_, "vkGetInstanceProcAddr"));
  Require(loader_gipa != nullptr, "Host vkGetInstanceProcAddr is missing");
  delete vk_;
  vk_ = new VkProcs();
  vk_->get_instance_proc_addr = loader_gipa;
  vk_->get_device_proc_addr = reinterpret_cast<PFN_vkGetDeviceProcAddr>(
      loader_gipa(vk_instance_, "vkGetDeviceProcAddr"));
  Require(vk_->get_device_proc_addr != nullptr,
          "Host vkGetDeviceProcAddr is missing");
#define MOCKTAIL_BACKEND_VK_FN(name)                                           \
  vk_->name = reinterpret_cast<PFN_vk##name>(                                  \
      vk_->get_device_proc_addr(created, "vk" #name));                         \
  Require(vk_->name != nullptr, "Missing Vulkan function: vk" #name);
  MOCKTAIL_BACKEND_VK_FN(CreateBuffer)
  MOCKTAIL_BACKEND_VK_FN(DestroyBuffer)
  MOCKTAIL_BACKEND_VK_FN(GetBufferMemoryRequirements)
  MOCKTAIL_BACKEND_VK_FN(AllocateMemory)
  MOCKTAIL_BACKEND_VK_FN(FreeMemory)
  MOCKTAIL_BACKEND_VK_FN(BindBufferMemory)
  MOCKTAIL_BACKEND_VK_FN(MapMemory)
  MOCKTAIL_BACKEND_VK_FN(UnmapMemory)
  MOCKTAIL_BACKEND_VK_FN(CmdCopyImageToBuffer)
  MOCKTAIL_BACKEND_VK_FN(CmdCopyBufferToImage)
  MOCKTAIL_BACKEND_VK_FN(CreateImageView)
  MOCKTAIL_BACKEND_VK_FN(DestroyImageView)
  MOCKTAIL_BACKEND_VK_FN(CreateCommandPool)
  MOCKTAIL_BACKEND_VK_FN(DestroyCommandPool)
  MOCKTAIL_BACKEND_VK_FN(AllocateCommandBuffers)
  MOCKTAIL_BACKEND_VK_FN(ResetCommandBuffer)
  MOCKTAIL_BACKEND_VK_FN(BeginCommandBuffer)
  MOCKTAIL_BACKEND_VK_FN(EndCommandBuffer)
  MOCKTAIL_BACKEND_VK_FN(CmdPipelineBarrier)
  MOCKTAIL_BACKEND_VK_FN(CmdCopyImage)
  MOCKTAIL_BACKEND_VK_FN(CmdBlitImage)
  MOCKTAIL_BACKEND_VK_FN(CmdClearColorImage)
  MOCKTAIL_BACKEND_VK_FN(CreateFence)
  MOCKTAIL_BACKEND_VK_FN(DestroyFence)
  MOCKTAIL_BACKEND_VK_FN(CreateSemaphore)
  MOCKTAIL_BACKEND_VK_FN(DestroySemaphore)
  MOCKTAIL_BACKEND_VK_FN(ResetFences)
  MOCKTAIL_BACKEND_VK_FN(WaitForFences)
  MOCKTAIL_BACKEND_VK_FN(QueueSubmit)
  MOCKTAIL_BACKEND_VK_FN(GetDeviceQueue)
  MOCKTAIL_BACKEND_VK_FN(DeviceWaitIdle)
  MOCKTAIL_BACKEND_VK_FN(CreateShaderModule)
  MOCKTAIL_BACKEND_VK_FN(DestroyShaderModule)
  MOCKTAIL_BACKEND_VK_FN(CreateRenderPass)
  MOCKTAIL_BACKEND_VK_FN(DestroyRenderPass)
  MOCKTAIL_BACKEND_VK_FN(CreateFramebuffer)
  MOCKTAIL_BACKEND_VK_FN(DestroyFramebuffer)
  MOCKTAIL_BACKEND_VK_FN(CreatePipelineLayout)
  MOCKTAIL_BACKEND_VK_FN(DestroyPipelineLayout)
  MOCKTAIL_BACKEND_VK_FN(CreateGraphicsPipelines)
  MOCKTAIL_BACKEND_VK_FN(DestroyPipeline)
  MOCKTAIL_BACKEND_VK_FN(CreateDescriptorSetLayout)
  MOCKTAIL_BACKEND_VK_FN(DestroyDescriptorSetLayout)
  MOCKTAIL_BACKEND_VK_FN(CreateDescriptorPool)
  MOCKTAIL_BACKEND_VK_FN(DestroyDescriptorPool)
  MOCKTAIL_BACKEND_VK_FN(AllocateDescriptorSets)
  MOCKTAIL_BACKEND_VK_FN(UpdateDescriptorSets)
  MOCKTAIL_BACKEND_VK_FN(CreateSampler)
  MOCKTAIL_BACKEND_VK_FN(DestroySampler)
  MOCKTAIL_BACKEND_VK_FN(CmdBeginRenderPass)
  MOCKTAIL_BACKEND_VK_FN(CmdEndRenderPass)
  MOCKTAIL_BACKEND_VK_FN(CmdBindPipeline)
  MOCKTAIL_BACKEND_VK_FN(CmdBindDescriptorSets)
  MOCKTAIL_BACKEND_VK_FN(CmdPushConstants)
  MOCKTAIL_BACKEND_VK_FN(CmdSetViewport)
  MOCKTAIL_BACKEND_VK_FN(CmdSetScissor)
  MOCKTAIL_BACKEND_VK_FN(CmdDraw)
  MOCKTAIL_BACKEND_VK_FN(CreateImage)
  MOCKTAIL_BACKEND_VK_FN(DestroyImage)
  MOCKTAIL_BACKEND_VK_FN(GetImageMemoryRequirements)
  MOCKTAIL_BACKEND_VK_FN(BindImageMemory)
#undef MOCKTAIL_BACKEND_VK_FN
#define MOCKTAIL_BACKEND_VK_INSTANCE_FN(name)                                  \
  vk_->name =                                                                  \
      reinterpret_cast<PFN_vk##name>(loader_gipa(vk_instance_, "vk" #name));   \
  Require(vk_->name != nullptr, "Missing Vulkan function: vk" #name);
  MOCKTAIL_BACKEND_VK_INSTANCE_FN(GetPhysicalDeviceMemoryProperties)
  MOCKTAIL_BACKEND_VK_INSTANCE_FN(GetPhysicalDeviceQueueFamilyProperties)
  MOCKTAIL_BACKEND_VK_INSTANCE_FN(GetPhysicalDeviceProperties)
  MOCKTAIL_BACKEND_VK_INSTANCE_FN(GetPhysicalDeviceFormatProperties)
#undef MOCKTAIL_BACKEND_VK_INSTANCE_FN

    VkPhysicalDeviceProperties device_properties{};
    vk_->GetPhysicalDeviceProperties(physical_device, &device_properties);

    std::string error;
    if (!InitializeSessionLocked(physical_device, created, create_info,
                                 &error)) {
      Log("  [vr-backend] XR OUTPUT UNAVAILABLE on GPU '%s': %s. Roblox "
          "continues in native-stereo diagnostic mode.\n",
          device_properties.deviceName, error.c_str());
      return;
    }
    Log("  [vr-backend] XR session bound to guest VkDevice: gpu=%s runtime=%s "
        "pose_source=%s\n",
        device_properties.deviceName, runtime_name_.c_str(),
        PoseSource().c_str());
}

bool OpenXrBackend::InitializeSessionLocked(
    VkPhysicalDevice physical_device, VkDevice device,
    const VkDeviceCreateInfo* create_info, std::string* error) {
  try {
    // Pick the queue family the guest gave graphics queues on; the XR binding
    // must name a family of this very device.
    std::uint32_t family_count = 0;
    vk_->GetPhysicalDeviceQueueFamilyProperties(physical_device, &family_count,
                                                nullptr);
    Require(family_count > 0 && family_count <= 256,
            "the GPU has no usable queue families");
    std::vector<VkQueueFamilyProperties> families(family_count);
    vk_->GetPhysicalDeviceQueueFamilyProperties(physical_device, &family_count,
                                                families.data());
    std::uint32_t chosen_family = create_info ? UINT32_MAX : vk_queue_family_;
    for (std::uint32_t index = 0; create_info && index < create_info->queueCreateInfoCount;
         ++index) {
      const VkDeviceQueueCreateInfo& queue_info =
          create_info->pQueueCreateInfos[index];
      if (queue_info.queueFamilyIndex >= family_count ||
          queue_info.queueCount == 0 || queue_info.flags != 0) {
        continue;
      }
      if (families[queue_info.queueFamilyIndex].queueFlags &
          VK_QUEUE_GRAPHICS_BIT) {
        chosen_family = queue_info.queueFamilyIndex;
        break;
      }
    }
    Require(chosen_family < family_count && (families[chosen_family].queueFlags & VK_QUEUE_GRAPHICS_BIT),
            "the guest device requested no graphics queue family");
    vk_queue_family_ = chosen_family;
    if (create_info) {
      device_queue_families_.clear();
      for (std::uint32_t i = 0; i < create_info->queueCreateInfoCount; ++i) {
        const auto &requested = create_info->pQueueCreateInfos[i];
        if (requested.queueCount && requested.flags == 0 &&
            std::find(
                device_queue_families_.begin(), device_queue_families_.end(),
                requested.queueFamilyIndex) == device_queue_families_.end())
          device_queue_families_.push_back(requested.queueFamilyIndex);
      }
    }
    vk_->GetDeviceQueue(device, chosen_family, 0, &vk_graphics_queue_);
    Require(vk_graphics_queue_ != VK_NULL_HANDLE,
            "missing guest graphics queue");
    queue_families_[vk_graphics_queue_] = chosen_family;

    auto binding = XrInfo<XrGraphicsBindingVulkan2KHR>(
        XR_TYPE_GRAPHICS_BINDING_VULKAN2_KHR);
    binding.instance = vk_instance_;
    binding.physicalDevice = physical_device;
    binding.device = device;
    binding.queueFamilyIndex = chosen_family;
    binding.queueIndex = 0;
    auto session_info =
        XrInfo<XrSessionCreateInfo>(XR_TYPE_SESSION_CREATE_INFO);
    session_info.next = &binding;
    session_info.systemId = xr_system_;
    XrSession session = XR_NULL_HANDLE;
    CheckXr(static_cast<XrInstance>(xr_instance_),
            xrCreateSession(static_cast<XrInstance>(xr_instance_),
                            &session_info, &session),
            "xrCreateSession");
    xr_session_ = session;

    return InitializeSessionResourcesLocked(error);
  } catch (const std::exception &exception) {
    *error = exception.what();
    TeardownSessionLocked("session init failure", session_recovery_pending_);
    return false;
  }
}

Status OpenXrBackend::AttachGlesContext(void *display, void *config,
                                        void *context, void *egl_get_proc,
                                        void *(*resolve)(const char *)) {
  // Lock order: frame_mutex_, then mutex_ (see NoteHostPresent).
  std::lock_guard<std::mutex> frame(frame_mutex_);
  std::lock_guard<std::mutex> lock(mutex_);
  if (!armed_ || graphics_api_ != VrGraphicsApi::kOpenGles ||
      gles_attach_failed_)
    return Status::Ok();
  try {
    if (gles_) {
      Require(gles_->context() == context && gles_->display() == display &&
                  gles_->IsCurrent(),
              "OpenGL VR cannot switch to a different live EGL context");
      gles_->MakeCurrent();
      return Status::Ok();
    }
    gles_ = new GlesTransport;
    std::string error;
    Require(gles_->Initialize(display, config, context, egl_get_proc, resolve,
                              &error),
            error);
    Require(gles_->version() >= gl_min_version_ &&
                gles_->version() <= gl_max_version_,
            "EGL context version is outside the OpenXR runtime's OpenGL ES "
            "requirements");
    Require(InitializeGlesSessionLocked(&error), error);
    Log("  [vr-backend] bound OpenGL ES context to OpenXR; GPU eye copies "
        "enabled, pose_source=%s\n",
        PoseSource().c_str());
    return Status::Ok();
  } catch (const std::exception &error) {
    TeardownSessionLocked("EGL binding failed");
    if (gles_)
      gles_->Destroy();
    delete gles_;
    gles_ = nullptr;
    // Every later MakeCurrent would retry the same failing bind; stay inert.
    gles_attach_failed_ = true;
    return Status::Error(StatusCode::kUnavailable, error.what());
  }
}

bool OpenXrBackend::InitializeGlesSessionLocked(std::string *error) {
  try {
    Require(gles_ && gles_->IsCurrent(),
            "OpenXR EGL session creation requires the current guest context");
    auto binding =
        XrInfo<XrGraphicsBindingEGLMNDX>(XR_TYPE_GRAPHICS_BINDING_EGL_MNDX);
    binding.display = gles_->display();
    binding.config = gles_->config();
    binding.context = gles_->context();
    binding.getProcAddress =
        reinterpret_cast<PFN_xrEglGetProcAddressMNDX>(gles_->egl_get_proc());
    auto info = XrInfo<XrSessionCreateInfo>(XR_TYPE_SESSION_CREATE_INFO);
    info.next = &binding;
    info.systemId = xr_system_;
    XrSession session = XR_NULL_HANDLE;
    CheckXr(
        static_cast<XrInstance>(xr_instance_),
        xrCreateSession(static_cast<XrInstance>(xr_instance_), &info, &session),
        "xrCreateSession EGL");
    xr_session_ = session;
    return InitializeSessionResourcesLocked(error);
  } catch (const std::exception &exception) {
    *error = exception.what();
    TeardownSessionLocked("EGL session init failure",
                          session_recovery_pending_);
    return false;
  }
}

void OpenXrBackend::DetachGlesContext(void *context) {
  // Lock order: frame_mutex_, then mutex_ (see NoteHostPresent).
  std::lock_guard<std::mutex> frame(frame_mutex_);
  std::lock_guard<std::mutex> lock(mutex_);
  if (!gles_ || gles_->context() != context)
    return;
  TeardownSessionLocked("EGL context destruction");
  gles_->Destroy();
  delete gles_;
  gles_ = nullptr;
}

void *OpenXrBackend::WrapGlesProcAddress(const char *name, void *raw) {
  if (!armed_ || graphics_api_ != VrGraphicsApi::kOpenGles || !gles_)
    return raw;
  return GlesTransport::Wrap(name, raw);
}

void OpenXrBackend::NoteGlesPresent() {
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!armed_ || graphics_api_ != VrGraphicsApi::kOpenGles || !gles_ ||
        !gles_->IsCurrent())
      return;
    for (int i = 0; i < 2; ++i) {
      const auto &eye = gles_->eye(i);
      eyes_[i].valid = eye.framebuffer != 0;
      eyes_[i].frame = eye.frame;
      eyes_[i].owner = eye.owner;
      eyes_[i].width = eye.width;
      eyes_[i].height = eye.height;
    }
    const auto &left = gles_->eye(0);
    const auto &right = gles_->eye(1);
    eyes_bound_ =
        left.framebuffer && right.framebuffer &&
        left.framebuffer != right.framebuffer && left.owner == right.owner &&
        (left.texture != right.texture || left.object != right.object);
  }
  NoteHostPresent(VK_NULL_HANDLE, VK_NULL_HANDLE);
}

bool OpenXrBackend::CopyGlesEyesIntoSwapchains() {
  if (!gles_)
    return false;
  unsigned textures[2] = {};
  for (int i = 0; i < 2; ++i) {
    const auto &slot = eye_swapchains_[i];
    if (!slot.image_acquired || slot.acquired_index >= slot.gl_images.size())
      return false;
    textures[i] = slot.gl_images[slot.acquired_index];
  }
  Require(gles_->Copy(textures, eye_swapchains_[0].width,
                      eye_swapchains_[0].height),
          "Cannot copy GLES eyes into runtime textures; verify EGL and OpenXR "
          "use the same GPU and support image sharing");
  return true;
}

bool OpenXrBackend::InitializeSessionResourcesLocked(std::string *error) {
  try {
    const auto session = static_cast<XrSession>(xr_session_);
    auto space_info = XrInfo<XrReferenceSpaceCreateInfo>(
        XR_TYPE_REFERENCE_SPACE_CREATE_INFO);
    space_info.poseInReferenceSpace.orientation.w = 1;
    space_info.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL;
    XrSpace local_space = XR_NULL_HANDLE;
    CheckXr(static_cast<XrInstance>(xr_instance_),
            xrCreateReferenceSpace(session, &space_info, &local_space),
            "xrCreateReferenceSpace LOCAL");
    xr_local_space_ = local_space;
    space_info.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_VIEW;
    XrSpace view_space = XR_NULL_HANDLE;
    CheckXr(static_cast<XrInstance>(xr_instance_),
            xrCreateReferenceSpace(session, &space_info, &view_space),
            "xrCreateReferenceSpace VIEW");
    xr_view_space_ = view_space;
    space_info.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_STAGE;
    XrSpace stage_space = XR_NULL_HANDLE;
    if (XR_SUCCEEDED(
            xrCreateReferenceSpace(session, &space_info, &stage_space))) {
      xr_stage_space_ = stage_space;
    }

    auto system_properties =
        XrInfo<XrSystemProperties>(XR_TYPE_SYSTEM_PROPERTIES);
    CheckXr(static_cast<XrInstance>(xr_instance_),
            xrGetSystemProperties(static_cast<XrInstance>(xr_instance_),
                                  xr_system_, &system_properties),
            "xrGetSystemProperties");
    Log("  [vr-backend] system '%s' max swapchain %ux%u views=%u\n",
        system_properties.systemName,
        system_properties.graphicsProperties.maxSwapchainImageWidth,
        system_properties.graphicsProperties.maxSwapchainImageHeight,
        system_properties.graphicsProperties.maxLayerCount);

    std::uint32_t blend_count = 0;
    CheckXr(static_cast<XrInstance>(xr_instance_),
            xrEnumerateEnvironmentBlendModes(
                static_cast<XrInstance>(xr_instance_), xr_system_,
                XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, 0, &blend_count,
                nullptr),
            "xrEnumerateEnvironmentBlendModes count");
    Require(blend_count > 0 && blend_count <= 16,
            "the runtime exposes no environment blend modes");
    std::array<XrEnvironmentBlendMode, 16> blends{};
    CheckXr(static_cast<XrInstance>(xr_instance_),
            xrEnumerateEnvironmentBlendModes(
                static_cast<XrInstance>(xr_instance_), xr_system_,
                XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, blend_count,
                &blend_count, blends.data()),
            "xrEnumerateEnvironmentBlendModes");
    xr_blend_mode_ = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
    for (std::uint32_t index = 0; index < blend_count; ++index) {
      if (blends[index] == XR_ENVIRONMENT_BLEND_MODE_OPAQUE) {
        xr_blend_mode_ = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
        break;
      }
      xr_blend_mode_ = static_cast<int>(blends[index]);
    }

    std::uint32_t view_count = 0;
    const XrInstance instance = static_cast<XrInstance>(xr_instance_);
    CheckXr(instance,
            xrEnumerateViewConfigurationViews(
                instance, static_cast<XrSystemId>(xr_system_),
                XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, 0, &view_count,
                nullptr),
            "xrEnumerateViewConfigurationViews count");
    Require(view_count >= 2,
            "OpenXR primary stereo configuration exposes fewer than two views");

    std::vector<XrViewConfigurationView> config_views(view_count);
    for (auto& view : config_views) {
      view = XrInfo<XrViewConfigurationView>(XR_TYPE_VIEW_CONFIGURATION_VIEW);
    }

    CheckXr(instance,
            xrEnumerateViewConfigurationViews(
                instance, static_cast<XrSystemId>(xr_system_),
                XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, view_count,
                &view_count, config_views.data()),
            "xrEnumerateViewConfigurationViews");

    xr_eye_width_[0] = config_views[0].recommendedImageRectWidth;
    xr_eye_height_[0] = config_views[0].recommendedImageRectHeight;
    xr_eye_width_[1] = config_views[1].recommendedImageRectWidth;
    xr_eye_height_[1] = config_views[1].recommendedImageRectHeight;

    Require(xr_eye_width_[0] != 0 && xr_eye_height_[0] != 0 &&
                xr_eye_width_[1] != 0 && xr_eye_height_[1] != 0,
            "OpenXR returned zero recommended stereo eye extent");

    Log("  [vr-backend] OpenXR recommended eye extents L=%ux%u R=%ux%u\n",
        xr_eye_width_[0], xr_eye_height_[0], xr_eye_width_[1],
        xr_eye_height_[1]);

    // Per-axis scale on the runtime's recommendation. The swapchains, the
    // guest eye framebuffers and the submitted image rect all derive from
    // these extents, so Roblox renders at the scaled size end to end.
    double render_scale = EnvDouble("MOCKTAIL_VR_RENDER_SCALE", 1.0);
    if (!std::isfinite(render_scale) || render_scale <= 0.0) {
      render_scale = 1.0;
    }
    render_scale = std::clamp(render_scale, 0.25, 2.0);
    if (render_scale != 1.0) {
      const std::uint32_t max_width =
          config_views[0].maxImageRectWidth != 0
              ? std::min(config_views[0].maxImageRectWidth,
                         config_views[1].maxImageRectWidth)
              : UINT32_MAX;
      const std::uint32_t max_height =
          config_views[0].maxImageRectHeight != 0
              ? std::min(config_views[0].maxImageRectHeight,
                         config_views[1].maxImageRectHeight)
              : UINT32_MAX;
      for (int eye = 0; eye < 2; ++eye) {
        xr_eye_width_[eye] = std::clamp<std::uint32_t>(
            static_cast<std::uint32_t>(
                std::lround(xr_eye_width_[eye] * render_scale)),
            1, max_width);
        xr_eye_height_[eye] = std::clamp<std::uint32_t>(
            static_cast<std::uint32_t>(
                std::lround(xr_eye_height_[eye] * render_scale)),
            1, max_height);
      }
      Log("  [vr-backend] render scale %.2f: eye extents L=%ux%u R=%ux%u\n",
          render_scale, xr_eye_width_[0], xr_eye_height_[0],
          xr_eye_width_[1], xr_eye_height_[1]);
    }

    if (!CreateSwapchains(error)) {
      TeardownSessionLocked("swapchain failure", session_recovery_pending_);
      return false;
    }
    // Attach the action set to this session and create its pose spaces. A
    // failure leaves XR output working without controller input.
    std::lock_guard<std::mutex> controller_lock(controller_mutex_);
    if (actions_created_) {
      const Status attach_status =
          actions_.Attach(xr_instance_, xr_session_, xr_local_space_);
      if (!attach_status.ok()) {
        Log("  [vr-backend] controller actions not attached: %s\n",
            attach_status.message().c_str());
      }
    }
    recording_.store(true, std::memory_order_release);
    return true;
  } catch (const std::exception &exception) {
    *error = exception.what();
    TeardownSessionLocked("session init failure", session_recovery_pending_);
    return false;
  }
}
bool OpenXrBackend::CreateSwapchains(std::string* error) {
  try {
    const auto session = static_cast<XrSession>(xr_session_);
    std::uint32_t format_count = 0;
    CheckXr(static_cast<XrInstance>(xr_instance_),
            xrEnumerateSwapchainFormats(session, 0, &format_count, nullptr),
            "xrEnumerateSwapchainFormats count");
    Require(format_count > 0 && format_count <= 256,
            "the runtime exposes no swapchain formats");
    std::vector<std::int64_t> formats(format_count);
    CheckXr(static_cast<XrInstance>(xr_instance_),
            xrEnumerateSwapchainFormats(session, format_count, &format_count,
                                        formats.data()),
            "xrEnumerateSwapchainFormats");
    // The swapchain format must accept the guest eye content. Prefer the
    // common 8-bit formats; the final choice is cross-checked against the
    // recorded eye images before the first copy (blit converts if needed).
    xr_swapchain_formats_ = formats;
    std::int64_t chosen = 0;
    if (eye_swapchain_format_ != VK_FORMAT_UNDEFINED &&
        std::find(formats.begin(), formats.end(),
                  static_cast<std::int64_t>(eye_swapchain_format_)) !=
            formats.end()) {
      chosen = eye_swapchain_format_;
    }
    const std::vector<std::int64_t> candidates =
        graphics_api_ == VrGraphicsApi::kVulkan
            ? (PreferSrgbSwapchain(runtime_name_)
                   ? std::vector<std::int64_t>{VK_FORMAT_R8G8B8A8_SRGB,
                                               VK_FORMAT_B8G8R8A8_SRGB,
                                               VK_FORMAT_R8G8B8A8_UNORM,
                                               VK_FORMAT_B8G8R8A8_UNORM}
                   : std::vector<std::int64_t>{VK_FORMAT_R8G8B8A8_UNORM,
                                               VK_FORMAT_B8G8R8A8_UNORM,
                                               VK_FORMAT_R8G8B8A8_SRGB,
                                               VK_FORMAT_B8G8R8A8_SRGB})
            : std::vector<std::int64_t>{GL_RGBA8, GL_SRGB8_ALPHA8};
    for (const auto candidate : candidates) {
      if (chosen != 0) break;
      if (std::find(formats.begin(), formats.end(),
                    static_cast<std::int64_t>(candidate)) != formats.end()) {
        chosen = candidate;
        break;
      }
    }
    Require(chosen != VK_FORMAT_UNDEFINED,
            "the runtime exposes no 8-bit RGBA swapchain format");

    const std::uint32_t width =
        std::max(xr_eye_width_[0], xr_eye_width_[1]);
    const std::uint32_t height =
        std::max(xr_eye_height_[0], xr_eye_height_[1]);
    for (int eye = 0; eye < 2; ++eye) {
      auto create_info =
          XrInfo<XrSwapchainCreateInfo>(XR_TYPE_SWAPCHAIN_CREATE_INFO);
      create_info.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT |
                               XR_SWAPCHAIN_USAGE_TRANSFER_DST_BIT;
      if (!EvidenceDirectory().empty())
        create_info.usageFlags |= XR_SWAPCHAIN_USAGE_TRANSFER_SRC_BIT;
      create_info.format = static_cast<std::int64_t>(chosen);
      create_info.sampleCount = 1;
      create_info.width = width;
      create_info.height = height;
      create_info.faceCount = 1;
      create_info.arraySize = 1;
      create_info.mipCount = 1;
      XrSwapchain swapchain = XR_NULL_HANDLE;
      CheckXr(static_cast<XrInstance>(xr_instance_),
              xrCreateSwapchain(session, &create_info, &swapchain),
              "xrCreateSwapchain");
      EyeSwapchain &slot = eye_swapchains_[eye];
      slot.swapchain =
          swapchain; // Own immediately, including enumeration failures.
      std::uint32_t image_count = 0;
      CheckXr(static_cast<XrInstance>(xr_instance_),
              xrEnumerateSwapchainImages(swapchain, 0, &image_count, nullptr),
              "xrEnumerateSwapchainImages count");
      Require(image_count > 0 && image_count <= 16,
              "the runtime returned an empty swapchain");
      if (graphics_api_ == VrGraphicsApi::kVulkan) {
        std::vector<XrSwapchainImageVulkanKHR> images(image_count);
        for (auto &image : images) {
          image.type = XR_TYPE_SWAPCHAIN_IMAGE_VULKAN_KHR;
        }
        CheckXr(
            static_cast<XrInstance>(xr_instance_),
            xrEnumerateSwapchainImages(
                swapchain, image_count, &image_count,
                reinterpret_cast<XrSwapchainImageBaseHeader *>(images.data())),
            "xrEnumerateSwapchainImages");
        slot.images.clear();
        for (const auto &image : images) {
          slot.images.push_back(image.image);
        }
      } else {
        std::vector<XrSwapchainImageOpenGLESKHR> images(image_count);
        for (auto &image : images)
          image.type = XR_TYPE_SWAPCHAIN_IMAGE_OPENGL_ES_KHR;
        CheckXr(
            static_cast<XrInstance>(xr_instance_),
            xrEnumerateSwapchainImages(
                swapchain, image_count, &image_count,
                reinterpret_cast<XrSwapchainImageBaseHeader *>(images.data())),
            "xrEnumerateSwapchainImages GLES");
        slot.gl_images.clear();
        for (const auto &image : images) {
          slot.gl_images.push_back(image.image);
        }
      }
      slot.width = width;
      slot.height = height;
      slot.format = static_cast<VkFormat>(chosen);
      Log("  [vr-backend] eye%d swapchain: %ux%u format=%d images=%u\n", eye,
          width, height, static_cast<int>(chosen), image_count);
    }
    return true;
  } catch (const std::exception& exception) {
    *error = exception.what();
    return false;
  }
}

void OpenXrBackend::MatchSwapchainFormatToEyesLocked() {
  const VkFormat eye = eyes_[0].format;
  if (graphics_api_ != VrGraphicsApi::kVulkan || eye == VK_FORMAT_UNDEFINED ||
      eye == eye_format_checked_) {
    return;
  }
  eye_format_checked_ = eye;
  const VkFormat current = eye_swapchains_[0].format;
  const VkFormat preferred =
      internal::PreferredEyeSwapchainFormat(eye, xr_swapchain_formats_,
                                            PreferSrgbSwapchain(runtime_name_));
  if (preferred == VK_FORMAT_UNDEFINED) {
    if (!FormatIsCopyCompatible(eye, current)) {
      Log("  [vr-backend] runtime offers no swapchain format that keeps guest "
          "eye format %d bytes; colours may be off\n",
          static_cast<int>(eye));
    }
    return;
  }
  if (preferred == current ||
      (FormatIsCopyCompatible(eye, current) &&
       FormatIsCopyCompatible(eye, preferred))) {
    return;  // already a raw copy
  }
  eye_swapchain_format_ = preferred;
  WaitAsyncSubmissionsLocked(VK_NULL_HANDLE);
  DestroySwapchains();
  std::string error;
  Require(CreateSwapchains(&error), error);
  Log("  [vr-backend] eye swapchains recreated in format %d to match guest "
      "eye format %d\n",
      static_cast<int>(preferred), static_cast<int>(eye));
}

void OpenXrBackend::DestroySwapchains() {
  DestroyFxaaTargetsLocked();  // views of these images
  for (EyeSwapchain& slot : eye_swapchains_) {
    slot.images.clear();
    slot.gl_images.clear();
    if (slot.swapchain != nullptr) {
      (void)xrDestroySwapchain(static_cast<XrSwapchain>(slot.swapchain));
      slot.swapchain = nullptr;
    }
    slot.image_acquired = false;
    slot.acquired_index = 0;
  }
}

void OpenXrBackend::TeardownSessionLocked(const char* reason, bool preserve_device) {
  StopPacerLocked();
  if (xr_session_ != nullptr) {
    const auto session = static_cast<XrSession>(xr_session_);
    if (frame_open_) {
      auto end = XrInfo<XrFrameEndInfo>(XR_TYPE_FRAME_END_INFO);
      end.displayTime = frame_display_time_;
      end.environmentBlendMode = static_cast<XrEnvironmentBlendMode>(xr_blend_mode_);
      (void)xrEndFrame(session, &end);
      frame_open_ = false;
    }
    // Destruction also ends a running session; xrEndSession is legal only in
    // STOPPING (handled by PollSessionEvents).
    if (vk_ && vk_device_) {
      (void)IdleHostDevice(vk_->DeviceWaitIdle, vk_device_);
      // Mirror staging lives on this device; free it before the device goes.
      mirror_.DestroyStaging(MirrorProcs());
    }
    mirror_.Close();
    DestroyVirtualKeyboardResources();
    DestroyCopyResources();
    DestroySwapchains();
    DestroyRetiredSemaphoresLocked();
    // Action pose spaces belong to this session; detach before the session and
    // its spaces go away so a recreated session attaches cleanly.
    {
      std::lock_guard<std::mutex> lock(controller_mutex_);
      actions_.Detach();
    }
    if (xr_stage_space_ != nullptr) {
      (void)xrDestroySpace(static_cast<XrSpace>(xr_stage_space_));
      xr_stage_space_ = nullptr;
    }
    if (xr_view_space_ != nullptr) {
      (void)xrDestroySpace(static_cast<XrSpace>(xr_view_space_));
      xr_view_space_ = nullptr;
    }
    if (xr_local_space_ != nullptr) {
      (void)xrDestroySpace(static_cast<XrSpace>(xr_local_space_));
      xr_local_space_ = nullptr;
    }
    (void)xrDestroySession(session);
    xr_session_ = nullptr;
    Log("  [vr-backend] XR session torn down (%s)\n", reason);
  }
  session_running_.store(false, std::memory_order_relaxed);
  recording_.store(false, std::memory_order_release);
  eyes_bound_.store(false, std::memory_order_release);
  frame_open_ = false;
  // The unpaced pose locate reads these before the session's first frame.
  frame_should_render_ = false;
  frame_display_time_ = 0;
  frame_period_ = 0;
  frame_views_valid_ = false;
  visibility_lost_ = false;
  projection_rejection_logged_ = false;
  eyes_[0] = {};
  eyes_[1] = {};
  if (gles_)
    gles_->ResetEyes();
  applied_poses_.clear();
  published_pose_.valid = false;
  if (preserve_device) {
    // Resource callbacks must continue tracking destruction/recreation while
    // disconnected. Keep provenance, never resurrect a destroyed guest image.
    recording_.store(true, std::memory_order_release);
    session_recovery_pending_ = true;
    return;
  }
  session_recovery_pending_ = false;
  next_session_retry_ns_ = 0;
  images_.clear();
  if (copy_pool_ != VK_NULL_HANDLE && vk_ && vk_device_) {
    // Mirror blits can outlive the session while it recovers.
    (void)IdleHostDevice(vk_->DeviceWaitIdle, vk_device_);
    DestroyCopyResources();
  }
  for (const auto &entry : desktop_swapchains_)
    for (const VkSemaphore semaphore : entry.second.ready)
      if (semaphore != VK_NULL_HANDLE)
        retired_semaphores_.push_back(semaphore);
  DestroyRetiredSemaphoresLocked();
  desktop_swapchains_.clear();
  blit_features_.clear();
  image_views_.clear();
  framebuffer_views_.clear();
  framebuffer_render_pass_.clear();
  render_pass_final_layouts_.clear();
  vk_device_ = VK_NULL_HANDLE;
  vk_physical_device_ = VK_NULL_HANDLE;
  queue_families_.clear();
  vk_graphics_queue_ = VK_NULL_HANDLE;
  device_queue_families_.clear();
  command_pool_families_.clear();
  command_records_.clear();
  eye_render_queues_.clear();
  eye_render_frames_.clear();
  delete vk_;
  vk_ = nullptr;
}

void OpenXrBackend::NoteInstanceDestroyed(VkInstance instance) {
  // Lock order: frame_mutex_, then mutex_ (see NoteHostPresent).
  std::lock_guard<std::mutex> frame(frame_mutex_);
  std::lock_guard<std::mutex> lock(mutex_);
  if (instance == vk_instance_) {
    TeardownSessionLocked("guest VkInstance destroyed");
    DestroyXrInstanceLocked();
    vk_instance_ = VK_NULL_HANDLE;
  }
}

void OpenXrBackend::NoteDeviceDestroyed(VkDevice device) {
  // Lock order: frame_mutex_, then mutex_ (see NoteHostPresent).
  std::lock_guard<std::mutex> frame(frame_mutex_);
  std::lock_guard<std::mutex> lock(mutex_);
  if (device != VK_NULL_HANDLE && device == vk_device_) {
    // Tear down while the device is still valid; the adapter notifies before
    // the host destroy call.
    TeardownSessionLocked("guest VkDevice destroyed");
  }
}

void OpenXrBackend::NoteQueue(VkDevice device, VkQueue queue,
                              std::uint32_t family, std::uint32_t index) {
  static_cast<void>(index);
  std::lock_guard<std::mutex> lock(mutex_);
  if (device == vk_device_ && queue != VK_NULL_HANDLE) {
    queue_families_[queue] = family;
  }
}

std::vector<std::uint32_t>
OpenXrBackend::DesktopQueueFamilies(VkDevice device) const {
  std::lock_guard<std::mutex> lock(mutex_);
  return device == vk_device_ ? device_queue_families_
                              : std::vector<std::uint32_t>{};
}

void OpenXrBackend::RecordCommandPool(VkDevice device, VkCommandPool pool,
                                      std::uint32_t family) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (device == vk_device_)
    command_pool_families_[pool] = family;
}

void OpenXrBackend::RecordCommandBuffers(VkDevice device, VkCommandPool pool,
                                         std::uint32_t count,
                                         const VkCommandBuffer *buffers) {
  std::lock_guard<std::mutex> lock(mutex_);
  const auto found = command_pool_families_.find(pool);
  if (device != vk_device_ || found == command_pool_families_.end() || !buffers)
    return;
  for (std::uint32_t i = 0; i < count; ++i)
    command_records_[buffers[i]] = {pool, found->second, {}};
}

void OpenXrBackend::ForgetCommandBuffers(std::uint32_t count,
                                         const VkCommandBuffer *buffers) {
  if (buffers)
    for (std::uint32_t i = 0; i < count; ++i)
      ResetCommandBuffer(buffers[i]);
  std::lock_guard<std::mutex> lock(mutex_);
  if (buffers)
    for (std::uint32_t i = 0; i < count; ++i)
      command_records_.erase(buffers[i]);
}

void OpenXrBackend::ForgetCommandPool(VkCommandPool pool) {
  ResetCommandPool(pool);
  std::lock_guard<std::mutex> lock(mutex_);
  command_pool_families_.erase(pool);
  for (auto it = command_records_.begin(); it != command_records_.end();) {
    if (it->second.pool == pool)
      it = command_records_.erase(it);
    else
      ++it;
  }
}

void OpenXrBackend::ResetCommandBuffer(VkCommandBuffer buffer) {
  std::lock_guard<std::mutex> lock(mutex_);
  const auto found = command_records_.find(buffer);
  if (found != command_records_.end()) {
    for (const auto &image : found->second.eye_images) {
      const auto frame = eye_render_frames_.find(image.first);
      if (frame != eye_render_frames_.end() && frame->second == image.second) {
        eye_render_frames_.erase(frame);
        eye_render_queues_.erase(image.first);
      }
    }
    found->second.eye_images.clear();
  }
}

void OpenXrBackend::ResetCommandPool(VkCommandPool pool) {
  std::lock_guard<std::mutex> lock(mutex_);
  for (auto &entry : command_records_) {
    if (entry.second.pool != pool)
      continue;
    for (const auto &image : entry.second.eye_images) {
      const auto frame = eye_render_frames_.find(image.first);
      if (frame != eye_render_frames_.end() && frame->second == image.second) {
        eye_render_frames_.erase(frame);
        eye_render_queues_.erase(image.first);
      }
    }
    entry.second.eye_images.clear();
  }
}

void OpenXrBackend::NoteCommandBuffersSubmitted(
    VkQueue queue, std::uint32_t count, const VkCommandBuffer *buffers) {
  std::lock_guard<std::mutex> lock(mutex_);
  const auto family = queue_families_.find(queue);
  if (family == queue_families_.end() || !buffers)
    return;
  for (std::uint32_t i = 0; i < count; ++i) {
    const auto command = command_records_.find(buffers[i]);
    if (command == command_records_.end() ||
        command->second.family != family->second)
      continue;
    for (const auto &image : command->second.eye_images) {
      eye_render_queues_[image.first] = queue;
      eye_render_frames_[image.first] = image.second;
    }
  }
}

VkImageLayout OpenXrBackend::NormalizeDesktopBarrier(VkCommandBuffer command,
                                                     VkImage image,
                                                     std::uint32_t *source,
                                                     std::uint32_t *destination,
                                                     VkImageLayout *old_layout,
                                                     VkImageLayout new_layout) {
  std::lock_guard<std::mutex> lock(mutex_);
  const auto found = command_records_.find(command);
  if (found == command_records_.end() || *source == *destination ||
      *source >= VK_QUEUE_FAMILY_FOREIGN_EXT ||
      *destination >= VK_QUEUE_FAMILY_FOREIGN_EXT)
    return new_layout;
  for (const auto &entry : desktop_swapchains_) {
    const auto &swapchain = entry.second;
    if (!swapchain.converted_to_concurrent ||
        std::find(swapchain.images.begin(), swapchain.images.end(), image) ==
            swapchain.images.end())
      continue;
    // Concurrent sharing: graphics->present transitions on release;
    // PRESENT/UNDEFINED->graphics transitions on acquire.
    if (found->second.family == *destination &&
        *old_layout != VK_IMAGE_LAYOUT_PRESENT_SRC_KHR &&
        *old_layout != VK_IMAGE_LAYOUT_UNDEFINED)
      *old_layout = new_layout;
    // Keep PRESENT until graphics acquire, even with an explicit release.
    if (found->second.family == *source &&
        *old_layout == VK_IMAGE_LAYOUT_PRESENT_SRC_KHR)
      new_layout = *old_layout;
    *source = *destination = VK_QUEUE_FAMILY_IGNORED;
    return new_layout;
  }
  return new_layout;
}

void OpenXrBackend::RecordImage(VkDevice device, VkImage image,
                                const VkImageCreateInfo* info) {
  if (!recording_.load(std::memory_order_acquire) || info == nullptr) {
    return;
  }
  void* owner = mocktail_vr_initializing_object();
  if (owner == nullptr) {
    return;
  }
  std::lock_guard<std::mutex> lock(mutex_);
  ImageRecord record{};
  record.image = image;
  record.device = device;
  record.width = info->extent.width;
  record.height = info->extent.height;
  record.format = info->format;
  record.usage = info->usage;
  record.samples = info->samples;
  record.owner = owner;
  record.order = ++image_order_;
  images_[image] = record;
}

void OpenXrBackend::RecordImageView(VkImageView view, VkImage image) {
  if (!recording_.load(std::memory_order_acquire)) {
    return;
  }
  std::lock_guard<std::mutex> lock(mutex_);
  image_views_[view] = image;
}

void OpenXrBackend::RecordFramebuffer(VkFramebuffer framebuffer,
                                      const VkFramebufferCreateInfo* info) {
  if (!recording_.load(std::memory_order_acquire) || info == nullptr) {
    return;
  }
  std::lock_guard<std::mutex> lock(mutex_);
  std::vector<VkImageView> views;
  views.reserve(info->attachmentCount);
  for (std::uint32_t index = 0; index < info->attachmentCount; ++index) {
    views.push_back(info->pAttachments[index]);
  }
  framebuffer_views_[framebuffer] = std::move(views);
  framebuffer_render_pass_[framebuffer] = info->renderPass;
}

void OpenXrBackend::RecordRenderPass(VkRenderPass render_pass,
                                     const VkRenderPassCreateInfo* info) {
  if (!recording_.load(std::memory_order_acquire) || info == nullptr) {
    return;
  }
  std::lock_guard<std::mutex> lock(mutex_);
  std::vector<VkImageLayout> layouts;
  layouts.reserve(info->attachmentCount);
  for (std::uint32_t index = 0; index < info->attachmentCount; ++index) {
    layouts.push_back(info->pAttachments[index].finalLayout);
  }
  render_pass_final_layouts_[render_pass] = std::move(layouts);
}

void OpenXrBackend::NoteDestroyImage(VkImage image) {
  if (!recording_.load(std::memory_order_acquire)) {
    return;
  }
  std::lock_guard<std::mutex> lock(mutex_);
  // A frame copy or mirror blit may still read it on the GPU.
  WaitAsyncSubmissionsLocked(image);
  ForgetFxaaSourceLocked(image);
  images_.erase(image);
  eye_render_queues_.erase(image);
  eye_render_frames_.erase(image);
  for (auto &command : command_records_) {
    auto &recorded = command.second.eye_images;
    recorded.erase(std::remove_if(recorded.begin(), recorded.end(),
                                  [image](const auto &value) {
                                    return value.first == image;
                                  }),
                   recorded.end());
  }
  for (int index = 0; index < 2; ++index) {
    if (eyes_[index].valid && eyes_[index].image == image) {
      Log("  [vr-backend] eye%d image destroyed; eye binding reset\n", index);
      eyes_[index] = {};
      eyes_bound_.store(false, std::memory_order_release);
    }
  }
}

void OpenXrBackend::NoteDestroyImageView(VkImageView view) {
  if (!recording_.load(std::memory_order_acquire)) {
    return;
  }
  std::lock_guard<std::mutex> lock(mutex_);
  image_views_.erase(view);
}

void OpenXrBackend::NoteDestroyFramebuffer(VkFramebuffer framebuffer) {
  if (!recording_.load(std::memory_order_acquire)) {
    return;
  }
  std::lock_guard<std::mutex> lock(mutex_);
  framebuffer_views_.erase(framebuffer);
  framebuffer_render_pass_.erase(framebuffer);
  for (int index = 0; index < 2; ++index) {
    if (eyes_[index].valid && eyes_[index].framebuffer == framebuffer) {
      Log("  [vr-backend] eye%d framebuffer destroyed; eye binding reset\n",
          index);
      eyes_[index] = {};
      eyes_bound_.store(false, std::memory_order_release);
    }
  }
}

void OpenXrBackend::NoteRenderPassBegin(VkCommandBuffer command_buffer,
                                        const VkRenderPassBeginInfo* info) {
  static_cast<void>(command_buffer);
  if (!recording_.load(std::memory_order_acquire) || info == nullptr) {
    return;
  }
  // Thread-local eye request: most render passes are not eye passes and
  // return here without contending for the backend lock.
  void* owner = nullptr;
  void* guest_framebuffer = nullptr;
  int eye_index = -1;
  if (!mocktail_vr_current_eye(&owner, &eye_index, &guest_framebuffer) ||
      eye_index < 0 || eye_index > 1) {
    return;
  }
  std::lock_guard<std::mutex> lock(mutex_);
  const auto attachments = framebuffer_views_.find(info->framebuffer);
  if (attachments == framebuffer_views_.end()) {
    return;
  }
  const ImageRecord* target = nullptr;
  bool ambiguous = false;
  std::size_t target_attachment = 0;
  for (std::size_t index = 0; index < attachments->second.size(); ++index) {
    const auto source = image_views_.find(attachments->second[index]);
    if (source == image_views_.end()) {
      continue;
    }
    const auto image = images_.find(source->second);
    if (image == images_.end() || image->second.owner != owner || image->second.device != vk_device_ ||
        !IsColorFormat(image->second.format) ||
        image->second.samples != VK_SAMPLE_COUNT_1_BIT ||
        (image->second.usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) == 0 ||
        (image->second.usage & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) == 0) {
      continue;
    }
    if (target != nullptr) {
      ambiguous = true;
    }
    target = &image->second;
    target_attachment = index;
  }
  if (target == nullptr || ambiguous) {
    return;
  }
  const auto layouts = render_pass_final_layouts_.find(info->renderPass);
  if (layouts == render_pass_final_layouts_.end() ||
      target_attachment >= layouts->second.size() ||
      layouts->second[target_attachment] == VK_IMAGE_LAYOUT_UNDEFINED) return;
  EyeBinding& binding = eyes_[eye_index];
  if ((eyes_[0].valid && eyes_[0].owner != owner) ||
      (eyes_[1].valid && eyes_[1].owner != owner)) {
    // A new DebugDeviceVR generation replaced the old one; drop both eyes and
    // rebind from the live provenance.
    eyes_[0] = {};
    eyes_[1] = {};
    eyes_bound_.store(false, std::memory_order_release);
  }
  const bool changed = !binding.valid || binding.image != target->image ||
                       binding.framebuffer != info->framebuffer;
  binding.valid = true;
  binding.frame = published_pose_.frame;
  binding.image = target->image;
  binding.framebuffer = info->framebuffer;
  binding.owner = owner;
  binding.width = target->width;
  binding.height = target->height;
  binding.format = target->format;
  binding.final_layout = layouts->second[target_attachment];
  const auto command = command_records_.find(command_buffer);
  if (command != command_records_.end()) {
    const auto recorded = std::make_pair(target->image, binding.frame);
    if (std::find(command->second.eye_images.begin(),
                  command->second.eye_images.end(),
                  recorded) == command->second.eye_images.end())
      command->second.eye_images.push_back(recorded);
  }
  if (changed)
    Log("  [vr-backend][evidence] eye-bound eye=%d owner=%p guest_fb=%p "
        "vk_fb=%p vk_image=%p extent=%ux%u format=%d final_layout=%d "
        "provenance=guest_initializer_and_eye_getter\n",
        eye_index, owner, guest_framebuffer,
        static_cast<void *>(info->framebuffer),
        static_cast<void *>(target->image), target->width, target->height,
        static_cast<int>(target->format),
        static_cast<int>(binding.final_layout));
  // Evidence layer also observes this request; do not consume it here.
  if (eyes_[0].valid && eyes_[1].valid &&
      eyes_[0].image != eyes_[1].image && eyes_[0].owner == eyes_[1].owner &&
      eyes_[0].width > 0 && eyes_[1].width > 0 &&
      eyes_[0].width == eyes_[1].width &&
      eyes_[0].height == eyes_[1].height) {
    eyes_bound_.store(true, std::memory_order_release);
    if (changed) Log("  [vr-backend] both eyes bound and verified distinct\n");
  }
}

void OpenXrBackend::NotePoseApplied(void* owner, std::uint64_t frame) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (published_pose_.valid && published_pose_.frame == frame)
    applied_poses_[owner] = frame;
}

ScriptedPoseSample OpenXrBackend::ComputeScriptedPose(
    std::uint64_t frame) const {
  // Deterministic head motion: position translates along X and Z, yaw and
  // pitch rotate independently. Periods/amplitudes are env-configurable so
  // acceptance runs can verify each axis separately.
  const double period_position =
      static_cast<double>(std::max<std::uint64_t>(1, EnvUnsigned("MOCKTAIL_VR_POSE_PERIOD_POSITION", 240)));
  const double period_rotation =
      static_cast<double>(std::max<std::uint64_t>(1, EnvUnsigned("MOCKTAIL_VR_POSE_PERIOD_ROTATION", 360)));
  const double amplitude_position =
      EnvDouble("MOCKTAIL_VR_POSE_AMPLITUDE_POSITION", 0.25);
  const double amplitude_yaw =
      EnvDouble("MOCKTAIL_VR_POSE_AMPLITUDE_YAW", 0.5);   // ~28.6 degrees
  const double amplitude_pitch =
      EnvDouble("MOCKTAIL_VR_POSE_AMPLITUDE_PITCH", 0.17);  // ~10 degrees
  const double phase_position =
      2.0 * M_PI * static_cast<double>(frame % static_cast<std::uint64_t>(period_position)) /
      period_position;
  const double phase_rotation =
      2.0 * M_PI * static_cast<double>(frame % static_cast<std::uint64_t>(period_rotation)) /
      period_rotation;
  ScriptedPoseSample sample;
  sample.position[0] =
      static_cast<float>(amplitude_position * std::sin(phase_position));
  sample.position[1] = 0.f;
  sample.position[2] =
      static_cast<float>(-0.3 * amplitude_position * std::cos(phase_position));
  const float yaw = static_cast<float>(amplitude_yaw * std::sin(phase_rotation));
  const float pitch =
      static_cast<float>(amplitude_pitch * std::sin(2.0 * phase_rotation));
  const Quat orientation = QuatFromYawPitch(yaw, pitch);
  sample.orientation[0] = orientation.x;
  sample.orientation[1] = orientation.y;
  sample.orientation[2] = orientation.z;
  sample.orientation[3] = orientation.w;
  sample.frame = frame;
  sample.valid = true;
  return sample;
}

ScriptedPoseSample OpenXrBackend::PublishedHeadPose() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return published_pose_;
}

bool OpenXrBackend::RecommendedEyeExtent(std::uint32_t* width,
                                         std::uint32_t* height) const {
  if (width == nullptr || height == nullptr) {
    return false;
  }
  std::lock_guard<std::mutex> lock(mutex_);
  if (xr_instance_ == nullptr || xr_system_ == 0 ||
      xr_eye_width_[0] == 0 || xr_eye_height_[0] == 0 ||
      xr_eye_width_[1] == 0 || xr_eye_height_[1] == 0) {
    return false;
  }
  *width = std::max(xr_eye_width_[0], xr_eye_width_[1]);
  *height = std::max(xr_eye_height_[0], xr_eye_height_[1]);
  return true;
}

bool OpenXrBackend::TakeControllerDelivery(ControllerDelivery* out) {
  if (out == nullptr) {
    return false;
  }
  // controller_mutex_ (never mutex_): the frame cycle holds mutex_ across
  // xrWaitFrame runtime pacing, and this drain runs on the window thread.
  std::lock_guard<std::mutex> lock(controller_mutex_);
  return actions_.TakeDelivery(out);
}

ControllerSnapshot OpenXrBackend::ControllerSnapshotForFrame() const {
  std::lock_guard<std::mutex> lock(controller_mutex_);
  return actions_.snapshot();
}

void OpenXrBackend::RequestControllerHaptics(int hand, float amplitude,
                                             std::uint64_t duration_ns,
                                             float frequency_hz) {
  std::lock_guard<std::mutex> lock(controller_mutex_);
  if (actions_created_) {
    actions_.RequestHaptics(hand, amplitude, duration_ns, frequency_hz);
  }
}

void OpenXrBackend::StopControllerHaptics(int hand) {
  std::lock_guard<std::mutex> lock(controller_mutex_);
  if (actions_created_) {
    actions_.StopHaptics(hand);
  }
}

void OpenXrBackend::PollSessionEvents() {
  if (xr_instance_ == nullptr) {
    return;
  }
  const auto instance = static_cast<XrInstance>(xr_instance_);
  while (true) {
    auto event = XrInfo<XrEventDataBuffer>(XR_TYPE_EVENT_DATA_BUFFER);
    const XrResult result = xrPollEvent(instance, &event);
    if (result == XR_EVENT_UNAVAILABLE) {
      break;
    }
    if (XR_FAILED(result)) {
      Log("  [vr-backend] xrPollEvent failed: %s\n",
          XrResultText(instance, result).c_str());
      break;
    }
    if (event.type == XR_TYPE_EVENT_DATA_INSTANCE_LOSS_PENDING) {
      Log("  [vr-backend] OpenXR instance loss pending; recreating it once "
          "the runtime is back\n");
      xr_instance_stale_ = true;
      TeardownSessionLocked("instance loss pending", true);
      return;
    }
    if (event.type == XR_TYPE_EVENT_DATA_REFERENCE_SPACE_CHANGE_PENDING) {
      const auto& change =
          reinterpret_cast<const XrEventDataReferenceSpaceChangePending&>(event);
      const bool affects_us =
          change.session == static_cast<XrSession>(xr_session_) &&
          (change.referenceSpaceType == XR_REFERENCE_SPACE_TYPE_LOCAL ||
           change.referenceSpaceType == XR_REFERENCE_SPACE_TYPE_VIEW ||
           change.referenceSpaceType == XR_REFERENCE_SPACE_TYPE_STAGE);
      // poseInPreviousSpace is undefined when poseValid is false. No
      // application origin offset is applied: xrLocate* uses the requested
      // display time.
      Log("  [vr-backend] reference space change pending: type=%d time=%lld "
          "poseValid=%d\n",
          static_cast<int>(change.referenceSpaceType),
          static_cast<long long>(change.changeTime), change.poseValid);
      if (affects_us) HandleReferenceSpaceChange(change.changeTime);
      perf::ProcessCollector().Count(perf::Counter::kReferenceSpaceChanges);
      continue;
    }
    if (event.type == XR_TYPE_EVENT_DATA_INTERACTION_PROFILE_CHANGED) {
      { std::lock_guard<std::mutex> lock(controller_mutex_); actions_.NoteProfileChanged(); }
      Log("  [vr-backend] controller interaction profile changed\n");
      continue;
    }
    if (event.type != XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED) {
      continue;
    }
    const auto& changed =
        reinterpret_cast<const XrEventDataSessionStateChanged&>(event);
    if (changed.session != static_cast<XrSession>(xr_session_)) {
      continue;
    }
    HandleSessionState(static_cast<int>(changed.state));
    if (xr_session_ == nullptr) return;
  }
}

void OpenXrBackend::HandleSessionState(int state) {
  if (state != XR_SESSION_STATE_FOCUSED) {
    std::lock_guard<std::mutex> lock(controller_mutex_);
    actions_.ResetInput();
    published_pose_.hands[0] = {};
    published_pose_.hands[1] = {};
    published_pose_.controllers_connected = false;
    std::fill(std::begin(published_pose_.controller_channels), std::end(published_pose_.controller_channels), 0.f);
  }
  switch (static_cast<XrSessionState>(state)) {
  case XR_SESSION_STATE_READY: {
    auto begin = XrInfo<XrSessionBeginInfo>(XR_TYPE_SESSION_BEGIN_INFO);
    begin.primaryViewConfigurationType =
        XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
    const XrResult begin_result =
        xrBeginSession(static_cast<XrSession>(xr_session_), &begin);
    if (XR_SUCCEEDED(begin_result)) {
      session_running_.store(true, std::memory_order_release);
      visibility_lost_ = false;
      Log("  [vr-backend] XR session READY; projection submission "
          "starts on the next frame\n");
    } else {
      Log("  [vr-backend] xrBeginSession failed: %s\n",
          XrResultText(static_cast<XrInstance>(xr_instance_), begin_result)
              .c_str());
    }
    break;
  }
  case XR_SESSION_STATE_STOPPING: {
    StopPacerLocked();
    if (frame_open_) {
      auto end = XrInfo<XrFrameEndInfo>(XR_TYPE_FRAME_END_INFO);
      end.displayTime = frame_display_time_;
      end.environmentBlendMode =
          static_cast<XrEnvironmentBlendMode>(xr_blend_mode_);
      (void)xrEndFrame(static_cast<XrSession>(xr_session_), &end);
      frame_open_ = false;
    }
    frame_should_render_ = false;
    frame_display_time_ = 0;
    frame_period_ = 0;
    if (session_running_.load(std::memory_order_relaxed)) {
      (void)xrEndSession(static_cast<XrSession>(xr_session_));
    }
    session_running_.store(false, std::memory_order_release);
    Log("  [vr-backend] XR session STOPPING; submission paused\n");
    break;
  }
  case XR_SESSION_STATE_FOCUSED:
    Log("  [vr-backend] XR session FOCUSED\n");
    if (visibility_lost_) {
      // Returning from IDLE to a visible state: the frames rendered while
      // idle are stale, so the first frame after regain is invalidated.
      InvalidateInFlightPose("visibility regained (FOCUSED)");
    }
    visibility_lost_ = false;
    perf::ProcessCollector().Count(perf::Counter::kVisibilityGained);
    break;
  case XR_SESSION_STATE_VISIBLE:
    Log("  [vr-backend] XR session VISIBLE (compositor shows our layers "
        "without input focus)\n");
    if (visibility_lost_) {
      InvalidateInFlightPose("visibility regained (VISIBLE)");
    }
    visibility_lost_ = false;
    perf::ProcessCollector().Count(perf::Counter::kVisibilityGained);
    break;
  case XR_SESSION_STATE_SYNCHRONIZED:
  case XR_SESSION_STATE_IDLE:
    Log("  [vr-backend] XR session not visible (IDLE/SYNCHRONIZED; runtime may "
        "throttle frames)\n");
    visibility_lost_ = true;
    InvalidateInFlightPose("session not visible");
    perf::ProcessCollector().Count(perf::Counter::kVisibilityLost);
    break;
  case XR_SESSION_STATE_EXITING:
    Log("  [vr-backend] XR session EXITING\n");
    session_running_.store(false, std::memory_order_release);
    TeardownSessionLocked("session exiting");
    return;
  case XR_SESSION_STATE_LOSS_PENDING:
    Log("  [vr-backend] XR session LOSS_PENDING\n");
    session_running_.store(false, std::memory_order_release);
    TeardownSessionLocked("session loss pending", true);
    return;
  default:
    break;
  }
}

void OpenXrBackend::InvalidateInFlightPose(const char* reason) {
  // Mark the published pose invalid and clear the per-owner application record
  // so the frame cycle's can_submit gate fails. The rendered images of the
  // in-flight frame stay untouched (the guest owns them); xrEndFrame simply
  // submits no projection layer for this frame rather than retagging a stale
  // image with a pose describing a different origin.
  if (frame_open_ || published_pose_.valid) {
    Log("  [vr-backend] in-flight frame invalidated (%s); skipping its "
        "projection submission\n",
        reason);
  }
  published_pose_.valid = false;
  frame_views_valid_ = false;
  applied_poses_.clear();
  perf::ProcessCollector().Count(perf::Counter::kFramesInvalidated);
}

void OpenXrBackend::HandleReferenceSpaceChange(std::int64_t change_time) {
  // A future event does NOT invalidate an earlier predicted frame. Runtime
  // locates automatically use the new origin for times >= changeTime. Drop
  // only a frame already located when a late notification affects its time.
  // Unpaced frames close within the present, so check the located views.
  if (frame_views_valid_ &&
      static_cast<std::int64_t>(views_display_time_) >= change_time) {
    InvalidateInFlightPose("late reference-space change affects rendered frame");
  }
}

bool OpenXrBackend::RuntimeUsesGuestGpuLocked() {
  // A runtime that cannot answer for this VkInstance is not proof of a
  // mismatch; xrCreateSession then decides.
  if (vk_instance_ == VK_NULL_HANDLE) return true;
  PFN_xrVoidFunction function = nullptr;
  if (XR_FAILED(xrGetInstanceProcAddr(static_cast<XrInstance>(xr_instance_),
                                      "xrGetVulkanGraphicsDevice2KHR",
                                      &function)) ||
      function == nullptr)
    return true;
  auto info = XrInfo<XrVulkanGraphicsDeviceGetInfoKHR>(
      XR_TYPE_VULKAN_GRAPHICS_DEVICE_GET_INFO_KHR);
  info.systemId = xr_system_;
  info.vulkanInstance = vk_instance_;
  VkPhysicalDevice runtime_device = VK_NULL_HANDLE;
  if (XR_FAILED(reinterpret_cast<PFN_xrGetVulkanGraphicsDevice2KHR>(function)(
          static_cast<XrInstance>(xr_instance_), &info, &runtime_device)))
    return true;
  return runtime_device == vk_physical_device_;
}

bool OpenXrBackend::RecoverSessionLocked(std::uint64_t now_ns) {
  if (!session_recovery_pending_ ||
      (graphics_api_ == VrGraphicsApi::kVulkan
           ? (vk_device_ == VK_NULL_HANDLE || vk_ == nullptr)
           : gles_ == nullptr) ||
      now_ns < next_session_retry_ns_)
    return false;
  // Back off 1, 2, 4 then 8 s so a runtime that stays down costs nothing.
  const std::uint32_t shift = std::min<std::uint32_t>(session_recovery_failures_, 3);
  next_session_retry_ns_ = now_ns + (1'000'000'000ULL << shift);
  std::string error;
  // A restarted runtime (SteamVR, WiVRn) invalidates the old XrInstance; a
  // session can never be created on it again. Recreate the instance when the
  // runtime said so, or when recovery keeps failing on the current one.
  if (xr_instance_stale_ || session_recovery_failures_ >= 3 ||
      xr_instance_ == nullptr) {
    DestroyXrInstanceLocked();
    if (!EnsureXrInstanceLocked(&error)) {
      ++session_recovery_failures_;
      Log("  [vr-backend] waiting for the OpenXR runtime: %s\n",
          error.c_str());
      return false;
    }
    xr_instance_stale_ = false;
    Log("  [vr-backend] OpenXR instance recreated for session recovery\n");
    if (graphics_api_ == VrGraphicsApi::kVulkan &&
        !RuntimeUsesGuestGpuLocked()) {
      // The guest device cannot move to another GPU, so no later retry can
      // succeed: stop recovering and keep playing without headset output.
      session_recovery_pending_ = false;
      Log("  [vr-backend] XR OUTPUT UNAVAILABLE: the restarted OpenXR runtime "
          "uses a different GPU than Roblox. Restart Nightcap to use VR.\n");
      return false;
    }
  }
  // nullptr means reuse the verified queue family of this existing VkDevice.
  if (!(graphics_api_ == VrGraphicsApi::kVulkan
            ? InitializeSessionLocked(vk_physical_device_, vk_device_, nullptr,
                                      &error)
            : InitializeGlesSessionLocked(&error))) {
    ++session_recovery_failures_;
    Log("  [vr-backend] waiting to restore XR session: %s\n", error.c_str());
    return false;
  }
  session_recovery_pending_ = false;
  session_recovery_failures_ = 0;
  Log("  [vr-backend] XR session recreated on the existing guest device; "
      "awaiting READY\n");
  return true;
}

VkFormat internal::PreferredEyeSwapchainFormat(
    VkFormat eye, const std::vector<std::int64_t>& available,
    bool prefer_srgb) {
  const auto offered = [&](VkFormat format) {
    return format != VK_FORMAT_UNDEFINED &&
           std::find(available.begin(), available.end(),
                     static_cast<std::int64_t>(format)) != available.end();
  };
  if (prefer_srgb && eye == LinearTwin(eye) && offered(SrgbSibling(eye)))
    return SrgbSibling(eye);
  for (const VkFormat candidate :
       {eye, SrgbSibling(eye), OtherChannelOrder(eye)}) {
    if (offered(candidate)) return candidate;
  }
  return VK_FORMAT_UNDEFINED;
}

VkResult internal::WaitForPresentDependencies(VkDevice device, VkQueue queue,
                                              const VkPresentInfoKHR &present,
                                              VkFence fence,
                                              PFN_vkResetFences reset,
                                              PFN_vkQueueSubmit submit,
                                              PFN_vkWaitForFences wait) {
  if (present.waitSemaphoreCount == 0)
    return VK_SUCCESS;
  if (!present.pWaitSemaphores)
    return VK_ERROR_INITIALIZATION_FAILED;
  std::vector<VkPipelineStageFlags> stages(present.waitSemaphoreCount,
                                           VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);
  VkSubmitInfo info{};
  info.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
  info.waitSemaphoreCount = present.waitSemaphoreCount;
  info.pWaitSemaphores = present.pWaitSemaphores;
  info.pWaitDstStageMask = stages.data();
  // Before the submit succeeds nothing is consumed (a failed vkQueueSubmit
  // leaves its semaphores unaffected), so the guest's own present can still
  // wait on them: VK_NOT_READY. Device loss stays an error either way.
  VkResult result = reset(device, 1, &fence);
  if (result != VK_SUCCESS)
    return result == VK_ERROR_DEVICE_LOST ? result : VK_NOT_READY;
  result = SubmitHostQueue(submit, device, queue, 1, &info, fence);
  if (result != VK_SUCCESS)
    return result == VK_ERROR_DEVICE_LOST ? result : VK_NOT_READY;
  // The completed fence permits presentation without repeating these waits.
  result = wait(device, 1, &fence, VK_TRUE, UINT64_MAX);
  // A consumed binary semaphore cannot be retried after a timeout.
  return result == VK_SUCCESS || result < 0 ? result : VK_ERROR_DEVICE_LOST;
}

VkResult internal::ChainPresentDependencies(VkDevice device, VkQueue queue,
                                            const VkPresentInfoKHR &present,
                                            VkSemaphore signal,
                                            PFN_vkQueueSubmit submit) {
  if (present.waitSemaphoreCount == 0 || !present.pWaitSemaphores ||
      signal == VK_NULL_HANDLE)
    return VK_NOT_READY;
  std::vector<VkPipelineStageFlags> stages(present.waitSemaphoreCount,
                                           VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);
  VkSubmitInfo info{};
  info.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
  info.waitSemaphoreCount = present.waitSemaphoreCount;
  info.pWaitSemaphores = present.pWaitSemaphores;
  info.pWaitDstStageMask = stages.data();
  info.signalSemaphoreCount = 1;
  info.pSignalSemaphores = &signal;
  const VkResult result =
      SubmitHostQueue(submit, device, queue, 1, &info, VK_NULL_HANDLE);
  // A failed submit consumed nothing, so the guest's present stays valid.
  if (result != VK_SUCCESS)
    return result == VK_ERROR_DEVICE_LOST ? result : VK_NOT_READY;
  return VK_SUCCESS;
}

bool OpenXrBackend::SupportsPresentQueueLocked(VkQueue queue) const {
  return GraphicsQueueForPresentLocked(queue) != VK_NULL_HANDLE;
}

VkQueue OpenXrBackend::GraphicsQueueForPresentLocked(VkQueue present) const {
  if (queue_families_.find(present) == queue_families_.end())
    return VK_NULL_HANDLE;
  VkQueue graphics = vk_graphics_queue_;
  for (const auto &eye : eyes_) {
    if (!eye.valid)
      continue;
    const auto rendered = eye_render_queues_.find(eye.image);
    // An eye attachment is not evidence that its command buffer was submitted.
    if (rendered == eye_render_queues_.end())
      return VK_NULL_HANDLE;
    const auto frame = eye_render_frames_.find(eye.image);
    if (frame == eye_render_frames_.end() || frame->second != eye.frame)
      return VK_NULL_HANDLE;
    const auto family = queue_families_.find(rendered->second);
    if (family == queue_families_.end() || family->second != vk_queue_family_)
      return VK_NULL_HANDLE;
    graphics = rendered->second;
  }
  return graphics;
}

VkResult OpenXrBackend::PrepareHostPresent(VkQueue queue, VkDevice device,
                                           const VkPresentInfoKHR *info,
                                           VkSemaphore *ready) {
  const ScopedStageTimer prepare_timer(perf::Stage::kPresentPrepare);
  std::lock_guard<std::mutex> lock(mutex_);
  // Only valid for the present it was signalled for.
  const VkSemaphore mirrored = std::exchange(mirror_ready_, VK_NULL_HANDLE);
  if (!ready)
    return VK_NOT_READY;
  *ready = VK_NULL_HANDLE;
  if (!armed_ || graphics_api_ != VrGraphicsApi::kVulkan || !vk_ ||
      device != vk_device_ || !info)
    return VK_NOT_READY;
  if (!SupportsPresentQueueLocked(queue)) {
    if (!unsupported_present_queue_logged_) {
      unsupported_present_queue_logged_ = true;
      Log("  [vr-backend] waiting for verified eye-render submissions on "
          "the OpenXR graphics family before preparing presentation\n");
    }
    return VK_NOT_READY;
  }
  if (info->waitSemaphoreCount == 0)
    return VK_SUCCESS;
  if (!info->pWaitSemaphores)
    return VK_NOT_READY;
  // The mirror already waited on the guest's semaphores on the graphics queue.
  if (mirrored != VK_NULL_HANDLE && info->waitSemaphoreCount == 1 &&
      info->pWaitSemaphores[0] == mirrored) {
    *ready = mirrored;
    return VK_SUCCESS;
  }
  const VkQueue graphics = GraphicsQueueForPresentLocked(queue);
  const VkSemaphore signal =
      info->swapchainCount == 1 && info->pSwapchains && info->pImageIndices
          ? PresentReadySemaphoreLocked(info->pSwapchains[0],
                                        info->pImageIndices[0],
                                        PresentStep::kPrepare)
          : VK_NULL_HANDLE;
  if (signal != VK_NULL_HANDLE) {
    // The eye copies submitted after this on the graphics queue are ordered
    // after the guest's semaphores without the CPU waiting for them.
    const VkResult result = internal::ChainPresentDependencies(
        device, graphics, *info, signal, vk_->QueueSubmit);
    if (result == VK_SUCCESS)
      *ready = signal;
    return result;
  }
  // An unregistered swapchain has no semaphores of ours: wait on the CPU.
  std::string error;
  if (!EnsureCopyResources(device, vk_queue_family_, &error)) {
    // Nothing consumed yet: present normally and skip VR for this frame.
    if (!present_sync_failure_logged_) {
      present_sync_failure_logged_ = true;
      Log("  [vr-backend] cannot synchronize present dependencies: %s; "
          "presenting without XR this frame\n",
          error.c_str());
    }
    return VK_NOT_READY;
  }
  return internal::WaitForPresentDependencies(
      device, graphics, *info, copy_fence_, vk_->ResetFences, vk_->QueueSubmit,
      vk_->WaitForFences);
}

void OpenXrBackend::NoteHostPresent(VkQueue queue, VkDevice device) {
  if (perf::Enabled()) {
    static thread_local std::uint64_t previous_ns = 0;
    const std::uint64_t now_ns = perf::NowNs();
    if (previous_ns != 0 && now_ns > previous_ns)
      perf::ProcessCollector().Record(perf::Stage::kPresentInterval,
                                      now_ns - previous_ns);
    previous_ns = now_ns;
  }
  bool idle = false;
  {
    // frame_mutex_ keeps the session alive for the whole frame cycle, so
    // mutex_ (which guest render-thread hooks take) can be released while the
    // cycle blocks in xrWaitFrame. Teardown paths take frame_mutex_ first.
    std::lock_guard<std::mutex> frame(frame_mutex_);
    std::unique_lock<std::mutex> lock(mutex_);
    state_lock_ = &lock;
    idle = NoteHostPresentLocked(queue, device);
    state_lock_ = nullptr;
  }
  if (idle) {
    // No running XR session (headset off or idle, session not READY, or
    // recovering): nothing paces the guest, and with VR the desktop present
    // is unthrottled. Cap it at 60 Hz, outside the backend lock.
    constexpr auto kIdleFrame = std::chrono::nanoseconds(16'666'667);
    static thread_local auto next = std::chrono::steady_clock::now();
    const auto now = std::chrono::steady_clock::now();
    if (next > now) std::this_thread::sleep_until(next);
    next = std::max(next, now) + kIdleFrame;
  }
}

bool OpenXrBackend::NoteHostPresentLocked(VkQueue queue, VkDevice device) {
  if (!armed_.load(std::memory_order_acquire) || device != vk_device_) {
    return false;
  }
  if (graphics_api_ == VrGraphicsApi::kVulkan &&
      !SupportsPresentQueueLocked(queue))
    return false;
  if (graphics_api_ == VrGraphicsApi::kVulkan)
    queue = GraphicsQueueForPresentLocked(queue);
  try {
    if (xr_session_ == nullptr && !RecoverSessionLocked(perf::NowNs()))
      return true;
    PollSessionEvents();
    if (!session_running_.load(std::memory_order_acquire)) {
      return true;
    }
    perf::ProcessCollector().Count(perf::Counter::kPresents);
    RunFrameCycle(queue, device);
    perf::ProcessCollector().EmitIfDue(perf::NowNs(), "xr-frame-cycle");
    return false;
  } catch (const XrCallError &error) {
    // Every frame error is retried on the existing guest device with backoff;
    // a lost or failed runtime additionally gets a fresh XrInstance.
    if (error.result == XR_ERROR_INSTANCE_LOST ||
        error.result == XR_ERROR_RUNTIME_FAILURE ||
        error.result == XR_ERROR_RUNTIME_UNAVAILABLE) {
      xr_instance_stale_ = true;
    }
    Log("  [vr-backend] XR frame failed: %s; recovering the session\n",
        error.what());
    TeardownSessionLocked("XR frame error", true);
  } catch (const std::exception &error) {
    // Includes the swapchain-image and copy-fence timeouts: transient stalls
    // (a hitching compositor) must not end VR for the rest of the session.
    Log("  [vr-backend] frame cycle failed: %s; recovering the session\n",
        error.what());
    TeardownSessionLocked("frame cycle failure", true);
  }
  return true;
}

void OpenXrBackend::RunFrameCycle(VkQueue queue, VkDevice device) {
  // Unpaced: Roblox never waits on the runtime. The pacer thread blocks in
  // xrWaitFrame; a present that finds a waited frame begins it and submits
  // the newest eyes at once (holding a frame open makes the runtime's pacer
  // back off).
  static const bool unpaced = EnvString("MOCKTAIL_VR_UNPACED", "1") != "0";
  if (unpaced) {
    StartPacerLocked();
    bool ready = false;
    std::int64_t result = 0;
    std::uint64_t display_time = 0, period = 0, wait_ns = 0;
    bool should_render = false;
    {
      std::lock_guard<std::mutex> lock(pacer_mutex_);
      if (pacer_ready_) {
        ready = true;
        result = pacer_result_;
        display_time = pacer_display_time_;
        period = pacer_period_;
        should_render = pacer_should_render_;
        wait_ns = pacer_wait_ns_;
      }
    }
    if (ready) {
      const ScopedStageTimer cycle_timer(perf::Stage::kFrameCycle);
      perf::ProcessCollector().Record(perf::Stage::kXrWaitFrame, wait_ns);
      CheckXr(static_cast<XrInstance>(xr_instance_),
              static_cast<XrResult>(result), "xrWaitFrame");
      OpenFrameLocked(display_time, period, should_render);
      {
        std::lock_guard<std::mutex> lock(pacer_mutex_);
        pacer_ready_ = false;
      }
      pacer_cv_.notify_all();
      EndFrameLocked(queue);
    }
    PublishFramePoseLocked();
    return;
  }
  const ScopedStageTimer cycle_timer(perf::Stage::kFrameCycle);
  if (frame_open_) EndFrameLocked(queue);
  BeginFrameLocked();
  PublishFramePoseLocked();
}

void OpenXrBackend::EndFrameLocked(VkQueue queue) {
  const auto session = static_cast<XrSession>(xr_session_);
  const auto instance = static_cast<XrInstance>(xr_instance_);
  {
    auto end = XrInfo<XrFrameEndInfo>(XR_TYPE_FRAME_END_INFO);
    end.displayTime = frame_display_time_;
    end.environmentBlendMode =
        static_cast<XrEnvironmentBlendMode>(xr_blend_mode_);
    XrCompositionLayerProjection projection =
        XrInfo<XrCompositionLayerProjection>(
            XR_TYPE_COMPOSITION_LAYER_PROJECTION);
    std::array<XrCompositionLayerProjectionView, 2> views{};
    XrCompositionLayerQuad keyboard_layer =
        XrInfo<XrCompositionLayerQuad>(XR_TYPE_COMPOSITION_LAYER_QUAD);
    const XrCompositionLayerBaseHeader *layers[2] = {
        reinterpret_cast<const XrCompositionLayerBaseHeader *>(&projection),
        reinterpret_cast<const XrCompositionLayerBaseHeader *>(
            &keyboard_layer)};
    const bool eyes_usable = eyes_bound_.load(std::memory_order_acquire) &&
                             eyes_[0].valid && eyes_[1].valid;
    const bool pose_ready = frame_views_valid_ && published_pose_.valid;
    const bool eye_frames_match =
        eyes_usable && pose_ready && eyes_[0].frame == published_pose_.frame &&
        eyes_[1].frame == published_pose_.frame &&
        applied_poses_[eyes_[0].owner] == published_pose_.frame;
    const bool can_submit =
        frame_should_render_ && pose_ready && eye_frames_match && eyes_usable;
    if (!can_submit) {
      // One dominant reason per skipped frame, checked in pipeline order.
      if (visibility_lost_ && !frame_should_render_) {
        perf::ProcessCollector().Count(perf::Counter::kSkipVisibilityLost);
      } else if (!frame_should_render_) {
        perf::ProcessCollector().Count(perf::Counter::kSkipShouldRender);
      } else if (!pose_ready) {
        perf::ProcessCollector().Count(perf::Counter::kSkipPoseInvalid);
      } else if (!eyes_usable) {
        perf::ProcessCollector().Count(perf::Counter::kSkipEyesUnbound);
      } else {
        perf::ProcessCollector().Count(perf::Counter::kSkipEyeFrameMismatch);
      }
    }
    bool images_held[2] = {false, false};
    if (can_submit) {
      MatchSwapchainFormatToEyesLocked();
      projection.space = static_cast<XrSpace>(xr_local_space_);
      projection.viewCount = 2;
      for (int eye = 0; eye < 2; ++eye) {
        std::uint32_t index = 0;
        {
          const ScopedStageTimer acquire_timer(perf::Stage::kSwapchainAcquire);
          auto acquire = XrInfo<XrSwapchainImageAcquireInfo>(
              XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO);
          CheckXr(instance,
                  xrAcquireSwapchainImage(
                      static_cast<XrSwapchain>(eye_swapchains_[eye].swapchain),
                      &acquire, &index),
                  "xrAcquireSwapchainImage");
        }
        {
          const ScopedStageTimer wait_timer(perf::Stage::kSwapchainWait);
          auto wait = XrInfo<XrSwapchainImageWaitInfo>(
              XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO);
          wait.timeout = 50'000'000;
          const auto deadline = Clock::now() + std::chrono::seconds(5);
          while (true) {
            const XrResult wait_result = xrWaitSwapchainImage(
                static_cast<XrSwapchain>(eye_swapchains_[eye].swapchain),
                &wait);
            if (wait_result != XR_TIMEOUT_EXPIRED) {
              CheckXr(instance, wait_result, "xrWaitSwapchainImage");
              break;
            }
            Require(Clock::now() < deadline,
                    "Timed out waiting for an OpenXR swapchain image");
          }
        }
        images_held[eye] = true;
        eye_swapchains_[eye].acquired_index = index;
        eye_swapchains_[eye].image_acquired = true;
      }
      const bool copied = [&] {
        const ScopedStageTimer copy_record(perf::Stage::kCopyRecord);
        return graphics_api_ == VrGraphicsApi::kVulkan
                   ? CopyEyesIntoSwapchains(queue)
                   : CopyGlesEyesIntoSwapchains();
      }() && [&] {
        const ScopedStageTimer evidence_timer(perf::Stage::kEvidence);
        return graphics_api_ == VrGraphicsApi::kOpenGles ||
               (CaptureEyeEvidence(queue, 0) && CaptureEyeEvidence(queue, 1));
      }();
      for (int eye = 0; eye < 2; ++eye) {
        if (images_held[eye]) {
          auto release = XrInfo<XrSwapchainImageReleaseInfo>(
              XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO);
          (void)xrReleaseSwapchainImage(
              static_cast<XrSwapchain>(eye_swapchains_[eye].swapchain),
              &release);
          eye_swapchains_[eye].image_acquired = false;
        }
      }
      if (copied) {
        for (int eye = 0; eye < 2; ++eye) {
          views[eye].type = XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW;
          XrPosef submit_pose{};
          submit_pose.position = {frame_view_poses_[eye].position[0],
                                  frame_view_poses_[eye].position[1],
                                  frame_view_poses_[eye].position[2]};
          submit_pose.orientation = {frame_view_poses_[eye].orientation[0],
                                     frame_view_poses_[eye].orientation[1],
                                     frame_view_poses_[eye].orientation[2],
                                     frame_view_poses_[eye].orientation[3]};
          views[eye].pose = submit_pose;
          views[eye].fov =
              XrFovf{frame_views_[eye].fov[0], frame_views_[eye].fov[1],
                     frame_views_[eye].fov[2], frame_views_[eye].fov[3]};
          views[eye].subImage.swapchain =
              static_cast<XrSwapchain>(eye_swapchains_[eye].swapchain);
          views[eye].subImage.imageRect.offset = {0, 0};
          views[eye].subImage.imageRect.extent = {
              static_cast<std::int32_t>(eye_swapchains_[eye].width),
              static_cast<std::int32_t>(eye_swapchains_[eye].height)};
          views[eye].subImage.imageArrayIndex = 0;
        }
        projection.views = views.data();
        end.layerCount = 1;
        end.layers = layers;
        if (PrepareVirtualKeyboardLayerLocked(queue)) {
          // World-locked panel in LOCAL space, composited over the eyes.
          const Pose &panel = keyboard_.panel_pose();
          keyboard_layer.space = static_cast<XrSpace>(xr_local_space_);
          keyboard_layer.eyeVisibility = XR_EYE_VISIBILITY_BOTH;
          // Rounded corners and the see-through panel need the texture's
          // alpha; the rasterizer writes straight (unpremultiplied) alpha.
          keyboard_layer.layerFlags =
              XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT |
              XR_COMPOSITION_LAYER_UNPREMULTIPLIED_ALPHA_BIT;
          keyboard_layer.subImage.swapchain =
              static_cast<XrSwapchain>(keyboard_swapchain_.swapchain);
          keyboard_layer.subImage.imageRect.extent = {
              VirtualKeyboard::kTextureWidth, VirtualKeyboard::kTextureHeight};
          keyboard_layer.pose.position = {panel.position.x, panel.position.y,
                                          panel.position.z};
          keyboard_layer.pose.orientation = {
              panel.orientation.x, panel.orientation.y, panel.orientation.z,
              panel.orientation.w};
          keyboard_layer.size = {VirtualKeyboard::kPanelWidthMetres,
                                 VirtualKeyboard::kPanelHeightMetres};
          end.layerCount = 2;
        }
      }
    }
    CheckXr(instance, xrEndFrame(session, &end), "xrEndFrame");
    frame_open_ = false;
    if (end.layerCount > 0) {
      perf::ProcessCollector().Count(perf::Counter::kFramesSubmitted);
      const std::uint64_t submitted =
          submitted_frames_.fetch_add(1, std::memory_order_relaxed) + 1;
      if (submitted == 1 || submitted % 120 == 0 ||
          (!EvidenceDirectory().empty() &&
           published_pose_.frame % EvidenceInterval() == 0)) {
        if (graphics_api_ == VrGraphicsApi::kOpenGles) {
          Log("  [vr-backend][evidence] projection submitted=%llu frame=%llu "
              "graphics=GLES eye0_texture=%u eye1_texture=%u\n",
              static_cast<unsigned long long>(submitted),
              static_cast<unsigned long long>(published_pose_.frame),
              gles_->eye(0).object, gles_->eye(1).object);
        } else {
          Log("  [vr-backend][evidence] projection submitted=%llu frame=%llu "
              "eye0_image=%p "
              "eye1_image=%p eye0_swapchain_index=%u eye1_swapchain_index=%u\n",
              static_cast<unsigned long long>(submitted),
              static_cast<unsigned long long>(published_pose_.frame),
              static_cast<void *>(eyes_[0].image),
              static_cast<void *>(eyes_[1].image),
              eye_swapchains_[0].acquired_index,
              eye_swapchains_[1].acquired_index);
        }
      }
    } else {
      perf::ProcessCollector().Count(perf::Counter::kFramesSkipped);
      skipped_frames_.fetch_add(1, std::memory_order_relaxed);
    }
  }

}

void OpenXrBackend::BeginFrameLocked() {
  const auto session = static_cast<XrSession>(xr_session_);
  const auto instance = static_cast<XrInstance>(xr_instance_);
  std::uint64_t predicted_display_time = 0;
  std::uint64_t period = 0;
  bool should_render = false;
  {
    const ScopedStageTimer wait_timer(perf::Stage::kXrWaitFrame);
    auto wait = XrInfo<XrFrameWaitInfo>(XR_TYPE_FRAME_WAIT_INFO);
    XrFrameState state = XrInfo<XrFrameState>(XR_TYPE_FRAME_STATE);
    XrResult wait_result = XR_SUCCESS;
    {
      // Runtime pacing can block for a whole display period. Guest hooks
      // must not wait on it; frame_mutex_ still excludes teardown.
      struct Relock {
        std::unique_lock<std::mutex>* lock;
        ~Relock() {
          if (lock != nullptr) lock->lock();
        }
      } relock{state_lock_};
      if (state_lock_ != nullptr) state_lock_->unlock();
      wait_result = xrWaitFrame(session, &wait, &state);
    }
    CheckXr(instance, wait_result, "xrWaitFrame");
    predicted_display_time = state.predictedDisplayTime;
    should_render = state.shouldRender;
    period = static_cast<std::uint64_t>(
        std::max<XrDuration>(0, state.predictedDisplayPeriod));
  }
  OpenFrameLocked(predicted_display_time, period, should_render);
}

void OpenXrBackend::OpenFrameLocked(std::uint64_t display_time,
                                    std::uint64_t period, bool should_render) {
  const auto instance = static_cast<XrInstance>(xr_instance_);
  {
    const ScopedStageTimer begin_timer(perf::Stage::kXrBeginFrame);
    auto begin_info = XrInfo<XrFrameBeginInfo>(XR_TYPE_FRAME_BEGIN_INFO);
    CheckXr(instance,
            xrBeginFrame(static_cast<XrSession>(xr_session_), &begin_info),
            "xrBeginFrame");
  }
  frame_open_ = true;
  frame_display_time_ = display_time;
  frame_period_ = period;
  frame_should_render_ = should_render;
  perf::ProcessCollector().Count(perf::Counter::kFramesBegun);
}

void OpenXrBackend::StartPacerLocked() {
  if (pacer_.joinable()) return;
  pacer_stop_ = false;
  pacer_ready_ = false;
  const auto session = static_cast<XrSession>(xr_session_);
  pacer_ = std::thread([this, session] {
    while (true) {
      {
        std::unique_lock<std::mutex> lock(pacer_mutex_);
        // xrWaitFrame again only after the waited frame was begun.
        pacer_cv_.wait(lock, [this] { return pacer_stop_ || !pacer_ready_; });
        if (pacer_stop_) return;
      }
      auto wait = XrInfo<XrFrameWaitInfo>(XR_TYPE_FRAME_WAIT_INFO);
      XrFrameState state = XrInfo<XrFrameState>(XR_TYPE_FRAME_STATE);
      const std::uint64_t start = perf::NowNs();
      const XrResult result = xrWaitFrame(session, &wait, &state);
      std::lock_guard<std::mutex> lock(pacer_mutex_);
      pacer_wait_ns_ = perf::NowNs() - start;
      pacer_result_ = result;
      pacer_display_time_ = static_cast<std::uint64_t>(state.predictedDisplayTime);
      pacer_period_ = static_cast<std::uint64_t>(
          std::max<XrDuration>(0, state.predictedDisplayPeriod));
      pacer_should_render_ = state.shouldRender;
      pacer_ready_ = true;
    }
  });
}

void OpenXrBackend::StopPacerLocked() {
  if (!pacer_.joinable()) return;
  {
    std::lock_guard<std::mutex> lock(pacer_mutex_);
    pacer_stop_ = true;
  }
  pacer_cv_.notify_all();
  // Never takes mutex_, so joining under it is safe; at most one xrWaitFrame.
  pacer_.join();
}

void OpenXrBackend::PublishFramePoseLocked() {
  const auto session = static_cast<XrSession>(xr_session_);
  const auto instance = static_cast<XrInstance>(xr_instance_);
  // Unpaced frames are already submitted; the next one is a period later.
  const std::uint64_t predicted_display_time =
      frame_open_ ? frame_display_time_ : frame_display_time_ + frame_period_;
  views_display_time_ = predicted_display_time;
  applied_poses_.clear();
  frame_views_valid_ = false;

  if (frame_should_render_) {
    auto locate_info = XrInfo<XrViewLocateInfo>(XR_TYPE_VIEW_LOCATE_INFO);
    locate_info.viewConfigurationType =
        XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
    locate_info.displayTime = predicted_display_time;
    locate_info.space = static_cast<XrSpace>(xr_local_space_);
    XrViewState view_state = XrInfo<XrViewState>(XR_TYPE_VIEW_STATE);
    std::array<XrView, 2> xr_views{};
    xr_views[0].type = XR_TYPE_VIEW;
    xr_views[1].type = XR_TYPE_VIEW;
    std::uint32_t view_count = 0;
    {
      const ScopedStageTimer locate_timer(perf::Stage::kXrLocateViews);
      CheckXr(instance,
              xrLocateViews(session, &locate_info, &view_state, 2, &view_count,
                            xr_views.data()),
              "xrLocateViews");
    }
    constexpr XrViewStateFlags required_view_flags =
        XR_VIEW_STATE_POSITION_VALID_BIT | XR_VIEW_STATE_ORIENTATION_VALID_BIT;
    if (view_count == 2 && (view_state.viewStateFlags & required_view_flags) ==
                               required_view_flags) {
      {
        // Head pose in LOCAL space for the guest camera injection.
        XrSpaceLocation head = XrInfo<XrSpaceLocation>(XR_TYPE_SPACE_LOCATION);
        const XrResult head_result =
            xrLocateSpace(static_cast<XrSpace>(xr_view_space_),
                          static_cast<XrSpace>(xr_local_space_),
                          predicted_display_time, &head);
        constexpr XrSpaceLocationFlags required_location =
            XR_SPACE_LOCATION_ORIENTATION_VALID_BIT |
            XR_SPACE_LOCATION_POSITION_VALID_BIT;
        const bool head_valid =
            XR_SUCCEEDED(head_result) &&
            (head.locationFlags & required_location) == required_location;
        const std::string &pose_source = PoseSource();
        Pose head_pose = head_valid ? XrToPose(head.pose) : Pose{};
        if (head_valid) {
          // Tracked LOCAL head pose, independent of the scripted test source;
          // the keyboard panel opens in front of it.
          keyboard_head_ = head_pose;
          keyboard_head_valid_ = true;
        }
        if (pose_source == "script") {
          const ScriptedPoseSample scripted =
              ComputeScriptedPose(++xr_frame_counter_);
          head_pose =
              Pose{Vec3{scripted.position[0], scripted.position[1],
                        scripted.position[2]},
                   Quat{scripted.orientation[0], scripted.orientation[1],
                        scripted.orientation[2], scripted.orientation[3]}};
          published_pose_ = scripted;
          published_pose_.valid = head_valid;
          published_pose_.frame = xr_frame_counter_;
        } else {
          ScriptedPoseSample sample;
          sample.position[0] = head_pose.position.x;
          sample.position[1] = head_pose.position.y;
          sample.position[2] = head_pose.position.z;
          sample.orientation[0] = head_pose.orientation.x;
          sample.orientation[1] = head_pose.orientation.y;
          sample.orientation[2] = head_pose.orientation.z;
          sample.orientation[3] = head_pose.orientation.w;
          sample.frame = ++xr_frame_counter_;
          sample.valid = head_valid;
          published_pose_ = sample;
        }
        if (head_valid && xr_stage_space_ != nullptr) {
          auto floor = XrInfo<XrSpaceLocation>(XR_TYPE_SPACE_LOCATION);
          const auto result =
              xrLocateSpace(static_cast<XrSpace>(xr_stage_space_),
                            static_cast<XrSpace>(xr_local_space_),
                            predicted_display_time, &floor);
          if (XR_SUCCEEDED(result) &&
              (floor.locationFlags & required_location) == required_location) {
            published_pose_.floor_position[0] = floor.pose.position.x;
            published_pose_.floor_position[1] = floor.pose.position.y;
            published_pose_.floor_position[2] = floor.pose.position.z;
            published_pose_.floor_orientation[0] = floor.pose.orientation.x;
            published_pose_.floor_orientation[1] = floor.pose.orientation.y;
            published_pose_.floor_orientation[2] = floor.pose.orientation.z;
            published_pose_.floor_orientation[3] = floor.pose.orientation.w;
            published_pose_.floor_valid = true;
          }
        }
        for (int eye = 0; eye < 2; ++eye) {
          const Pose runtime_eye = XrToPose(xr_views[eye].pose);
          // Preserve the runtime's inter-lens offsets while the scripted (or
          // runtime) head drives the motion.
          const Pose relative = head_valid || pose_source != "script"
                                    ? PoseMultiply(PoseInverse(head_valid
                                                                   ? XrToPose(head.pose)
                                                                   : Pose{}),
                                                   runtime_eye)
                                    : runtime_eye;
          // Without a valid head pose `relative` degenerates to the full
          // LOCAL-space eye pose, which is not an inter-lens offset. Publish
          // explicit zeroes so no consumer can read a stale tracking value.
          if (head_valid) {
            published_pose_.eye_offset[eye][0] = relative.position.x;
            published_pose_.eye_offset[eye][1] = relative.position.y;
            published_pose_.eye_offset[eye][2] = relative.position.z;
          } else {
            published_pose_.eye_offset[eye][0] = 0.f;
            published_pose_.eye_offset[eye][1] = 0.f;
            published_pose_.eye_offset[eye][2] = 0.f;
          }
          pose::EyeFov rendered_fov{
              xr_views[eye].fov.angleLeft, xr_views[eye].fov.angleRight,
              xr_views[eye].fov.angleUp, xr_views[eye].fov.angleDown};
          if (head_valid &&
              !pose::ParallelEyeFov(relative.orientation, rendered_fov,
                                    &rendered_fov)) {
            published_pose_.valid = false;
            if (!projection_rejection_logged_) {
              projection_rejection_logged_ = true;
              Log("  [vr-backend] eye%d projection exceeds the guest camera "
                  "FOV; "
                  "XR submission paused\n",
                  eye);
            }
          }
          const Pose final_eye =
              PoseMultiply(head_pose, Pose{relative.position, {}});
          frame_view_poses_[eye].position[0] = final_eye.position.x;
          frame_view_poses_[eye].position[1] = final_eye.position.y;
          frame_view_poses_[eye].position[2] = final_eye.position.z;
          frame_view_poses_[eye].orientation[0] = final_eye.orientation.x;
          frame_view_poses_[eye].orientation[1] = final_eye.orientation.y;
          frame_view_poses_[eye].orientation[2] = final_eye.orientation.z;
          frame_view_poses_[eye].orientation[3] = final_eye.orientation.w;
          frame_views_[eye].position[0] = final_eye.position.x;
          frame_views_[eye].position[1] = final_eye.position.y;
          frame_views_[eye].position[2] = final_eye.position.z;
          frame_views_[eye].orientation[0] = final_eye.orientation.x;
          frame_views_[eye].orientation[1] = final_eye.orientation.y;
          frame_views_[eye].orientation[2] = final_eye.orientation.z;
          frame_views_[eye].orientation[3] = final_eye.orientation.w;
          frame_views_[eye].fov[0] = rendered_fov.angle_left;
          frame_views_[eye].fov[1] = rendered_fov.angle_right;
          frame_views_[eye].fov[2] = rendered_fov.angle_up;
          frame_views_[eye].fov[3] = rendered_fov.angle_down;
          std::copy_n(frame_views_[eye].fov, 4, published_pose_.eye_fov[eye]);
          frame_views_[eye].valid = true;
        }
        frame_views_valid_ = published_pose_.valid;
        // Head-pose evidence cadence is tunable so the scripted-motion canary
        // can observe at least two distinct samples within a short run; the
        // production default stays coarse to avoid per-frame log spam.
        static const std::uint64_t pose_log_interval = [] {
          const std::uint64_t value =
              EnvUnsigned("MOCKTAIL_VR_POSE_LOG_INTERVAL", 240);
          return value == 0 ? 240 : value;
        }();
        if (xr_frame_counter_ == 1 || xr_frame_counter_ % pose_log_interval == 0) {
          Log("  [vr-backend][evidence] head-pose frame=%llu pos=(%.4f,%.4f,"
              "%.4f) ori=(%.4f,%.4f,%.4f,%.4f) source=%s predicted=%lld "
              "period=%llu\n",
              static_cast<unsigned long long>(xr_frame_counter_),
              published_pose_.position[0], published_pose_.position[1],
              published_pose_.position[2], published_pose_.orientation[0],
              published_pose_.orientation[1], published_pose_.orientation[2],
              published_pose_.orientation[3], pose_source.c_str(),
              static_cast<long long>(predicted_display_time),
              static_cast<unsigned long long>(frame_period_));
        }
      }
    }
    if (!frame_views_valid_) {
      // Invalid tracking is never published as a fresh valid pose.
      published_pose_.valid = false;
    }
  } else {
    published_pose_.valid = false;
  }

  // Sync controllers exactly once per frame at the same predicted display time
  // used for the head/eyes, then fold the resulting hand poses into the
  // already-published frame. This adds no second frame wait and no per-getter
  // polling; the device bridge reads published_pose_.hands when it injects the
  // state for this frame.
  SyncControllersLocked(predicted_display_time);
}

void OpenXrBackend::SyncControllersLocked(std::uint64_t predicted_display_time) {
  std::lock_guard<std::mutex> lock(controller_mutex_);
  published_pose_.hands[0] = {};
  published_pose_.hands[1] = {};
  published_pose_.controllers_connected = false;
  std::fill(std::begin(published_pose_.controller_channels), std::end(published_pose_.controller_channels), 0.f);
  if (!actions_created_ || !actions_.attached()) {
    return;
  }
  const ScopedStageTimer sync_timer(perf::Stage::kControllerSync);
  const bool synced = actions_.Sync(xr_session_, predicted_display_time,
                                    published_pose_.frame, 0);
  if (!synced) {
    // Hands were invalidated above; Sync queued the input reset.
    return;
  }
  // Fold this frame's hand poses into the published sample. Only valid when
  // the head pose for this frame is itself valid, so hands and head always
  // describe the same predicted instant.
  if (published_pose_.valid) {
    published_pose_.hands[0] = actions_.hand(0);
    published_pose_.hands[1] = actions_.hand(1);
    published_pose_.controllers_connected = EncodeNativeControllerChannels(
        actions_.snapshot(), published_pose_.controller_channels);
  } else {
    published_pose_.hands[0] = VrHandPose{};
    published_pose_.hands[1] = VrHandPose{};
  }
  UpdateVirtualKeyboardLocked();
  perf::ProcessCollector().Count(perf::Counter::kControllerSyncs);
}

void OpenXrBackend::UpdateVirtualKeyboardLocked() {
  static const bool enabled = EnvString("MOCKTAIL_VR_KEYBOARD", "1") != "0";
  if (!enabled) {
    return;
  }
  if (!keyboard_setup_done_) {
    keyboard_setup_done_ = true;
    // The spot the player last dragged the keyboard to, from earlier runs.
    pose::Pose placement;
    const std::filesystem::path state = VirtualKeyboardStateFile();
    if (!state.empty() && LoadVirtualKeyboardPlacement(state, &placement)) {
      keyboard_.SetPlacement(placement);
    }
    // Reading every payload font takes a moment; do it off this thread.
    keyboard_emoji_ = std::async(std::launch::async, [] {
      return LoadEmojiCatalog(PayloadEmojiFonts());
    });
  }
  if (keyboard_emoji_.valid() &&
      keyboard_emoji_.wait_for(std::chrono::seconds(0)) ==
          std::future_status::ready) {
    EmojiCatalog catalog = keyboard_emoji_.get();
    Log("  [vr-keyboard] %zu emoji in %zu groups from the payload\n",
        catalog.size(), catalog.groups.size());
    keyboard_.SetEmojiCatalog(std::move(catalog));
  }
  const VirtualKeyboardHost host = CurrentVirtualKeyboardHost();
  // A panel that cannot be drawn must not take triggers either.
  const bool requested =
      !keyboard_swapchain_failed_ && host.input_requested != nullptr &&
      host.input_requested(host.context);
  if (!requested) {
    keyboard_.Hide();
    keyboard_armed_ = true;
  } else if (keyboard_armed_ && keyboard_head_valid_) {
    keyboard_.Show(keyboard_head_);
    keyboard_armed_ = false;
    Log("  [vr-keyboard] shown for focused TextBox\n");
  }
  // A hidden keyboard still runs below: it keeps a trigger that was pressed
  // on the panel away from Roblox until that trigger is released.
  if (keyboard_.visible()) {
    VirtualKeyboardText text = CurrentVirtualKeyboardText();
    keyboard_.SetText(text);
    std::fill(text.utf8.begin(), text.utf8.end(), '\0');
  }

  VirtualKeyboardPointer pointers[2];
  const ControllerSnapshot& snapshot = actions_.snapshot();
  for (int hand = 0; hand < 2; ++hand) {
    const VrHandPose& pose = actions_.hand(hand);
    const ControllerHandState& state = snapshot.hands[hand];
    pointers[hand].valid = state.connected && pose.aim_valid;
    pointers[hand].aim.position =
        Vec3{pose.aim_position[0], pose.aim_position[1], pose.aim_position[2]};
    pointers[hand].aim.orientation =
        Quat{pose.aim_orientation[0], pose.aim_orientation[1],
             pose.aim_orientation[2], pose.aim_orientation[3]};
    pointers[hand].trigger =
        state.axes[static_cast<std::size_t>(ControllerAxis::kTrigger)];
    pointers[hand].thumbstick_x =
        state.axes[static_cast<std::size_t>(ControllerAxis::kThumbstickX)];
    pointers[hand].thumbstick_y =
        state.axes[static_cast<std::size_t>(ControllerAxis::kThumbstickY)];
  }
  // A dragged panel turns to face the head.
  if (keyboard_head_valid_) keyboard_.SetHead(keyboard_head_);
  const VirtualKeyboardOutput output =
      keyboard_.Update(perf::NowNs(), pointers);
  for (const std::string& text : output.text) {
    if (host.commit_text != nullptr) host.commit_text(host.context, text.c_str());
  }
  for (const VirtualKeyPress& key : output.keys) {
    if (host.press_key != nullptr)
      host.press_key(host.context, key.scancode, key.ctrl);
  }
  pose::Pose placement;
  if (keyboard_.TakePlacementChanged(&placement)) {
    const std::filesystem::path state = VirtualKeyboardStateFile();
    if (!state.empty() && !SaveVirtualKeyboardPlacement(state, placement))
      Log("  [vr-keyboard] could not remember the keyboard's spot\n");
  }
  for (int hand = 0; hand < 2; ++hand) {
    // A short, light tick for each key, like a phone's key feedback.
    if (output.haptic[hand]) actions_.RequestHaptics(hand, 0.3f, 12'000'000ULL, 0.f);
    // A trigger aimed at the panel types; withhold it from Roblox so it is
    // not also a click on whatever UI sits behind the keyboard.
    if (keyboard_.CapturesTrigger(hand)) {
      published_pose_.controller_channels[hand * 9 + 3] = 0.f;
    }
    // So does a thumbstick moving the caret; the avatar stays put.
    if (keyboard_.CapturesThumbstick(hand)) {
      published_pose_.controller_channels[hand * 9 + 1] = 0.f;
      published_pose_.controller_channels[hand * 9 + 2] = 0.f;
    }
  }
}

bool OpenXrBackend::PrepareVirtualKeyboardLayerLocked(VkQueue queue) {
  if (!keyboard_.visible() || keyboard_swapchain_failed_) {
    return false;
  }
  const auto instance = static_cast<XrInstance>(xr_instance_);
  try {
    EyeSwapchain& slot = keyboard_swapchain_;
    if (slot.swapchain == nullptr) {
      auto create_info =
          XrInfo<XrSwapchainCreateInfo>(XR_TYPE_SWAPCHAIN_CREATE_INFO);
      create_info.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT |
                               XR_SWAPCHAIN_USAGE_TRANSFER_DST_BIT;
      // Same format as the eyes, so the panel's sRGB-encoded bytes are
      // interpreted exactly like the guest's eye pixels.
      create_info.format =
          static_cast<std::int64_t>(eye_swapchains_[0].format);
      create_info.sampleCount = 1;
      create_info.width = VirtualKeyboard::kTextureWidth;
      create_info.height = VirtualKeyboard::kTextureHeight;
      create_info.faceCount = 1;
      create_info.arraySize = 1;
      create_info.mipCount = 1;
      XrSwapchain swapchain = XR_NULL_HANDLE;
      CheckXr(instance,
              xrCreateSwapchain(static_cast<XrSession>(xr_session_),
                                &create_info, &swapchain),
              "xrCreateSwapchain keyboard");
      slot.swapchain = swapchain;
      std::uint32_t count = 0;
      CheckXr(instance,
              xrEnumerateSwapchainImages(swapchain, 0, &count, nullptr),
              "xrEnumerateSwapchainImages keyboard count");
      Require(count > 0 && count <= 16, "empty keyboard swapchain");
      if (graphics_api_ == VrGraphicsApi::kVulkan) {
        std::vector<XrSwapchainImageVulkanKHR> images(count);
        for (auto& image : images) image.type = XR_TYPE_SWAPCHAIN_IMAGE_VULKAN_KHR;
        CheckXr(instance,
                xrEnumerateSwapchainImages(
                    swapchain, count, &count,
                    reinterpret_cast<XrSwapchainImageBaseHeader*>(
                        images.data())),
                "xrEnumerateSwapchainImages keyboard");
        for (const auto& image : images) slot.images.push_back(image.image);
      } else {
        std::vector<XrSwapchainImageOpenGLESKHR> images(count);
        for (auto& image : images)
          image.type = XR_TYPE_SWAPCHAIN_IMAGE_OPENGL_ES_KHR;
        CheckXr(instance,
                xrEnumerateSwapchainImages(
                    swapchain, count, &count,
                    reinterpret_cast<XrSwapchainImageBaseHeader*>(
                        images.data())),
                "xrEnumerateSwapchainImages keyboard GLES");
        for (const auto& image : images) slot.gl_images.push_back(image.image);
      }
      slot.width = VirtualKeyboard::kTextureWidth;
      slot.height = VirtualKeyboard::kTextureHeight;
      slot.format = eye_swapchains_[0].format;
      keyboard_image_ready_ = false;
      Log("  [vr-keyboard] panel swapchain %ux%u images=%u\n", slot.width,
          slot.height, count);
    }
    if (keyboard_image_ready_ &&
        keyboard_uploaded_revision_ == keyboard_.revision()) {
      return true;
    }
    if (!keyboard_raster_) {
      keyboard_raster_ = std::make_unique<VirtualKeyboardRasterizer>();
    }
    (void)keyboard_raster_->Draw(keyboard_, &keyboard_pixels_);

    std::uint32_t index = 0;
    auto acquire = XrInfo<XrSwapchainImageAcquireInfo>(
        XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO);
    CheckXr(instance,
            xrAcquireSwapchainImage(static_cast<XrSwapchain>(slot.swapchain),
                                    &acquire, &index),
            "xrAcquireSwapchainImage keyboard");
    auto wait =
        XrInfo<XrSwapchainImageWaitInfo>(XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO);
    wait.timeout = 100'000'000;
    const XrResult wait_result =
        xrWaitSwapchainImage(static_cast<XrSwapchain>(slot.swapchain), &wait);
    bool uploaded = false;
    if (XR_SUCCEEDED(wait_result) && wait_result != XR_TIMEOUT_EXPIRED) {
      if (graphics_api_ == VrGraphicsApi::kVulkan) {
        uploaded = index < slot.images.size() &&
                   UploadVirtualKeyboardVulkan(queue, slot.images[index]);
      } else {
        uploaded = gles_ != nullptr && index < slot.gl_images.size() &&
                   gles_->Upload(slot.gl_images[index],
                                 VirtualKeyboard::kTextureWidth,
                                 VirtualKeyboard::kTextureHeight,
                                 keyboard_pixels_.data());
      }
    }
    auto release = XrInfo<XrSwapchainImageReleaseInfo>(
        XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO);
    (void)xrReleaseSwapchainImage(static_cast<XrSwapchain>(slot.swapchain),
                                  &release);
    // A released image is what the quad shows, even if this upload failed
    // after an earlier one succeeded.
    if (uploaded) {
      keyboard_image_ready_ = true;
      keyboard_uploaded_revision_ = keyboard_.revision();
    }
    return keyboard_image_ready_;
  } catch (const std::exception& exception) {
    Log("  [vr-keyboard] disabled: %s\n", exception.what());
    keyboard_swapchain_failed_ = true;
    return false;
  }
}

bool OpenXrBackend::UploadVirtualKeyboardVulkan(VkQueue queue, VkImage image) {
  std::string error;
  if (vk_ == nullptr ||
      !EnsureCopyResources(vk_device_, vk_queue_family_, &error)) {
    return false;
  }
  const VkDeviceSize size = static_cast<VkDeviceSize>(keyboard_pixels_.size());
  if (keyboard_staging_ == VK_NULL_HANDLE) {
    VkBufferCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    info.size = size;
    info.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    if (vk_->CreateBuffer(vk_device_, &info, nullptr, &keyboard_staging_) !=
        VK_SUCCESS) {
      keyboard_staging_ = VK_NULL_HANDLE;
      keyboard_swapchain_failed_ = true;
      Log("  [vr-keyboard] disabled: no staging buffer\n");
      return false;
    }
    VkMemoryRequirements requirements{};
    vk_->GetBufferMemoryRequirements(vk_device_, keyboard_staging_,
                                     &requirements);
    VkPhysicalDeviceMemoryProperties properties{};
    vk_->GetPhysicalDeviceMemoryProperties(vk_physical_device_, &properties);
    const auto flags = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                       VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    std::uint32_t type = UINT32_MAX;
    for (std::uint32_t t = 0; t < properties.memoryTypeCount; ++t) {
      if ((requirements.memoryTypeBits & (1u << t)) &&
          (properties.memoryTypes[t].propertyFlags & flags) == flags) {
        type = t;
        break;
      }
    }
    VkMemoryAllocateInfo allocation{};
    allocation.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    allocation.allocationSize = requirements.size;
    allocation.memoryTypeIndex = type;
    if (type == UINT32_MAX ||
        vk_->AllocateMemory(vk_device_, &allocation, nullptr,
                            &keyboard_staging_memory_) != VK_SUCCESS ||
        vk_->BindBufferMemory(vk_device_, keyboard_staging_,
                              keyboard_staging_memory_, 0) != VK_SUCCESS ||
        vk_->MapMemory(vk_device_, keyboard_staging_memory_, 0, size, 0,
                       &keyboard_staging_mapped_) != VK_SUCCESS) {
      // The caller still holds an acquired swapchain image, so only the
      // staging objects go; the latch stops a retry on every frame.
      DestroyVirtualKeyboardStaging();
      keyboard_swapchain_failed_ = true;
      Log("  [vr-keyboard] disabled: no staging memory\n");
      return false;
    }
  }
  std::memcpy(keyboard_staging_mapped_, keyboard_pixels_.data(),
              keyboard_pixels_.size());

  if (vk_->ResetCommandBuffer(copy_command_, 0) != VK_SUCCESS) return false;
  VkCommandBufferBeginInfo begin{};
  begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
  begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
  if (vk_->BeginCommandBuffer(copy_command_, &begin) != VK_SUCCESS) {
    return false;
  }
  VkImageMemoryBarrier barrier{};
  barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
  barrier.srcAccessMask = 0;
  barrier.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
  barrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
  barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  barrier.image = image;
  barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
  vk_->CmdPipelineBarrier(copy_command_, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                          VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0,
                          nullptr, 1, &barrier);
  VkBufferImageCopy region{};
  region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
  region.imageExtent = {VirtualKeyboard::kTextureWidth,
                        VirtualKeyboard::kTextureHeight, 1};
  vk_->CmdCopyBufferToImage(copy_command_, keyboard_staging_, image,
                            VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
  barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
  barrier.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
  barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
  barrier.newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
  vk_->CmdPipelineBarrier(copy_command_, VK_PIPELINE_STAGE_TRANSFER_BIT,
                          VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0,
                          nullptr, 1, &barrier);
  if (vk_->EndCommandBuffer(copy_command_) != VK_SUCCESS ||
      vk_->ResetFences(vk_device_, 1, &copy_fence_) != VK_SUCCESS) {
    return false;
  }
  VkSubmitInfo submit{};
  submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
  submit.commandBufferCount = 1;
  submit.pCommandBuffers = &copy_command_;
  if (SubmitHostQueue(vk_->QueueSubmit, vk_device_, queue, 1, &submit,
                      copy_fence_) != VK_SUCCESS) {
    return false;
  }
  if (vk_->WaitForFences(vk_device_, 1, &copy_fence_, VK_TRUE,
                         2'000'000'000ULL) != VK_SUCCESS) {
    (void)IdleHostDevice(vk_->DeviceWaitIdle, vk_device_);
    // Returning lets the caller release the acquired swapchain image.
    keyboard_swapchain_failed_ = true;
    Log("  [vr-keyboard] disabled: upload fence wait failed\n");
    return false;
  }
  return true;
}

void OpenXrBackend::DestroyVirtualKeyboardStaging() {
  if (vk_ != nullptr && vk_device_ != VK_NULL_HANDLE) {
    if (keyboard_staging_mapped_ != nullptr) {
      vk_->UnmapMemory(vk_device_, keyboard_staging_memory_);
    }
    if (keyboard_staging_ != VK_NULL_HANDLE) {
      vk_->DestroyBuffer(vk_device_, keyboard_staging_, nullptr);
    }
    if (keyboard_staging_memory_ != VK_NULL_HANDLE) {
      vk_->FreeMemory(vk_device_, keyboard_staging_memory_, nullptr);
    }
  }
  keyboard_staging_mapped_ = nullptr;
  keyboard_staging_ = VK_NULL_HANDLE;
  keyboard_staging_memory_ = VK_NULL_HANDLE;
}

void OpenXrBackend::DestroyVirtualKeyboardResources() {
  DestroyVirtualKeyboardStaging();
  EyeSwapchain& slot = keyboard_swapchain_;
  slot.images.clear();
  slot.gl_images.clear();
  if (slot.swapchain != nullptr) {
    (void)xrDestroySwapchain(static_cast<XrSwapchain>(slot.swapchain));
    slot.swapchain = nullptr;
  }
  keyboard_image_ready_ = false;
  keyboard_uploaded_revision_ = 0;
  keyboard_swapchain_failed_ = false;
}

bool OpenXrBackend::EnsureCopyResources(VkDevice device,
                                        std::uint32_t queue_family,
                                        std::string* error) {
  try {
    if (copy_pool_ != VK_NULL_HANDLE && copy_command_ != VK_NULL_HANDLE &&
        copy_fence_ != VK_NULL_HANDLE &&
        async_.back().fence != VK_NULL_HANDLE) {
      return true;
    }
    if (copy_pool_ == VK_NULL_HANDLE) {
      VkCommandPoolCreateInfo pool_info{};
      pool_info.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
      pool_info.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
      pool_info.queueFamilyIndex = queue_family;
      Require(vk_->CreateCommandPool(device, &pool_info, nullptr,
                                     &copy_pool_) == VK_SUCCESS,
              "vkCreateCommandPool failed for XR copies");
    }
    if (copy_command_ == VK_NULL_HANDLE) {
      VkCommandBufferAllocateInfo allocate_info{};
      allocate_info.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
      allocate_info.commandPool = copy_pool_;
      allocate_info.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
      allocate_info.commandBufferCount = 1;
      Require(vk_->AllocateCommandBuffers(device, &allocate_info,
                                          &copy_command_) == VK_SUCCESS,
              "vkAllocateCommandBuffers failed for XR copies");
    }
    if (copy_fence_ == VK_NULL_HANDLE) {
      VkFenceCreateInfo fence_info{};
      fence_info.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
      Require(vk_->CreateFence(device, &fence_info, nullptr, &copy_fence_) ==
                VK_SUCCESS,
              "vkCreateFence failed for XR copies");
    }
    for (auto &slot : async_) {
      if (slot.command == VK_NULL_HANDLE) {
        VkCommandBufferAllocateInfo allocate_info{};
        allocate_info.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
        allocate_info.commandPool = copy_pool_;
        allocate_info.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        allocate_info.commandBufferCount = 1;
        Require(vk_->AllocateCommandBuffers(device, &allocate_info,
                                            &slot.command) == VK_SUCCESS,
                "vkAllocateCommandBuffers failed for XR frame copies");
      }
      if (slot.fence == VK_NULL_HANDLE) {
        VkFenceCreateInfo fence_info{};
        fence_info.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
        Require(vk_->CreateFence(device, &fence_info, nullptr, &slot.fence) ==
                    VK_SUCCESS,
                "vkCreateFence failed for XR frame copies");
      }
    }
    return true;
  } catch (const std::exception& exception) {
    *error = exception.what();
    return false;
  }
}

void OpenXrBackend::DestroyCopyResources() {
  DestroyFxaaLocked();  // callers idle the device first
  mirror_ready_ = VK_NULL_HANDLE;
  mirror_readback_ = {};
  next_async_ = 0;
  if (vk_ == nullptr || vk_device_ == VK_NULL_HANDLE) {
    copy_pool_ = VK_NULL_HANDLE;
    copy_command_ = VK_NULL_HANDLE;
    copy_fence_ = VK_NULL_HANDLE;
    async_ = {};
    return;
  }
  // Callers idle the device first, so no slot is still pending.
  for (auto &slot : async_) {
    if (slot.fence != VK_NULL_HANDLE)
      vk_->DestroyFence(vk_device_, slot.fence, nullptr);
    slot = {};  // command buffers are freed with the pool
  }
  if (copy_fence_ != VK_NULL_HANDLE) {
    vk_->DestroyFence(vk_device_, copy_fence_, nullptr);
    copy_fence_ = VK_NULL_HANDLE;
  }
  if (copy_pool_ != VK_NULL_HANDLE) {
    // Frees copy_command_ as well.
    vk_->DestroyCommandPool(vk_device_, copy_pool_, nullptr);
    copy_pool_ = VK_NULL_HANDLE;
    copy_command_ = VK_NULL_HANDLE;
  }
}

OpenXrBackend::AsyncSubmission *OpenXrBackend::NextAsyncSubmissionLocked() {
  AsyncSubmission &slot = async_[next_async_];
  if (slot.fence == VK_NULL_HANDLE || slot.command == VK_NULL_HANDLE)
    return nullptr;
  if (slot.pending) {
    // Normally signalled frames ago; only a GPU running three frames behind
    // waits here, which is the backpressure it needs.
    const ScopedStageTimer fence_timer(perf::Stage::kCopyFenceWait);
    perf::ProcessCollector().Count(perf::Counter::kFenceWaits);
    if (vk_->WaitForFences(vk_device_, 1, &slot.fence, VK_TRUE,
                           2'000'000'000ULL) != VK_SUCCESS)
      return nullptr;
    slot.pending = false;
  }
  slot.images.clear();
  if (vk_->ResetFences(vk_device_, 1, &slot.fence) != VK_SUCCESS ||
      vk_->ResetCommandBuffer(slot.command, 0) != VK_SUCCESS)
    return nullptr;
  next_async_ = (next_async_ + 1) % async_.size();
  return &slot;
}

VkResult OpenXrBackend::SubmitAsyncLocked(VkQueue queue, AsyncSubmission *slot,
                                          const VkSubmitInfo &submit) {
  VkResult result = VK_SUCCESS;
  {
    const ScopedStageTimer submit_timer(perf::Stage::kCopySubmit);
    result = SubmitHostQueue(vk_->QueueSubmit, vk_device_, queue, 1, &submit,
                             slot->fence);
  }
  perf::ProcessCollector().Count(perf::Counter::kSubmits);
  ++slot->serial;
  slot->pending = result == VK_SUCCESS;
  if (!slot->pending)
    slot->images.clear();
  return result;
}

void OpenXrBackend::WaitAsyncSubmissionsLocked(VkImage image) {
  if (vk_ == nullptr || vk_device_ == VK_NULL_HANDLE)
    return;
  for (auto &slot : async_) {
    if (!slot.pending ||
        (image != VK_NULL_HANDLE &&
         std::find(slot.images.begin(), slot.images.end(), image) ==
             slot.images.end()))
      continue;
    if (vk_->WaitForFences(vk_device_, 1, &slot.fence, VK_TRUE,
                           2'000'000'000ULL) != VK_SUCCESS)
      (void)IdleHostDevice(vk_->DeviceWaitIdle, vk_device_);
    slot.pending = false;
    slot.images.clear();
  }
}

VkSemaphore OpenXrBackend::PresentReadySemaphoreLocked(
    VkSwapchainKHR swapchain, std::uint32_t image_index, PresentStep step) {
  const auto found = desktop_swapchains_.find(swapchain);
  if (found == desktop_swapchains_.end() ||
      image_index >= found->second.images.size())
    return VK_NULL_HANDLE;
  // One per image and step: when the guest acquires an image again, the
  // present that waited on its semaphore has finished with it. The mirror and
  // the prepare step never share one, because the overlay between them may
  // wait on the mirror's from another queue.
  auto &ready = found->second.ready;
  ready.resize(found->second.images.size() * 2, VK_NULL_HANDLE);
  VkSemaphore &semaphore =
      ready[image_index * 2 + (step == PresentStep::kPrepare ? 1 : 0)];
  if (semaphore == VK_NULL_HANDLE) {
    VkSemaphoreCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
    if (vk_->CreateSemaphore(vk_device_, &info, nullptr, &semaphore) !=
        VK_SUCCESS)
      semaphore = VK_NULL_HANDLE;
  }
  return semaphore;
}

void OpenXrBackend::DestroyRetiredSemaphoresLocked() {
  if (retired_semaphores_.empty())
    return;
  if (vk_ != nullptr && vk_device_ != VK_NULL_HANDLE) {
    (void)IdleHostDevice(vk_->DeviceWaitIdle, vk_device_);
    for (const VkSemaphore semaphore : retired_semaphores_)
      vk_->DestroySemaphore(vk_device_, semaphore, nullptr);
  }
  retired_semaphores_.clear();
}

bool OpenXrBackend::CopyEyesIntoSwapchains(VkQueue queue) {
  std::string error;
  const auto family = queue_families_.find(queue);
  if (family == queue_families_.end() || family->second != vk_queue_family_)
    return false;
  if (!EnsureCopyResources(vk_device_, vk_queue_family_, &error)) {
    Log("  [vr-backend] copy resources unavailable: %s\n", error.c_str());
    return false;
  }
  // Both eyes must match their swapchain extents; a mismatch is a hard skip
  // of the whole batched submission, never a half-copied frame.
  const VkImage source[2] = {eyes_[0].image, eyes_[1].image};
  for (int eye = 0; eye < 2; ++eye) {
    const EyeSwapchain& swapchain = eye_swapchains_[eye];
    if (!swapchain.image_acquired || swapchain.images.empty() ||
        swapchain.acquired_index >= swapchain.images.size()) {
      return false;
    }
    if (eyes_[eye].width != swapchain.width ||
        eyes_[eye].height != swapchain.height) {
      Log("  [vr-backend] eye%d extent %ux%u does not match swapchain %ux%u\n",
          eye, eyes_[eye].width, eyes_[eye].height, swapchain.width,
          swapchain.height);
      return false;
    }
  }
  const VkImage destination[2] = {
      eye_swapchains_[0].images[eye_swapchains_[0].acquired_index],
      eye_swapchains_[1].images[eye_swapchains_[1].acquired_index]};
  // Publish the last readback before its staging is resized or overwritten.
  PublishMirrorReadbackLocked();
  EnsureMirrorForExtent(eyes_[0].width, eyes_[0].height);

  // Before taking a slot: rebinding an eye waits for every pending one.
  // SMAA builds on FXAA's targets and falls back to FXAA when it cannot run.
  const bool filtered = PrepareFxaaLocked();
  const bool smaa = filtered && AntiAliasingMode() == AntiAliasing::kSmaa &&
                    PrepareSmaaLocked();
  if (filtered) {
    static bool logged = false;
    if (!logged) {
      logged = true;
      Log("  [vr-backend] %s anti-aliasing on (%ux%u per eye)\n",
          smaa ? "SMAA" : "FXAA", eye_swapchains_[0].width,
          eye_swapchains_[0].height);
    }
  }
  AsyncSubmission *const slot = NextAsyncSubmissionLocked();
  if (slot == nullptr) {
    (void)IdleHostDevice(vk_->DeviceWaitIdle, vk_device_);
    throw std::runtime_error("XR copy fence wait failed");
  }
  const VkCommandBuffer command = slot->command;
  VkCommandBufferBeginInfo begin{};
  begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
  begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
  if (vk_->BeginCommandBuffer(command, &begin) != VK_SUCCESS) {
    return false;
  }

  if (filtered)
    RecordFilteredEyesLocked(command, smaa);
  else
    RecordEyeCopiesLocked(command, source, destination);

  if (vk_->EndCommandBuffer(command) != VK_SUCCESS) {
    return false;
  }
  VkSubmitInfo submit{};
  submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
  submit.commandBufferCount = 1;
  submit.pCommandBuffers = &command;
  // The present dependencies were consumed earlier on this queue, so the
  // copy runs after the guest's eye passes without the CPU waiting for them.
  // xrReleaseSwapchainImage only needs the copy submitted to this queue.
  // NoteDestroyImage waits for this slot before the guest frees a source.
  slot->images = {source[0], source[1], destination[0], destination[1]};
  if (SubmitAsyncLocked(queue, slot, submit) != VK_SUCCESS) {
    return false;
  }
  if (mirror_.enabled())
    mirror_readback_ = {slot,           slot->serial,    published_pose_.frame,
                        eyes_[0].format, eyes_[0].width, eyes_[0].height};
  return true;
}

void OpenXrBackend::RecordEyeCopiesLocked(VkCommandBuffer command,
                                          const VkImage source[2],
                                          const VkImage destination[2]) {
  // Phase 1: transition both sources to TRANSFER_SRC and both swapchain
  // destinations to TRANSFER_DST in one barrier batch.
  std::array<VkImageMemoryBarrier, 4> prepare{};
  for (int eye = 0; eye < 2; ++eye) {
    VkImageMemoryBarrier& source_barrier = prepare[eye];
    source_barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    source_barrier.srcAccessMask =
        VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    source_barrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    source_barrier.oldLayout = eyes_[eye].final_layout;
    source_barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    source_barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    source_barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    source_barrier.image = source[eye];
    source_barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};

    VkImageMemoryBarrier& destination_barrier = prepare[2 + eye];
    destination_barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    destination_barrier.srcAccessMask = 0;
    destination_barrier.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    destination_barrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    destination_barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    destination_barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    destination_barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    destination_barrier.image = destination[eye];
    destination_barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0,
                                            1};
  }
  vk_->CmdPipelineBarrier(command, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                          VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0,
                          nullptr, static_cast<std::uint32_t>(prepare.size()),
                          prepare.data());

  // Phase 2: both eye copies (plus the mirror readbacks when enabled) in one
  // recording.
  const VkImageSubresourceLayers subresource{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0,
                                             1};
  for (int eye = 0; eye < 2; ++eye) {
    const EyeBinding& binding = eyes_[eye];
    const EyeSwapchain& swapchain = eye_swapchains_[eye];
    if (FormatIsCopyCompatible(binding.format, swapchain.format)) {
      VkImageCopy region{};
      region.srcSubresource = subresource;
      region.dstSubresource = subresource;
      region.extent = {binding.width, binding.height, 1};
      vk_->CmdCopyImage(command, source[eye],
                        VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, destination[eye],
                        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
    } else {
      static bool warned_reencode = false;
      if (!warned_reencode && PreferSrgbSwapchain(runtime_name_) &&
          swapchain.format != LinearTwin(swapchain.format) &&
          binding.format == LinearTwin(binding.format)) {
        warned_reencode = true;
        Log("  [vr-backend] WARNING: eye format %d -> sRGB swapchain %d needs "
            "a channel swap, so the blit re-encodes gamma\n",
            static_cast<int>(binding.format),
            static_cast<int>(swapchain.format));
      }
      VkImageBlit region{};
      region.srcSubresource = subresource;
      region.dstSubresource = subresource;
      region.srcOffsets[1] = {static_cast<std::int32_t>(binding.width),
                              static_cast<std::int32_t>(binding.height), 1};
      region.dstOffsets[1] = region.srcOffsets[1];
      vk_->CmdBlitImage(command, source[eye],
                        VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, destination[eye],
                        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region,
                        VK_FILTER_NEAREST);
    }
    if (mirror_.enabled()) {
      // Reads the source while it is already TRANSFER_SRC; the restore
      // barrier below returns it to the guest's final layout afterwards.
      mirror_.RecordEyeCopy(MirrorProcs(), command, eye, source[eye],
                            binding.final_layout, binding.width,
                            binding.height);
    }
  }

  // Phase 3: restore the eye images to their render-pass final layouts and
  // leave the swapchain images as color attachments for the compositor.
  std::array<VkImageMemoryBarrier, 4> finish{};
  for (int eye = 0; eye < 2; ++eye) {
    VkImageMemoryBarrier& restore_source = finish[eye];
    restore_source.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    restore_source.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    restore_source.dstAccessMask =
        VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    restore_source.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    restore_source.newLayout = eyes_[eye].final_layout;
    restore_source.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    restore_source.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    restore_source.image = source[eye];
    restore_source.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};

    VkImageMemoryBarrier& finish_destination = finish[2 + eye];
    finish_destination.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    finish_destination.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    finish_destination.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    finish_destination.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    finish_destination.newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    finish_destination.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    finish_destination.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    finish_destination.image = destination[eye];
    finish_destination.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0,
                                           1};
  }
  vk_->CmdPipelineBarrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT,
                          VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0,
                          nullptr, static_cast<std::uint32_t>(finish.size()),
                          finish.data());
}

OpenXrBackend::AntiAliasing OpenXrBackend::AntiAliasingMode() const {
  static const AntiAliasing mode = [] {
    const std::string name = EnvString("MOCKTAIL_VR_ANTI_ALIASING", "fxaa");
    if (name == "fxaa")
      return AntiAliasing::kFxaa;
    if (name == "smaa")
      return AntiAliasing::kSmaa;
    if (name != "off")
      Log("  [vr-backend] unknown MOCKTAIL_VR_ANTI_ALIASING '%s'; using off\n",
          name.c_str());
    return AntiAliasing::kOff;
  }();
  return graphics_api_ == VrGraphicsApi::kVulkan ? mode : AntiAliasing::kOff;
}

// One fullscreen triangle, no vertex input, no blending; viewport and scissor
// are set per draw.
bool OpenXrBackend::CreateFullscreenPipelineLocked(VkShaderModule vertex,
                                                   VkShaderModule fragment,
                                                   VkPipelineLayout layout,
                                                   VkRenderPass render_pass,
                                                   VkPipeline *pipeline) {
  VkPipelineShaderStageCreateInfo stages[2]{};
  stages[0].sType = stages[1].sType =
      VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
  stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
  stages[0].module = vertex;
  stages[0].pName = "main";
  stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
  stages[1].module = fragment;
  stages[1].pName = "main";
  VkPipelineVertexInputStateCreateInfo vertex_input{};
  vertex_input.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
  VkPipelineInputAssemblyStateCreateInfo assembly{};
  assembly.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
  assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
  VkPipelineViewportStateCreateInfo viewport{};
  viewport.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
  viewport.viewportCount = viewport.scissorCount = 1;
  VkPipelineRasterizationStateCreateInfo raster{};
  raster.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
  raster.polygonMode = VK_POLYGON_MODE_FILL;
  raster.cullMode = VK_CULL_MODE_NONE;
  raster.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
  raster.lineWidth = 1.0f;
  VkPipelineMultisampleStateCreateInfo multisample{};
  multisample.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
  multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
  VkPipelineColorBlendAttachmentState blend{};
  blend.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                         VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
  VkPipelineColorBlendStateCreateInfo color{};
  color.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
  color.attachmentCount = 1;
  color.pAttachments = &blend;
  const VkDynamicState dynamic_states[2] = {VK_DYNAMIC_STATE_VIEWPORT,
                                            VK_DYNAMIC_STATE_SCISSOR};
  VkPipelineDynamicStateCreateInfo dynamic{};
  dynamic.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
  dynamic.dynamicStateCount = 2;
  dynamic.pDynamicStates = dynamic_states;
  VkGraphicsPipelineCreateInfo info{};
  info.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
  info.stageCount = 2;
  info.pStages = stages;
  info.pVertexInputState = &vertex_input;
  info.pInputAssemblyState = &assembly;
  info.pViewportState = &viewport;
  info.pRasterizationState = &raster;
  info.pMultisampleState = &multisample;
  info.pColorBlendState = &color;
  info.pDynamicState = &dynamic;
  info.layout = layout;
  info.renderPass = render_pass;
  if (vk_->CreateGraphicsPipelines(vk_device_, VK_NULL_HANDLE, 1, &info,
                                   nullptr, pipeline) != VK_SUCCESS) {
    *pipeline = VK_NULL_HANDLE;
    return false;
  }
  return true;
}

bool OpenXrBackend::CreateFxaaPipelineLocked(VkFormat target_format) {
  const auto module = [&](const std::uint32_t *words, std::size_t bytes,
                          VkShaderModule *out) {
    VkShaderModuleCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    info.codeSize = bytes;
    info.pCode = words;
    return vk_->CreateShaderModule(vk_device_, &info, nullptr, out) ==
           VK_SUCCESS;
  };
  if (fxaa_.vertex == VK_NULL_HANDLE &&
      !module(kFullscreenVertexSpirv, sizeof(kFullscreenVertexSpirv),
              &fxaa_.vertex))
    return false;
  if (fxaa_.fragment == VK_NULL_HANDLE &&
      !module(kFxaaFragmentSpirv, sizeof(kFxaaFragmentSpirv), &fxaa_.fragment))
    return false;
  if (fxaa_.sampler == VK_NULL_HANDLE) {
    VkSamplerCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    info.magFilter = info.minFilter = VK_FILTER_LINEAR;
    info.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    info.addressModeU = info.addressModeV = info.addressModeW =
        VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    if (vk_->CreateSampler(vk_device_, &info, nullptr, &fxaa_.sampler) !=
        VK_SUCCESS)
      return false;
  }
  if (fxaa_.set_layout == VK_NULL_HANDLE) {
    VkDescriptorSetLayoutBinding binding{};
    binding.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    binding.descriptorCount = 1;
    binding.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    binding.pImmutableSamplers = &fxaa_.sampler;
    VkDescriptorSetLayoutCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    info.bindingCount = 1;
    info.pBindings = &binding;
    if (vk_->CreateDescriptorSetLayout(vk_device_, &info, nullptr,
                                       &fxaa_.set_layout) != VK_SUCCESS)
      return false;
  }
  if (fxaa_.pool == VK_NULL_HANDLE) {
    VkDescriptorPoolSize size{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 2};
    VkDescriptorPoolCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    info.maxSets = 2;
    info.poolSizeCount = 1;
    info.pPoolSizes = &size;
    if (vk_->CreateDescriptorPool(vk_device_, &info, nullptr, &fxaa_.pool) !=
        VK_SUCCESS)
      return false;
    const VkDescriptorSetLayout layouts[2] = {fxaa_.set_layout,
                                              fxaa_.set_layout};
    VkDescriptorSetAllocateInfo allocate{};
    allocate.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    allocate.descriptorPool = fxaa_.pool;
    allocate.descriptorSetCount = 2;
    allocate.pSetLayouts = layouts;
    if (vk_->AllocateDescriptorSets(vk_device_, &allocate, fxaa_.sets) !=
        VK_SUCCESS)
      return false;
  }
  if (fxaa_.layout == VK_NULL_HANDLE) {
    VkPushConstantRange range{VK_SHADER_STAGE_FRAGMENT_BIT, 0,
                              3 * sizeof(std::uint32_t)};
    VkPipelineLayoutCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    info.setLayoutCount = 1;
    info.pSetLayouts = &fxaa_.set_layout;
    info.pushConstantRangeCount = 1;
    info.pPushConstantRanges = &range;
    if (vk_->CreatePipelineLayout(vk_device_, &info, nullptr, &fxaa_.layout) !=
        VK_SUCCESS)
      return false;
  }
  if (fxaa_.target_format == target_format && fxaa_.pipeline != VK_NULL_HANDLE)
    return true;
  if (fxaa_.pipeline != VK_NULL_HANDLE)
    vk_->DestroyPipeline(vk_device_, fxaa_.pipeline, nullptr);
  if (fxaa_.render_pass != VK_NULL_HANDLE)
    vk_->DestroyRenderPass(vk_device_, fxaa_.render_pass, nullptr);
  fxaa_.pipeline = VK_NULL_HANDLE;
  fxaa_.render_pass = VK_NULL_HANDLE;
  fxaa_.target_format = VK_FORMAT_UNDEFINED;

  // The swapchain image arrives (and stays) a color attachment; every pixel
  // is overwritten, so its old contents are never loaded.
  VkAttachmentDescription attachment{};
  attachment.format = target_format;
  attachment.samples = VK_SAMPLE_COUNT_1_BIT;
  attachment.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
  attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
  attachment.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
  attachment.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
  attachment.initialLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
  attachment.finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
  VkAttachmentReference reference{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
  VkSubpassDescription subpass{};
  subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
  subpass.colorAttachmentCount = 1;
  subpass.pColorAttachments = &reference;
  VkRenderPassCreateInfo pass{};
  pass.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
  pass.attachmentCount = 1;
  pass.pAttachments = &attachment;
  pass.subpassCount = 1;
  pass.pSubpasses = &subpass;
  if (vk_->CreateRenderPass(vk_device_, &pass, nullptr, &fxaa_.render_pass) !=
      VK_SUCCESS)
    return false;

  if (!CreateFullscreenPipelineLocked(fxaa_.vertex, fxaa_.fragment,
                                      fxaa_.layout, fxaa_.render_pass,
                                      &fxaa_.pipeline))
    return false;
  fxaa_.target_format = target_format;
  return true;
}

bool OpenXrBackend::PrepareFxaaLocked() {
  if (AntiAliasingMode() == AntiAliasing::kOff || fxaa_.failed ||
      vk_ == nullptr)
    return false;
  // Sampling needs SAMPLED usage on the guest's eye images.
  for (int eye = 0; eye < 2; ++eye) {
    const auto record = images_.find(eyes_[eye].image);
    if (record == images_.end() ||
        !(record->second.usage & VK_IMAGE_USAGE_SAMPLED_BIT))
      return false;
  }
  const auto fail = [this](const char *what) {
    fxaa_.failed = true;
    Log("  [vr-backend] anti-aliasing unavailable (%s); copying the eyes "
        "without it\n",
        what);
    return false;
  };
  const VkFormat target_format = eye_swapchains_[0].format;
  if (fxaa_.target_format != target_format) {
    // Framebuffers name the old render pass; pending draws use both.
    WaitAsyncSubmissionsLocked(VK_NULL_HANDLE);
    DestroyFxaaTargetsLocked();
  }
  if (!CreateFxaaPipelineLocked(target_format))
    return fail("pipeline");
  for (int eye = 0; eye < 2; ++eye) {
    const EyeSwapchain &swapchain = eye_swapchains_[eye];
    auto &views = fxaa_.target_views[eye];
    auto &framebuffers = fxaa_.framebuffers[eye];
    if (framebuffers.size() == swapchain.images.size())
      continue;
    for (std::size_t i = framebuffers.size(); i < swapchain.images.size(); ++i) {
      VkImageViewCreateInfo view{};
      view.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
      view.image = swapchain.images[i];
      view.viewType = VK_IMAGE_VIEW_TYPE_2D;
      view.format = swapchain.format;
      view.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
      VkImageView target = VK_NULL_HANDLE;
      if (vk_->CreateImageView(vk_device_, &view, nullptr, &target) !=
          VK_SUCCESS)
        return fail("swapchain view");
      views.push_back(target);
      VkFramebufferCreateInfo info{};
      info.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
      info.renderPass = fxaa_.render_pass;
      info.attachmentCount = 1;
      info.pAttachments = &target;
      info.width = swapchain.width;
      info.height = swapchain.height;
      info.layers = 1;
      VkFramebuffer framebuffer = VK_NULL_HANDLE;
      if (vk_->CreateFramebuffer(vk_device_, &info, nullptr, &framebuffer) !=
          VK_SUCCESS)
        return fail("framebuffer");
      framebuffers.push_back(framebuffer);
    }
  }
  for (int eye = 0; eye < 2; ++eye) {
    if (fxaa_.sources[eye] == eyes_[eye].image &&
        fxaa_.source_views[eye] != VK_NULL_HANDLE)
      continue;
    // A set must not change while a pending draw reads it. Eyes rebind
    // rarely (Roblox recreated its eye targets), so waiting here is cheap.
    WaitAsyncSubmissionsLocked(VK_NULL_HANDLE);
    if (fxaa_.source_views[eye] != VK_NULL_HANDLE)
      vk_->DestroyImageView(vk_device_, fxaa_.source_views[eye], nullptr);
    fxaa_.source_views[eye] = VK_NULL_HANDLE;
    fxaa_.sources[eye] = VK_NULL_HANDLE;
    VkImageViewCreateInfo view{};
    view.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    view.image = eyes_[eye].image;
    view.viewType = VK_IMAGE_VIEW_TYPE_2D;
    view.format = eyes_[eye].format;
    view.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    if (vk_->CreateImageView(vk_device_, &view, nullptr,
                             &fxaa_.source_views[eye]) != VK_SUCCESS) {
      fxaa_.source_views[eye] = VK_NULL_HANDLE;
      return fail("eye view");
    }
    fxaa_.sources[eye] = eyes_[eye].image;
    VkDescriptorImageInfo image{};
    image.imageView = fxaa_.source_views[eye];
    image.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    VkWriteDescriptorSet write{};
    write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    write.dstSet = fxaa_.sets[eye];
    write.descriptorCount = 1;
    write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    write.pImageInfo = &image;
    vk_->UpdateDescriptorSets(vk_device_, 1, &write, 0, nullptr);
  }
  return true;
}

void OpenXrBackend::RecordFilteredEyesLocked(VkCommandBuffer command,
                                             bool smaa) {
  const auto barrier = [&](VkImage image, VkImageLayout from, VkImageLayout to,
                           VkAccessFlags src_access, VkAccessFlags dst_access,
                           VkPipelineStageFlags src_stage,
                           VkPipelineStageFlags dst_stage) {
    VkImageMemoryBarrier b{};
    b.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    b.srcAccessMask = src_access;
    b.dstAccessMask = dst_access;
    b.oldLayout = from;
    b.newLayout = to;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = image;
    b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vk_->CmdPipelineBarrier(command, src_stage, dst_stage, 0, 0, nullptr, 0,
                            nullptr, 1, &b);
  };
  const bool linearize = eye_swapchains_[0].format == VK_FORMAT_R8G8B8A8_SRGB ||
                         eye_swapchains_[0].format == VK_FORMAT_B8G8R8A8_SRGB;
  for (int eye = 0; eye < 2; ++eye) {
    const EyeBinding &binding = eyes_[eye];
    const EyeSwapchain &swapchain = eye_swapchains_[eye];
    barrier(binding.image, binding.final_layout,
            VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
            VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
            VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
            VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
    barrier(swapchain.images[swapchain.acquired_index],
            VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
            0, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
            VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
            VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
    // One fullscreen draw into `framebuffer`; the attachment is cleared when
    // the render pass clears.
    const auto draw = [&](VkRenderPass render_pass, VkFramebuffer framebuffer,
                          VkPipeline pipeline, VkPipelineLayout layout,
                          VkDescriptorSet set, VkShaderStageFlags push_stages,
                          const void *push, std::uint32_t push_size) {
      const VkClearValue clear{};
      VkRenderPassBeginInfo begin{};
      begin.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
      begin.renderPass = render_pass;
      begin.framebuffer = framebuffer;
      begin.renderArea.extent = {swapchain.width, swapchain.height};
      begin.clearValueCount = 1;
      begin.pClearValues = &clear;
      vk_->CmdBeginRenderPass(command, &begin, VK_SUBPASS_CONTENTS_INLINE);
      vk_->CmdBindPipeline(command, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
      vk_->CmdBindDescriptorSets(command, VK_PIPELINE_BIND_POINT_GRAPHICS,
                                 layout, 0, 1, &set, 0, nullptr);
      const VkViewport viewport{0.f, 0.f, float(swapchain.width),
                                float(swapchain.height), 0.f, 1.f};
      const VkRect2D scissor{{0, 0}, {swapchain.width, swapchain.height}};
      vk_->CmdSetViewport(command, 0, 1, &viewport);
      vk_->CmdSetScissor(command, 0, 1, &scissor);
      vk_->CmdPushConstants(command, layout, push_stages, 0, push_size, push);
      vk_->CmdDraw(command, 3, 1, 0, 0);
      vk_->CmdEndRenderPass(command);
    };
    const VkFramebuffer target =
        fxaa_.framebuffers[eye][swapchain.acquired_index];
    if (smaa) {
      struct {
        float metrics[4];
        std::uint32_t linearize;
      } push{{1.f / float(binding.width), 1.f / float(binding.height),
              float(binding.width), float(binding.height)},
             linearize ? 1u : 0u};
      constexpr VkShaderStageFlags stages =
          VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
      draw(smaa_.edges.render_pass, smaa_.edge_framebuffers[eye],
           smaa_.edges.pipeline, smaa_.edges.layout, smaa_.edges.sets[eye],
           stages, &push, sizeof(push));
      draw(smaa_.weights.render_pass, smaa_.weight_framebuffers[eye],
           smaa_.weights.pipeline, smaa_.weights.layout,
           smaa_.weights.sets[eye], stages, &push, sizeof(push));
      draw(fxaa_.render_pass, target, smaa_.blend.pipeline,
           smaa_.blend.layout, smaa_.blend.sets[eye], stages, &push,
           sizeof(push));
    } else {
      struct {
        float texel[2];
        std::uint32_t linearize;
      } push{{1.f / float(binding.width), 1.f / float(binding.height)},
             linearize ? 1u : 0u};
      draw(fxaa_.render_pass, target, fxaa_.pipeline, fxaa_.layout,
           fxaa_.sets[eye], VK_SHADER_STAGE_FRAGMENT_BIT, &push, sizeof(push));
    }
    VkImageLayout layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    VkAccessFlags access = VK_ACCESS_SHADER_READ_BIT;
    VkPipelineStageFlags stage = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
    if (mirror_.enabled()) {
      // The shared-memory mirror still reads the guest's own pixels.
      barrier(binding.image, layout, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
              access, VK_ACCESS_TRANSFER_READ_BIT, stage,
              VK_PIPELINE_STAGE_TRANSFER_BIT);
      mirror_.RecordEyeCopy(MirrorProcs(), command, eye, binding.image,
                            binding.final_layout, binding.width,
                            binding.height);
      layout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
      access = VK_ACCESS_TRANSFER_READ_BIT;
      stage = VK_PIPELINE_STAGE_TRANSFER_BIT;
    }
    // Back to the guest's layout before its next frame renders into it.
    barrier(binding.image, layout, binding.final_layout, access,
            VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT, stage,
            VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);
  }
}

bool OpenXrBackend::CreateSmaaImageLocked(VkFormat format, std::uint32_t width,
                                          std::uint32_t height,
                                          VkImageUsageFlags usage,
                                          SmaaImage *out) {
  VkImageCreateInfo info{};
  info.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
  info.imageType = VK_IMAGE_TYPE_2D;
  info.format = format;
  info.extent = {width, height, 1};
  info.mipLevels = info.arrayLayers = 1;
  info.samples = VK_SAMPLE_COUNT_1_BIT;
  info.tiling = VK_IMAGE_TILING_OPTIMAL;
  info.usage = usage;
  info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  if (vk_->CreateImage(vk_device_, &info, nullptr, &out->image) != VK_SUCCESS) {
    out->image = VK_NULL_HANDLE;
    return false;
  }
  VkMemoryRequirements requirements{};
  vk_->GetImageMemoryRequirements(vk_device_, out->image, &requirements);
  VkPhysicalDeviceMemoryProperties properties{};
  vk_->GetPhysicalDeviceMemoryProperties(vk_physical_device_, &properties);
  std::uint32_t type = UINT32_MAX;
  for (const bool local : {true, false}) {
    for (std::uint32_t t = 0; t < properties.memoryTypeCount && type == UINT32_MAX;
         ++t) {
      if ((requirements.memoryTypeBits & (1u << t)) &&
          (!local || (properties.memoryTypes[t].propertyFlags &
                      VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)))
        type = t;
    }
  }
  VkMemoryAllocateInfo allocation{};
  allocation.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
  allocation.allocationSize = requirements.size;
  allocation.memoryTypeIndex = type;
  if (type == UINT32_MAX ||
      vk_->AllocateMemory(vk_device_, &allocation, nullptr, &out->memory) !=
          VK_SUCCESS) {
    out->memory = VK_NULL_HANDLE;
    return false;
  }
  if (vk_->BindImageMemory(vk_device_, out->image, out->memory, 0) !=
      VK_SUCCESS)
    return false;
  VkImageViewCreateInfo view{};
  view.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
  view.image = out->image;
  view.viewType = VK_IMAGE_VIEW_TYPE_2D;
  view.format = format;
  view.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
  if (vk_->CreateImageView(vk_device_, &view, nullptr, &out->view) !=
      VK_SUCCESS) {
    out->view = VK_NULL_HANDLE;
    return false;
  }
  return true;
}

void OpenXrBackend::DestroySmaaImageLocked(SmaaImage *image) {
  if (vk_ != nullptr && vk_device_ != VK_NULL_HANDLE) {
    if (image->view) vk_->DestroyImageView(vk_device_, image->view, nullptr);
    if (image->image) vk_->DestroyImage(vk_device_, image->image, nullptr);
    if (image->memory) vk_->FreeMemory(vk_device_, image->memory, nullptr);
  }
  *image = {};
}

// Once per device: copies a lookup table into its image and waits for it.
bool OpenXrBackend::UploadSmaaLookupLocked(SmaaImage *image,
                                           std::uint32_t width,
                                           std::uint32_t height,
                                           const void *bytes,
                                           std::size_t size) {
  VkBuffer staging = VK_NULL_HANDLE;
  VkDeviceMemory memory = VK_NULL_HANDLE;
  const auto release = [&] {
    if (staging) vk_->DestroyBuffer(vk_device_, staging, nullptr);
    if (memory) vk_->FreeMemory(vk_device_, memory, nullptr);
  };
  VkBufferCreateInfo buffer{};
  buffer.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
  buffer.size = size;
  buffer.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
  if (vk_->CreateBuffer(vk_device_, &buffer, nullptr, &staging) != VK_SUCCESS)
    return false;
  VkMemoryRequirements requirements{};
  vk_->GetBufferMemoryRequirements(vk_device_, staging, &requirements);
  VkPhysicalDeviceMemoryProperties properties{};
  vk_->GetPhysicalDeviceMemoryProperties(vk_physical_device_, &properties);
  const auto flags =
      VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
  std::uint32_t type = UINT32_MAX;
  for (std::uint32_t t = 0; t < properties.memoryTypeCount; ++t)
    if ((requirements.memoryTypeBits & (1u << t)) &&
        (properties.memoryTypes[t].propertyFlags & flags) == flags) {
      type = t;
      break;
    }
  VkMemoryAllocateInfo allocation{};
  allocation.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
  allocation.allocationSize = requirements.size;
  allocation.memoryTypeIndex = type;
  void *mapped = nullptr;
  if (type == UINT32_MAX ||
      vk_->AllocateMemory(vk_device_, &allocation, nullptr, &memory) !=
          VK_SUCCESS ||
      vk_->BindBufferMemory(vk_device_, staging, memory, 0) != VK_SUCCESS ||
      vk_->MapMemory(vk_device_, memory, 0, size, 0, &mapped) != VK_SUCCESS) {
    release();
    return false;
  }
  std::memcpy(mapped, bytes, size);
  vk_->UnmapMemory(vk_device_, memory);

  VkCommandBufferBeginInfo begin{};
  begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
  begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
  if (vk_->ResetCommandBuffer(copy_command_, 0) != VK_SUCCESS ||
      vk_->BeginCommandBuffer(copy_command_, &begin) != VK_SUCCESS) {
    release();
    return false;
  }
  VkImageMemoryBarrier barrier{};
  barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
  barrier.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
  barrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
  barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex =
      VK_QUEUE_FAMILY_IGNORED;
  barrier.image = image->image;
  barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
  vk_->CmdPipelineBarrier(copy_command_, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                          VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0,
                          nullptr, 1, &barrier);
  VkBufferImageCopy region{};
  region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
  region.imageExtent = {width, height, 1};
  vk_->CmdCopyBufferToImage(copy_command_, staging, image->image,
                            VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
  barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
  barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
  barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
  barrier.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
  vk_->CmdPipelineBarrier(copy_command_, VK_PIPELINE_STAGE_TRANSFER_BIT,
                          VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, nullptr,
                          0, nullptr, 1, &barrier);
  VkSubmitInfo submit{};
  submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
  submit.commandBufferCount = 1;
  submit.pCommandBuffers = &copy_command_;
  const bool uploaded =
      vk_->EndCommandBuffer(copy_command_) == VK_SUCCESS &&
      vk_->ResetFences(vk_device_, 1, &copy_fence_) == VK_SUCCESS &&
      SubmitHostQueue(vk_->QueueSubmit, vk_device_, vk_graphics_queue_, 1,
                      &submit, copy_fence_) == VK_SUCCESS &&
      vk_->WaitForFences(vk_device_, 1, &copy_fence_, VK_TRUE,
                         2'000'000'000ULL) == VK_SUCCESS;
  if (!uploaded)
    (void)IdleHostDevice(vk_->DeviceWaitIdle, vk_device_);
  release();
  return uploaded;
}

bool OpenXrBackend::CreateSmaaPipelinesLocked() {
  if (smaa_.blend.pipeline != VK_NULL_HANDLE &&
      smaa_.target_format == fxaa_.target_format)
    return true;
  if (smaa_.modules.empty()) {
    const std::pair<const std::uint32_t *, std::size_t> sources[] = {
        {kSmaaEdgesVertexSpirv, sizeof(kSmaaEdgesVertexSpirv)},
        {kSmaaEdgesFragmentSpirv, sizeof(kSmaaEdgesFragmentSpirv)},
        {kSmaaWeightsVertexSpirv, sizeof(kSmaaWeightsVertexSpirv)},
        {kSmaaWeightsFragmentSpirv, sizeof(kSmaaWeightsFragmentSpirv)},
        {kSmaaBlendVertexSpirv, sizeof(kSmaaBlendVertexSpirv)},
        {kSmaaBlendFragmentSpirv, sizeof(kSmaaBlendFragmentSpirv)}};
    for (const auto &[words, bytes] : sources) {
      VkShaderModuleCreateInfo info{};
      info.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
      info.codeSize = bytes;
      info.pCode = words;
      VkShaderModule module = VK_NULL_HANDLE;
      if (vk_->CreateShaderModule(vk_device_, &info, nullptr, &module) !=
          VK_SUCCESS)
        return false;
      smaa_.modules.push_back(module);
    }
  }
  if (smaa_.pool == VK_NULL_HANDLE) {
    // Per eye: 1 edge input, 3 weight inputs, 2 blend inputs.
    VkDescriptorPoolSize size{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 12};
    VkDescriptorPoolCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    info.maxSets = 6;
    info.poolSizeCount = 1;
    info.pPoolSizes = &size;
    if (vk_->CreateDescriptorPool(vk_device_, &info, nullptr, &smaa_.pool) !=
        VK_SUCCESS)
      return false;
  }
  const VkSampler samplers[3] = {fxaa_.sampler, fxaa_.sampler, fxaa_.sampler};
  const auto make_layout = [&](SmaaPass *pass, std::uint32_t inputs) {
    if (pass->layout != VK_NULL_HANDLE)
      return true;
    VkDescriptorSetLayoutBinding bindings[3]{};
    for (std::uint32_t i = 0; i < inputs; ++i) {
      bindings[i].binding = i;
      bindings[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
      bindings[i].descriptorCount = 1;
      bindings[i].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
      bindings[i].pImmutableSamplers = &samplers[i];
    }
    VkDescriptorSetLayoutCreateInfo set_info{};
    set_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    set_info.bindingCount = inputs;
    set_info.pBindings = bindings;
    if (vk_->CreateDescriptorSetLayout(vk_device_, &set_info, nullptr,
                                       &pass->set_layout) != VK_SUCCESS)
      return false;
    const VkDescriptorSetLayout layouts[2] = {pass->set_layout,
                                              pass->set_layout};
    VkDescriptorSetAllocateInfo allocate{};
    allocate.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    allocate.descriptorPool = smaa_.pool;
    allocate.descriptorSetCount = 2;
    allocate.pSetLayouts = layouts;
    if (vk_->AllocateDescriptorSets(vk_device_, &allocate, pass->sets) !=
        VK_SUCCESS)
      return false;
    // metrics (vec4) and linearize (uint), read by both stages.
    VkPushConstantRange range{
        VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0,
        5 * sizeof(std::uint32_t)};
    VkPipelineLayoutCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    info.setLayoutCount = 1;
    info.pSetLayouts = &pass->set_layout;
    info.pushConstantRangeCount = 1;
    info.pPushConstantRanges = &range;
    return vk_->CreatePipelineLayout(vk_device_, &info, nullptr,
                                     &pass->layout) == VK_SUCCESS;
  };
  if (!make_layout(&smaa_.edges, 1) || !make_layout(&smaa_.weights, 3) ||
      !make_layout(&smaa_.blend, 2))
    return false;
  // The edge and weight images are cleared, written, then read by the next
  // pass. The incoming dependency also orders the clear after last frame's
  // reads of the same image.
  const auto make_pass = [&](SmaaPass *pass, VkFormat format) {
    if (pass->render_pass != VK_NULL_HANDLE)
      return true;
    VkAttachmentDescription attachment{};
    attachment.format = format;
    attachment.samples = VK_SAMPLE_COUNT_1_BIT;
    attachment.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    attachment.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    attachment.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    attachment.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    attachment.finalLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    VkAttachmentReference reference{0,
                                    VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkSubpassDescription subpass{};
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount = 1;
    subpass.pColorAttachments = &reference;
    VkSubpassDependency dependencies[2]{};
    dependencies[0].srcSubpass = VK_SUBPASS_EXTERNAL;
    dependencies[0].dstSubpass = 0;
    dependencies[0].srcStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
    dependencies[0].dstStageMask =
        VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    dependencies[0].dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    dependencies[1].srcSubpass = 0;
    dependencies[1].dstSubpass = VK_SUBPASS_EXTERNAL;
    dependencies[1].srcStageMask =
        VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    dependencies[1].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    dependencies[1].dstStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
    dependencies[1].dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    VkRenderPassCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
    info.attachmentCount = 1;
    info.pAttachments = &attachment;
    info.subpassCount = 1;
    info.pSubpasses = &subpass;
    info.dependencyCount = 2;
    info.pDependencies = dependencies;
    return vk_->CreateRenderPass(vk_device_, &info, nullptr,
                                 &pass->render_pass) == VK_SUCCESS;
  };
  if (!make_pass(&smaa_.edges, VK_FORMAT_R8G8_UNORM) ||
      !make_pass(&smaa_.weights, VK_FORMAT_R8G8B8A8_UNORM))
    return false;
  if (smaa_.edges.pipeline == VK_NULL_HANDLE &&
      !CreateFullscreenPipelineLocked(smaa_.modules[0], smaa_.modules[1],
                                      smaa_.edges.layout,
                                      smaa_.edges.render_pass,
                                      &smaa_.edges.pipeline))
    return false;
  if (smaa_.weights.pipeline == VK_NULL_HANDLE &&
      !CreateFullscreenPipelineLocked(smaa_.modules[2], smaa_.modules[3],
                                      smaa_.weights.layout,
                                      smaa_.weights.render_pass,
                                      &smaa_.weights.pipeline))
    return false;
  // The last pass writes the swapchain through FXAA's render pass.
  if (smaa_.blend.pipeline != VK_NULL_HANDLE)
    vk_->DestroyPipeline(vk_device_, smaa_.blend.pipeline, nullptr);
  smaa_.blend.pipeline = VK_NULL_HANDLE;
  if (!CreateFullscreenPipelineLocked(smaa_.modules[4], smaa_.modules[5],
                                      smaa_.blend.layout, fxaa_.render_pass,
                                      &smaa_.blend.pipeline))
    return false;
  smaa_.target_format = fxaa_.target_format;
  return true;
}

bool OpenXrBackend::PrepareSmaaLocked() {
  if (smaa_.failed)
    return false;
  const auto fail = [this](const char *what) {
    smaa_.failed = true;
    Log("  [vr-backend] SMAA unavailable (%s); using FXAA\n", what);
    return false;
  };
  if (!CreateSmaaPipelinesLocked())
    return fail("pipelines");
  if (smaa_.area.image == VK_NULL_HANDLE) {
    constexpr VkImageUsageFlags usage =
        VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    if (!CreateSmaaImageLocked(VK_FORMAT_R8G8_UNORM, AREATEX_WIDTH,
                               AREATEX_HEIGHT, usage, &smaa_.area) ||
        !UploadSmaaLookupLocked(&smaa_.area, AREATEX_WIDTH, AREATEX_HEIGHT,
                                areaTexBytes, sizeof(areaTexBytes)) ||
        !CreateSmaaImageLocked(VK_FORMAT_R8_UNORM, SEARCHTEX_WIDTH,
                               SEARCHTEX_HEIGHT, usage, &smaa_.search) ||
        !UploadSmaaLookupLocked(&smaa_.search, SEARCHTEX_WIDTH,
                                SEARCHTEX_HEIGHT, searchTexBytes,
                                sizeof(searchTexBytes)))
      return fail("lookup textures");
  }
  const auto write = [&](VkDescriptorSet set, std::uint32_t binding,
                         VkImageView view) {
    VkDescriptorImageInfo image{};
    image.imageView = view;
    image.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    VkWriteDescriptorSet info{};
    info.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    info.dstSet = set;
    info.dstBinding = binding;
    info.descriptorCount = 1;
    info.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    info.pImageInfo = &image;
    vk_->UpdateDescriptorSets(vk_device_, 1, &info, 0, nullptr);
  };
  const std::uint32_t width = eyes_[0].width, height = eyes_[0].height;
  if (smaa_.width != width || smaa_.height != height) {
    // The images and their sets may still be in use.
    WaitAsyncSubmissionsLocked(VK_NULL_HANDLE);
    DestroySmaaTargetsLocked();
    constexpr VkImageUsageFlags usage =
        VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    for (int eye = 0; eye < 2; ++eye) {
      if (!CreateSmaaImageLocked(VK_FORMAT_R8G8_UNORM, width, height, usage,
                                 &smaa_.edge_images[eye]) ||
          !CreateSmaaImageLocked(VK_FORMAT_R8G8B8A8_UNORM, width, height,
                                 usage, &smaa_.weight_images[eye]))
        return fail("intermediate images");
      const auto framebuffer = [&](VkRenderPass render_pass, VkImageView view,
                                   VkFramebuffer *out) {
        VkFramebufferCreateInfo info{};
        info.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
        info.renderPass = render_pass;
        info.attachmentCount = 1;
        info.pAttachments = &view;
        info.width = width;
        info.height = height;
        info.layers = 1;
        return vk_->CreateFramebuffer(vk_device_, &info, nullptr, out) ==
               VK_SUCCESS;
      };
      if (!framebuffer(smaa_.edges.render_pass, smaa_.edge_images[eye].view,
                       &smaa_.edge_framebuffers[eye]) ||
          !framebuffer(smaa_.weights.render_pass,
                       smaa_.weight_images[eye].view,
                       &smaa_.weight_framebuffers[eye]))
        return fail("framebuffers");
      write(smaa_.weights.sets[eye], 0, smaa_.edge_images[eye].view);
      write(smaa_.weights.sets[eye], 1, smaa_.area.view);
      write(smaa_.weights.sets[eye], 2, smaa_.search.view);
      write(smaa_.blend.sets[eye], 1, smaa_.weight_images[eye].view);
    }
    smaa_.width = width;
    smaa_.height = height;
  }
  for (int eye = 0; eye < 2; ++eye) {
    if (smaa_.bound_sources[eye] == fxaa_.source_views[eye])
      continue;
    WaitAsyncSubmissionsLocked(VK_NULL_HANDLE);
    write(smaa_.edges.sets[eye], 0, fxaa_.source_views[eye]);
    write(smaa_.blend.sets[eye], 0, fxaa_.source_views[eye]);
    smaa_.bound_sources[eye] = fxaa_.source_views[eye];
  }
  return true;
}

void OpenXrBackend::DestroySmaaTargetsLocked() {
  for (int eye = 0; eye < 2; ++eye) {
    if (vk_ != nullptr && vk_device_ != VK_NULL_HANDLE) {
      if (smaa_.edge_framebuffers[eye])
        vk_->DestroyFramebuffer(vk_device_, smaa_.edge_framebuffers[eye],
                                nullptr);
      if (smaa_.weight_framebuffers[eye])
        vk_->DestroyFramebuffer(vk_device_, smaa_.weight_framebuffers[eye],
                                nullptr);
    }
    smaa_.edge_framebuffers[eye] = smaa_.weight_framebuffers[eye] =
        VK_NULL_HANDLE;
    DestroySmaaImageLocked(&smaa_.edge_images[eye]);
    DestroySmaaImageLocked(&smaa_.weight_images[eye]);
  }
  smaa_.width = smaa_.height = 0;
}

void OpenXrBackend::DestroySmaaLocked() {
  DestroySmaaTargetsLocked();
  DestroySmaaImageLocked(&smaa_.area);
  DestroySmaaImageLocked(&smaa_.search);
  if (vk_ != nullptr && vk_device_ != VK_NULL_HANDLE) {
    for (SmaaPass *pass : {&smaa_.edges, &smaa_.weights, &smaa_.blend}) {
      if (pass->pipeline) vk_->DestroyPipeline(vk_device_, pass->pipeline, nullptr);
      if (pass->render_pass)
        vk_->DestroyRenderPass(vk_device_, pass->render_pass, nullptr);
      if (pass->layout)
        vk_->DestroyPipelineLayout(vk_device_, pass->layout, nullptr);
      if (pass->set_layout)
        vk_->DestroyDescriptorSetLayout(vk_device_, pass->set_layout, nullptr);
    }
    if (smaa_.pool) vk_->DestroyDescriptorPool(vk_device_, smaa_.pool, nullptr);
    for (const VkShaderModule module : smaa_.modules)
      vk_->DestroyShaderModule(vk_device_, module, nullptr);
  }
  smaa_ = {};
}

void OpenXrBackend::DestroyFxaaTargetsLocked() {
  for (int eye = 0; eye < 2; ++eye) {
    if (vk_ != nullptr && vk_device_ != VK_NULL_HANDLE) {
      for (const VkFramebuffer framebuffer : fxaa_.framebuffers[eye])
        vk_->DestroyFramebuffer(vk_device_, framebuffer, nullptr);
      for (const VkImageView view : fxaa_.target_views[eye])
        vk_->DestroyImageView(vk_device_, view, nullptr);
    }
    fxaa_.framebuffers[eye].clear();
    fxaa_.target_views[eye].clear();
  }
}

void OpenXrBackend::ForgetFxaaSourceLocked(VkImage image) {
  for (int eye = 0; eye < 2; ++eye) {
    if (image == VK_NULL_HANDLE || fxaa_.sources[eye] != image)
      continue;
    if (vk_ != nullptr && vk_device_ != VK_NULL_HANDLE &&
        fxaa_.source_views[eye] != VK_NULL_HANDLE)
      vk_->DestroyImageView(vk_device_, fxaa_.source_views[eye], nullptr);
    fxaa_.source_views[eye] = VK_NULL_HANDLE;
    fxaa_.sources[eye] = VK_NULL_HANDLE;
    // A new view can reuse the old handle; force the SMAA sets to rebind.
    smaa_.bound_sources[eye] = VK_NULL_HANDLE;
  }
}

void OpenXrBackend::DestroyFxaaLocked() {
  DestroySmaaLocked();  // uses FXAA's sampler, render pass and views
  DestroyFxaaTargetsLocked();
  ForgetFxaaSourceLocked(fxaa_.sources[0]);
  ForgetFxaaSourceLocked(fxaa_.sources[1]);
  if (vk_ != nullptr && vk_device_ != VK_NULL_HANDLE) {
    // The pool frees its sets.
    if (fxaa_.pipeline) vk_->DestroyPipeline(vk_device_, fxaa_.pipeline, nullptr);
    if (fxaa_.render_pass)
      vk_->DestroyRenderPass(vk_device_, fxaa_.render_pass, nullptr);
    if (fxaa_.layout)
      vk_->DestroyPipelineLayout(vk_device_, fxaa_.layout, nullptr);
    if (fxaa_.pool) vk_->DestroyDescriptorPool(vk_device_, fxaa_.pool, nullptr);
    if (fxaa_.set_layout)
      vk_->DestroyDescriptorSetLayout(vk_device_, fxaa_.set_layout, nullptr);
    if (fxaa_.sampler) vk_->DestroySampler(vk_device_, fxaa_.sampler, nullptr);
    if (fxaa_.vertex) vk_->DestroyShaderModule(vk_device_, fxaa_.vertex, nullptr);
    if (fxaa_.fragment)
      vk_->DestroyShaderModule(vk_device_, fxaa_.fragment, nullptr);
  }
  fxaa_ = {};
}

void OpenXrBackend::PublishMirrorReadbackLocked() {
  const MirrorReadback readback = std::exchange(mirror_readback_, {});
  if (readback.slot == nullptr || !mirror_.enabled())
    return;
  // A reused slot was waited for before reuse, so its readback landed.
  if (readback.slot->serial == readback.serial && readback.slot->pending) {
    const ScopedStageTimer fence_timer(perf::Stage::kCopyFenceWait);
    perf::ProcessCollector().Count(perf::Counter::kFenceWaits);
    if (vk_->WaitForFences(vk_device_, 1, &readback.slot->fence, VK_TRUE,
                           2'000'000'000ULL) != VK_SUCCESS) {
      perf::ProcessCollector().Count(perf::Counter::kMirrorDrops);
      return;
    }
  }
  const ScopedStageTimer publish_timer(perf::Stage::kMirrorPublish);
  mirror_.Publish(readback.frame, readback.format, readback.width,
                  readback.height, perf::NowNs());
  perf::ProcessCollector().Count(perf::Counter::kMirrorPairs);
}

void OpenXrBackend::EnsureMirrorForExtent(std::uint32_t width,
                                          std::uint32_t height) {
  static const std::string name = EnvString("MOCKTAIL_VR_MIRROR_SHM", "");
  if (name.empty()) {
    return;
  }
  {
    const bool was_enabled = mirror_.enabled();
    std::string error;
    if (!mirror_.Open(name, width, height, &error)) {
      Log("  [vr-backend] mirror unavailable: %s\n", error.c_str());
      return;
    }
    if (!was_enabled)
      Log("  [vr-backend] desktop mirror publishing to %s (%ux%u)\n",
          name.c_str(), width, height);
  }
  std::string error;
  if (!mirror_.EnsureStaging(MirrorProcs(), vk_device_, vk_physical_device_,
                             width, height, &error)) {
    Log("  [vr-backend] mirror staging unavailable: %s\n", error.c_str());
    mirror_.Close();
  }
}

MirrorVkProcs OpenXrBackend::MirrorProcs() const {
  MirrorVkProcs procs{};
  if (vk_ == nullptr) {
    return procs;
  }
  procs.CreateBuffer = vk_->CreateBuffer;
  procs.DestroyBuffer = vk_->DestroyBuffer;
  procs.GetBufferMemoryRequirements = vk_->GetBufferMemoryRequirements;
  procs.AllocateMemory = vk_->AllocateMemory;
  procs.FreeMemory = vk_->FreeMemory;
  procs.BindBufferMemory = vk_->BindBufferMemory;
  procs.MapMemory = vk_->MapMemory;
  procs.UnmapMemory = vk_->UnmapMemory;
  procs.CmdCopyImageToBuffer = vk_->CmdCopyImageToBuffer;
  procs.CmdPipelineBarrier = vk_->CmdPipelineBarrier;
  procs.GetPhysicalDeviceMemoryProperties =
      vk_->GetPhysicalDeviceMemoryProperties;
  return procs;
}

// DebugDeviceVR renders offscreen eyes but does not mirror them to the host
// window. Keep this copy on the guest GPU; no readback or image files in normal
// use.
void OpenXrBackend::RecordDesktopSwapchain(VkDevice device,
                                           VkSwapchainKHR swapchain,
                                           const VkSwapchainCreateInfoKHR *info,
                                           const VkImage *images,
                                           unsigned count,
                                           bool converted_to_concurrent) {
  std::lock_guard<std::mutex> lock(mutex_);
  const auto previous = desktop_swapchains_.find(swapchain);
  if (previous != desktop_swapchains_.end()) {
    for (const VkImage image : previous->second.images)
      WaitAsyncSubmissionsLocked(image);
    for (const VkSemaphore semaphore : previous->second.ready)
      if (semaphore != VK_NULL_HANDLE)
        retired_semaphores_.push_back(semaphore);
    desktop_swapchains_.erase(previous);
    // Bounded: a resize retires a few; idle the device only rarely.
    if (retired_semaphores_.size() > 64)
      DestroyRetiredSemaphoresLocked();
  }
  if (!device || device != vk_device_ || !info || !images || !count ||
      !(info->imageUsage & VK_IMAGE_USAGE_TRANSFER_DST_BIT) ||
      info->imageArrayLayers != 1)
    return;
  DesktopSwapchain record{};
  record.extent = info->imageExtent;
  record.format = info->imageFormat;
  record.images.assign(images, images + count);
  record.sharing_mode = info->imageSharingMode;
  record.converted_to_concurrent = converted_to_concurrent;
  if (info->imageSharingMode == VK_SHARING_MODE_CONCURRENT) {
    if (!info->pQueueFamilyIndices || info->queueFamilyIndexCount < 2)
      return;
    record.families.assign(info->pQueueFamilyIndices,
                           info->pQueueFamilyIndices +
                               info->queueFamilyIndexCount);
  }
  desktop_swapchains_[swapchain] = std::move(record);
}

VkResult OpenXrBackend::MirrorDesktop(VkQueue queue,
                                      const VkPresentInfoKHR *info,
                                      VkSemaphore *ready) {
  const ScopedStageTimer mirror_timer(perf::Stage::kDesktopMirror);
  static const bool enabled =
      EnvString("MOCKTAIL_VR_DESKTOP_MIRROR", "1") != "0";
  if (ready)
    *ready = VK_NULL_HANDLE;
  std::lock_guard<std::mutex> lock(mutex_);
  mirror_ready_ = VK_NULL_HANDLE;
  if (!enabled || !ready || !vk_ || !info ||
      info->swapchainCount != 1 || !info->pSwapchains || !info->pImageIndices ||
      !eyes_[0].valid || !eyes_[0].image ||
      (info->waitSemaphoreCount && !info->pWaitSemaphores) ||
      !SupportsPresentQueueLocked(queue))
    return VK_NOT_READY;
  const auto found = desktop_swapchains_.find(info->pSwapchains[0]);
  if (found == desktop_swapchains_.end() ||
      info->pImageIndices[0] >= found->second.images.size())
    return VK_NOT_READY;
  const auto &target = found->second;
  const auto present_family = queue_families_.at(queue);
  if (target.sharing_mode == VK_SHARING_MODE_CONCURRENT) {
    if (std::find(target.families.begin(), target.families.end(),
                  vk_queue_family_) == target.families.end() ||
        std::find(target.families.begin(), target.families.end(),
                  present_family) == target.families.end())
      return VK_NOT_READY;
  } else if (present_family != vk_queue_family_) {
    // A swapchain created before VR activation has no sharing adaptation.
    return VK_NOT_READY;
  }
  queue = GraphicsQueueForPresentLocked(queue);
  const auto blit_features = [&](VkFormat format) {
    const auto cached = blit_features_.find(format);
    if (cached != blit_features_.end())
      return cached->second;
    VkFormatProperties properties{};
    vk_->GetPhysicalDeviceFormatProperties(vk_physical_device_, format,
                                           &properties);
    return blit_features_[format] = properties.optimalTilingFeatures;
  };
  if (!(blit_features(eyes_[0].format) & VK_FORMAT_FEATURE_BLIT_SRC_BIT) ||
      !(blit_features(target.format) & VK_FORMAT_FEATURE_BLIT_DST_BIT))
    return VK_NOT_READY;
  std::string error;
  if (!EnsureCopyResources(vk_device_, vk_queue_family_, &error))
    return VK_NOT_READY;
  const VkSemaphore signal = PresentReadySemaphoreLocked(
      info->pSwapchains[0], info->pImageIndices[0], PresentStep::kMirror);
  if (signal == VK_NULL_HANDLE)
    return VK_NOT_READY;
  AsyncSubmission *const slot = NextAsyncSubmissionLocked();
  if (slot == nullptr)
    return VK_NOT_READY;
  const VkCommandBuffer command = slot->command;
  VkCommandBufferBeginInfo begin{};
  begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
  begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
  if (vk_->BeginCommandBuffer(command, &begin) != VK_SUCCESS)
    return VK_NOT_READY;
  VkImageMemoryBarrier barriers[2]{};
  for (auto &b : barriers) {
    b.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    b.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT | VK_ACCESS_MEMORY_READ_BIT;
  }
  barriers[0].image = eyes_[0].image;
  barriers[0].oldLayout = eyes_[0].final_layout;
  barriers[0].newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
  barriers[0].dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
  barriers[1].image = target.images[info->pImageIndices[0]];
  barriers[1].oldLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
  barriers[1].newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
  barriers[1].dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
  vk_->CmdPipelineBarrier(command, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                          VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0,
                          nullptr, 2, barriers);
  const VkClearColorValue black{{0.f, 0.f, 0.f, 1.f}};
  vk_->CmdClearColorImage(command, barriers[1].image,
                          barriers[1].newLayout, &black, 1,
                          &barriers[1].subresourceRange);
  VkMemoryBarrier clear_barrier{};
  clear_barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
  clear_barrier.srcAccessMask = clear_barrier.dstAccessMask =
      VK_ACCESS_TRANSFER_WRITE_BIT;
  vk_->CmdPipelineBarrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT,
                          VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &clear_barrier,
                          0, nullptr, 0, nullptr);
  const double scale = std::min(double(target.extent.width) / eyes_[0].width,
                                double(target.extent.height) / eyes_[0].height);
  const int width = std::max(1, int(eyes_[0].width * scale));
  const int height = std::max(1, int(eyes_[0].height * scale));
  const int x = (int(target.extent.width) - width) / 2;
  const int y = (int(target.extent.height) - height) / 2;
  VkImageBlit region{};
  region.srcSubresource =
      region.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
  region.srcOffsets[1] = {static_cast<int>(eyes_[0].width),
                          static_cast<int>(eyes_[0].height), 1};
  region.dstOffsets[0] = {x, y, 0};
  region.dstOffsets[1] = {x + width, y + height, 1};
  vk_->CmdBlitImage(command, barriers[0].image, barriers[0].newLayout,
                    barriers[1].image, barriers[1].newLayout, 1, &region,
                    VK_FILTER_NEAREST);
  for (auto &b : barriers) {
    std::swap(b.oldLayout, b.newLayout);
    b.srcAccessMask = b.dstAccessMask;
    b.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT;
  }
  vk_->CmdPipelineBarrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT,
                          VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0,
                          nullptr, 2, barriers);
  if (vk_->EndCommandBuffer(command) != VK_SUCCESS)
    return VK_NOT_READY;
  std::vector<VkPipelineStageFlags> stages(info->waitSemaphoreCount,
                                           VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);
  VkSubmitInfo submit{};
  submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
  submit.waitSemaphoreCount = info->waitSemaphoreCount;
  submit.pWaitSemaphores = info->pWaitSemaphores;
  submit.pWaitDstStageMask = stages.data();
  submit.commandBufferCount = 1;
  submit.pCommandBuffers = &command;
  // The present waits on `signal` instead of the guest's semaphores. Their
  // wait also orders the eye copies submitted later on this queue.
  submit.signalSemaphoreCount = 1;
  submit.pSignalSemaphores = &signal;
  slot->images = {eyes_[0].image, barriers[1].image};
  const VkResult result = SubmitAsyncLocked(queue, slot, submit);
  if (result != VK_SUCCESS)
    return result;
  mirror_ready_ = signal;
  *ready = signal;
  return VK_SUCCESS;
}

// Diagnostic only: read BOTH images on the guest queue while the XR image is
// still acquired. Never read a released image owned by the compositor.
bool OpenXrBackend::CaptureEyeEvidence(VkQueue queue, int eye) {
  const std::string &directory = EvidenceDirectory();
  if (directory.empty() || published_pose_.frame % EvidenceInterval() != 0)
    return true;
  VkBuffer buffers[2] = {};
  VkDeviceMemory memory[2] = {};
  bool pending = false;
  auto cleanup = [&] {
    if (pending)
      IdleHostDevice(vk_->DeviceWaitIdle, vk_device_);
    for (int i = 0; i < 2; ++i) {
      if (buffers[i])
        vk_->DestroyBuffer(vk_device_, buffers[i], nullptr);
      if (memory[i])
        vk_->FreeMemory(vk_device_, memory[i], nullptr);
    }
  };
  try {
    const auto &binding = eyes_[eye];
    const auto &slot = eye_swapchains_[eye];
    const VkDeviceSize size = VkDeviceSize(binding.width) * binding.height * 4;
    const VkImage images[2] = {binding.image, slot.images[slot.acquired_index]};
    const VkFormat formats[2] = {binding.format, slot.format};
    const VkImageLayout layouts[2] = {binding.final_layout,
                                      VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkPhysicalDeviceMemoryProperties properties{};
    vk_->GetPhysicalDeviceMemoryProperties(vk_physical_device_, &properties);
    for (int i = 0; i < 2; ++i) {
      // sRGB formats hold the same bytes; only the channel order matters.
      Require(formats[i] == VK_FORMAT_R8G8B8A8_UNORM ||
                  formats[i] == VK_FORMAT_B8G8R8A8_UNORM ||
                  formats[i] == VK_FORMAT_R8G8B8A8_SRGB ||
                  formats[i] == VK_FORMAT_B8G8R8A8_SRGB,
              "evidence currently requires 8-bit RGBA images");
      VkBufferCreateInfo info{};
      info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
      info.size = size;
      info.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
      Require(vk_->CreateBuffer(vk_device_, &info, nullptr, &buffers[i]) ==
                  VK_SUCCESS,
              "evidence buffer creation failed");
      VkMemoryRequirements requirements{};
      vk_->GetBufferMemoryRequirements(vk_device_, buffers[i], &requirements);
      std::uint32_t type = UINT32_MAX;
      const auto flags = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                         VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
      for (std::uint32_t t = 0; t < properties.memoryTypeCount; ++t)
        if ((requirements.memoryTypeBits & (1u << t)) &&
            (properties.memoryTypes[t].propertyFlags & flags) == flags) {
          type = t;
          break;
        }
      Require(type != UINT32_MAX, "no coherent evidence readback memory");
      VkMemoryAllocateInfo allocation{};
      allocation.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
      allocation.allocationSize = requirements.size;
      allocation.memoryTypeIndex = type;
      Require(vk_->AllocateMemory(vk_device_, &allocation, nullptr,
                                  &memory[i]) == VK_SUCCESS,
              "evidence memory allocation failed");
      Require(vk_->BindBufferMemory(vk_device_, buffers[i], memory[i], 0) ==
                  VK_SUCCESS,
              "evidence buffer binding failed");
    }
    Require(vk_->ResetCommandBuffer(copy_command_, 0) == VK_SUCCESS,
            "evidence reset failed");
    VkCommandBufferBeginInfo begin{};
    begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    Require(vk_->BeginCommandBuffer(copy_command_, &begin) == VK_SUCCESS,
            "evidence begin failed");
    for (int i = 0; i < 2; ++i) {
      VkImageMemoryBarrier barrier{};
      barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
      barrier.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
      barrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
      barrier.oldLayout = layouts[i];
      barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
      barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex =
          VK_QUEUE_FAMILY_IGNORED;
      barrier.image = images[i];
      barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
      vk_->CmdPipelineBarrier(copy_command_, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                              VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0,
                              nullptr, 1, &barrier);
      VkBufferImageCopy region{};
      region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
      region.imageExtent = {binding.width, binding.height, 1};
      vk_->CmdCopyImageToBuffer(copy_command_, images[i],
                                VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                buffers[i], 1, &region);
      barrier.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
      barrier.dstAccessMask =
          VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
      std::swap(barrier.oldLayout, barrier.newLayout);
      vk_->CmdPipelineBarrier(copy_command_, VK_PIPELINE_STAGE_TRANSFER_BIT,
                              VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr,
                              0, nullptr, 1, &barrier);
    }
    Require(vk_->EndCommandBuffer(copy_command_) == VK_SUCCESS,
            "evidence end failed");
    Require(vk_->ResetFences(vk_device_, 1, &copy_fence_) == VK_SUCCESS,
            "evidence fence reset failed");
    VkSubmitInfo submit{};
    submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &copy_command_;
    Require(SubmitHostQueue(vk_->QueueSubmit, vk_device_, queue, 1, &submit,
                            copy_fence_) == VK_SUCCESS,
            "evidence submit failed");
    pending = true;
    Require(vk_->WaitForFences(vk_device_, 1, &copy_fence_, VK_TRUE,
                               2000000000ULL) == VK_SUCCESS,
            "evidence fence wait failed");
    pending = false;
    std::filesystem::create_directories(directory);
    const auto stem = std::filesystem::path(directory) /
                      ("frame-" + std::to_string(published_pose_.frame) +
                       "-eye" + std::to_string(eye));
    for (int i = 0; i < 2; ++i) {
      void *mapped = nullptr;
      Require(vk_->MapMemory(vk_device_, memory[i], 0, size, 0, &mapped) ==
                  VK_SUCCESS,
              "evidence map failed");
      const auto *bytes = static_cast<const unsigned char *>(mapped);
      std::vector<unsigned char> rgb(size / 4 * 3);
      const bool bgra = formats[i] == VK_FORMAT_B8G8R8A8_UNORM ||
                        formats[i] == VK_FORMAT_B8G8R8A8_SRGB;
      for (std::size_t pixel = 0; pixel < size / 4; ++pixel) {
        rgb[pixel * 3] = bytes[pixel * 4 + (bgra ? 2 : 0)];
        rgb[pixel * 3 + 1] = bytes[pixel * 4 + 1];
        rgb[pixel * 3 + 2] = bytes[pixel * 4 + (bgra ? 0 : 2)];
      }
      vk_->UnmapMemory(vk_device_, memory[i]);
      std::ofstream file(stem.string() +
                             (i ? "-destination.ppm" : "-source.ppm"),
                         std::ios::binary);
      file << "P6\n" << binding.width << ' ' << binding.height << "\n255\n";
      file.write(reinterpret_cast<const char*>(rgb.data()), rgb.size());
      Require(file.good(), "evidence image write failed");
    }
    std::ofstream meta(stem.string() + ".json");
    meta << "{\"frame\":" << published_pose_.frame << ",\"eye\":" << eye
         << ",\"source\":\"" << images[0] << "\",\"destination\":\"" << images[1]
         << "\",\"owner\":\"" << binding.owner << "\",\"pose_applied_frame\":"
         << applied_poses_[binding.owner] << "}";
    Require(meta.good(), "evidence metadata write failed");
    cleanup();
    return true;
  } catch (const std::exception& error) {
    cleanup();
    Log("  [vr-backend] XR evidence failed: %s\n", error.what());
    return false;
  }
}

}  // namespace mocktail::vr

// Process symbols resolved by the Vulkan adapter through dlsym. They are
// inert while no backend is armed; the adapter falls back to its plain host
// loader path whenever a hook returns false.
extern "C" {
void mocktail_vr_xr_device_idle_adapter(
    mocktail::vr::SynchronizedDeviceIdle idle) {
  mocktail::vr::g_device_idle_adapter.store(idle, std::memory_order_release);
}
void mocktail_vr_xr_queue_submit_adapter(
    mocktail::vr::SynchronizedQueueSubmit submit) {
  mocktail::vr::g_queue_submit_adapter.store(submit, std::memory_order_release);
}

bool mocktail_vr_xr_create_vulkan_instance(
    const VkInstanceCreateInfo* create_info,
    const VkAllocationCallbacks* allocator, VkInstance* instance,
    VkResult* result) {
  auto* backend = mocktail::vr::ActiveVrBackend();
  return backend != nullptr &&
         backend->CreateVulkanInstance(create_info, allocator, instance,
                                       result);
}

bool mocktail_vr_xr_create_vulkan_device(
    VkPhysicalDevice physical_device, const VkDeviceCreateInfo* create_info,
    const VkAllocationCallbacks* allocator, VkDevice* device,
    VkResult* result) {
  auto* backend = mocktail::vr::ActiveVrBackend();
  return backend != nullptr &&
         backend->CreateVulkanDevice(physical_device, create_info, allocator,
                                     device, result);
}

void mocktail_vr_xr_note_instance_destroyed(VkInstance instance) {
  if (auto* backend = mocktail::vr::ActiveVrBackend()) backend->NoteInstanceDestroyed(instance);
}

void mocktail_vr_xr_note_device_destroyed(VkDevice device) {
  auto* backend = mocktail::vr::ActiveVrBackend();
  if (backend != nullptr) {
    backend->NoteDeviceDestroyed(device);
  }
}

void mocktail_vr_xr_note_queue(VkDevice device, VkQueue queue,
                               unsigned int family, unsigned int index) {
  auto* backend = mocktail::vr::ActiveVrBackend();
  if (backend != nullptr) {
    backend->NoteQueue(device, queue, family, index);
  }
}

bool mocktail_vr_xr_wants_resource_records() {
  auto* backend = mocktail::vr::ActiveVrBackend();
  return backend != nullptr && backend->WantsResourceRecords();
}

void mocktail_vr_xr_record_image(VkDevice device, VkImage image,
                                 const VkImageCreateInfo* info) {
  auto* backend = mocktail::vr::ActiveVrBackend();
  if (backend != nullptr) {
    backend->RecordImage(device, image, info);
  }
}

void mocktail_vr_xr_record_image_view(VkImageView view, VkImage image) {
  auto* backend = mocktail::vr::ActiveVrBackend();
  if (backend != nullptr) {
    backend->RecordImageView(view, image);
  }
}

void mocktail_vr_xr_record_framebuffer(VkFramebuffer framebuffer,
                                       const VkFramebufferCreateInfo* info) {
  auto* backend = mocktail::vr::ActiveVrBackend();
  if (backend != nullptr) {
    backend->RecordFramebuffer(framebuffer, info);
  }
}

void mocktail_vr_xr_record_render_pass(VkRenderPass render_pass,
                                       const VkRenderPassCreateInfo* info) {
  auto* backend = mocktail::vr::ActiveVrBackend();
  if (backend != nullptr) {
    backend->RecordRenderPass(render_pass, info);
  }
}

void mocktail_vr_xr_note_destroy_image(VkImage image) {
  auto* backend = mocktail::vr::ActiveVrBackend();
  if (backend != nullptr) {
    backend->NoteDestroyImage(image);
  }
}

void mocktail_vr_xr_note_destroy_image_view(VkImageView view) {
  auto* backend = mocktail::vr::ActiveVrBackend();
  if (backend != nullptr) {
    backend->NoteDestroyImageView(view);
  }
}

void mocktail_vr_xr_note_destroy_framebuffer(VkFramebuffer framebuffer) {
  auto* backend = mocktail::vr::ActiveVrBackend();
  if (backend != nullptr) {
    backend->NoteDestroyFramebuffer(framebuffer);
  }
}

void mocktail_vr_xr_note_render_pass_begin(VkCommandBuffer command_buffer,
                                           const VkRenderPassBeginInfo* info) {
  auto* backend = mocktail::vr::ActiveVrBackend();
  if (backend != nullptr) {
    backend->NoteRenderPassBegin(command_buffer, info);
  }
}

bool mocktail_vr_desktop_enabled() {
  return mocktail::vr::ActiveVrBackend() != nullptr;
}
void mocktail_vr_desktop_swapchain(VkDevice device, VkSwapchainKHR swapchain,
    const VkSwapchainCreateInfoKHR* info, const VkImage* images, unsigned count) {
  try {
    if (auto* backend = mocktail::vr::ActiveVrBackend())
      backend->RecordDesktopSwapchain(device, swapchain, info, images, count);
  } catch (const std::exception& error) {
    std::fprintf(stderr, "  [vr-backend] desktop swapchain registration failed: %s\n", error.what());
  }
}
void mocktail_vr_desktop_swapchain_shared(VkDevice device,
                                          VkSwapchainKHR swapchain,
                                          const VkSwapchainCreateInfoKHR *info,
                                          const VkImage *images, unsigned count,
                                          bool converted) {
  if (auto *backend = mocktail::vr::ActiveVrBackend())
    backend->RecordDesktopSwapchain(device, swapchain, info, images, count,
                                    converted);
}
unsigned mocktail_vr_desktop_queue_families(VkDevice device, unsigned capacity,
                                            unsigned *families) {
  if (auto *backend = mocktail::vr::ActiveVrBackend()) {
    const auto values = backend->DesktopQueueFamilies(device);
    if (capacity < values.size() || !families)
      return 0;
    std::copy(values.begin(), values.end(), families);
    return values.size();
  }
  return 0;
}
void mocktail_vr_xr_command_pool(VkDevice device, VkCommandPool pool,
                                 unsigned family) {
  if (auto *backend = mocktail::vr::ActiveVrBackend()) {
    if (family == UINT32_MAX)
      backend->ForgetCommandPool(pool);
    else
      backend->RecordCommandPool(device, pool, family);
  }
}
void mocktail_vr_xr_command_buffers(VkDevice device, VkCommandPool pool,
                                    unsigned count,
                                    const VkCommandBuffer *buffers) {
  if (auto *backend = mocktail::vr::ActiveVrBackend()) {
    if (pool == VK_NULL_HANDLE)
      backend->ForgetCommandBuffers(count, buffers);
    else
      backend->RecordCommandBuffers(device, pool, count, buffers);
  }
}
void mocktail_vr_xr_reset_command(VkCommandBuffer buffer) {
  if (auto *backend = mocktail::vr::ActiveVrBackend())
    backend->ResetCommandBuffer(buffer);
}
void mocktail_vr_xr_reset_pool(VkCommandPool pool) {
  if (auto *backend = mocktail::vr::ActiveVrBackend())
    backend->ResetCommandPool(pool);
}
void mocktail_vr_xr_submitted(VkQueue queue, unsigned count,
                              const VkCommandBuffer *buffers) {
  if (auto *backend = mocktail::vr::ActiveVrBackend())
    backend->NoteCommandBuffersSubmitted(queue, count, buffers);
}
VkImageLayout mocktail_vr_xr_desktop_barrier(VkCommandBuffer command,
                                             VkImage image, unsigned *source,
                                             unsigned *destination,
                                             VkImageLayout *old_layout,
                                             VkImageLayout new_layout) {
  if (auto *backend = mocktail::vr::ActiveVrBackend())
    return backend->NormalizeDesktopBarrier(command, image, source, destination,
                                            old_layout, new_layout);
  return new_layout;
}
VkResult mocktail_vr_desktop_present(VkQueue queue,
                                     const VkPresentInfoKHR *info,
                                     VkSemaphore *ready) {
  try {
    if (auto* backend = mocktail::vr::ActiveVrBackend()) return backend->MirrorDesktop(queue, info, ready);
    return VK_NOT_READY;
  } catch (const std::exception& error) {
    std::fprintf(stderr, "  [vr-backend] desktop mirror failed: %s\n", error.what());
    return VK_ERROR_OUT_OF_HOST_MEMORY;
  }
}

void mocktail_vr_xr_note_present(VkQueue queue, VkDevice device) {
  auto* backend = mocktail::vr::ActiveVrBackend();
  if (backend != nullptr) {
    backend->NoteHostPresent(queue, device);
  }
}

// The Vulkan adapter is loaded with dlopen() after the backend arms, so it
// asks for this instead of being called.
bool mocktail_vr_xr_queue_sharing_requested() {
  return mocktail::vr::g_queue_sharing_requested.load(
      std::memory_order_acquire);
}

VkResult mocktail_vr_xr_prepare_present(VkQueue queue, VkDevice device,
                                        const VkPresentInfoKHR *info,
                                        VkSemaphore *ready) {
  try {
    if (auto *backend = mocktail::vr::ActiveVrBackend())
      return backend->PrepareHostPresent(queue, device, info, ready);
    return VK_NOT_READY;
  } catch (const std::exception &error) {
    std::fprintf(stderr, "  [vr-backend] present synchronization failed: %s\n",
                 error.what());
    return VK_ERROR_OUT_OF_HOST_MEMORY;
  }
}

} // extern "C"

// Controller delivery ABI consumed by the input runtime through dlsym. These
// are defined only in the VR build; a non-VR build omits them and the consumer
// resolves nullptr, staying inert.
#include "mocktail/vr/xr_controller_abi.h"

extern "C" int32_t
mocktail_vr_controller_pop_delivery(MocktailVrControllerDelivery* out) {
  if (out == nullptr) {
    return 0;
  }
  auto* backend = mocktail::vr::ActiveVrBackend();
  if (backend == nullptr) {
    return 0;
  }
  // Exact native VR input owns Gamepad1 when the device bridge is active.
  // The JNI fallback must not inject a second copy into that same device.
  extern bool mocktail_vr_native_controller_input_active();
  mocktail::vr::ControllerDelivery delivery;
  if (!backend->TakeControllerDelivery(&delivery)) {
    return 0;
  }
  if (mocktail_vr_native_controller_input_active())
    mocktail::vr::KeepMenuOnly(&delivery);
  mocktail::vr::EncodeControllerDelivery(delivery, out);
  return 1;
}

extern "C" void mocktail_vr_controller_request_haptics(int32_t hand,
                                                       float amplitude,
                                                       uint64_t duration_ns,
                                                       float frequency_hz) {
  if (auto* backend = mocktail::vr::ActiveVrBackend()) {
    backend->RequestControllerHaptics(hand, amplitude, duration_ns,
                                      frequency_hz);
  }
}

extern "C" void mocktail_vr_controller_stop_haptics(int32_t hand) {
  if (auto* backend = mocktail::vr::ActiveVrBackend()) {
    backend->StopControllerHaptics(hand);
  }
}

extern "C" bool mocktail_vr_attach_egl(void *display, void *config,
                                       void *context, void *egl_get_proc,
                                       void *(*resolve)(const char *)) {
  if (auto *backend = mocktail::vr::ActiveVrBackend()) {
    const auto status = backend->AttachGlesContext(display, config, context,
                                                   egl_get_proc, resolve);
    // Headset output is optional: the game still runs on the desktop window.
    if (!status.ok())
      std::fprintf(stderr,
                   "  [vr-backend] XR OUTPUT UNAVAILABLE: %s. Continuing "
                   "without headset output.\n",
                   status.message().c_str());
  }
  return true;
}
extern "C" void mocktail_vr_detach_egl(void *context) {
  if (auto *backend = mocktail::vr::ActiveVrBackend())
    backend->DetachGlesContext(context);
}
extern "C" void mocktail_vr_release_egl() {
  mocktail::vr::GlesTransport::ReleaseCurrent();
}
extern "C" void *mocktail_vr_wrap_gles_proc(const char *name, void *raw) {
  if (auto *backend = mocktail::vr::ActiveVrBackend())
    return backend->WrapGlesProcAddress(name, raw);
  return raw;
}
extern "C" void mocktail_vr_gles_present() {
  if (auto *backend = mocktail::vr::ActiveVrBackend())
    backend->NoteGlesPresent();
}
