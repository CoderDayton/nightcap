#include "runtime/graphics_launch_policy.h"

#include "runtime/frame_rate_policy.h"

#include <dlfcn.h>
#include <elf.h>
#include <fcntl.h>
#include <glob.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#define VK_NO_PROTOTYPES
#include <vulkan/vulkan_core.h>

namespace mocktail {
namespace runtime {
namespace {

// Keep the Vulkan shader workaround narrowly scoped. TextureManager2 is left
// enabled so the runtime can use its normal texture path and mip selection.
constexpr char kVulkanClientSettingsOverrides[] =
    R"({"FStringGraphicsVulkanShaderMTDenyPattern":"4318:.*"})";

constexpr const char* kIcdDirectories[] = {
    "/usr/share/vulkan/icd.d",
    "/etc/vulkan/icd.d",
    "/usr/local/share/vulkan/icd.d",
};

#if defined(__aarch64__)
constexpr char kNativeArchitecture[] = "aarch64";

constexpr const char* kForeignArchitectures[] = {
    "i686",  "i586",  "i486",  "i386",    "x86_64", "x86.",  "amd64",
    "armhf", "armv7", "ppc64", "riscv64", "s390x",  "icd32",
};
#else
constexpr char kNativeArchitecture[] = "x86_64";

// icd32: AMDVLK's 32-bit manifest (amd_icd32.json).
constexpr const char* kForeignArchitectures[] = {
    "i686",  "i586",  "i486",  "i386",    "x86.",  "aarch64", "arm64",
    "armhf", "armv7", "ppc64", "riscv64", "s390x", "icd32",
};
#endif

constexpr unsigned int kPciVendorAmd = 0x1002;
constexpr unsigned int kPciVendorNvidia = 0x10de;
constexpr unsigned int kPciVendorIntel = 0x8086;

bool ForeignArchitecture(const std::string& name) {
  for (const char* architecture : kForeignArchitectures) {
    if (name.find(architecture) != std::string::npos) {
      return true;
    }
  }
  return false;
}

bool SetValue(const char* name, const std::string& value, std::string* error) {
  if (setenv(name, value.c_str(), 1) == 0) {
    return true;
  }
  if (error != nullptr) {
    *error = std::string("cannot publish resolved graphics setting: ") + name;
  }
  return false;
}

bool SetDefault(const char* name, const std::string& value,
                std::string* error) {
  const char* current = std::getenv(name);
  if (current != nullptr && current[0] != '\0') {
    return true;
  }
  return SetValue(name, value, error);
}

bool IsStrictOpenGlName(const std::string& name) {
  return name == "opengl" || name == "gles";
}

bool EnvIsOff(const char* name) {
  const char* value = std::getenv(name);
  return value != nullptr &&
         (std::strcmp(value, "0") == 0 || std::strcmp(value, "off") == 0 ||
          std::strcmp(value, "igpu") == 0);
}

bool UnthrottledPresentation(const RuntimeConfig& config) {
  if (config.vsync_mode() == "off" || config.vsync_mode() == "0") {
    return true;
  }
  return config.active_frame_rate().mode == FrameRateLimitMode::kUnlimited;
}

bool ParsePciVendor(const std::string& raw, unsigned int* vendor) {
  if (vendor == nullptr || raw.empty()) {
    return false;
  }
  char* end = nullptr;
  const unsigned long parsed = std::strtoul(raw.c_str(), &end, 16);
  if (end == raw.c_str() || parsed > 0xffffUL) {
    return false;
  }
  *vendor = static_cast<unsigned int>(parsed);
  return true;
}

}  // namespace

std::vector<HostGpu> DetectHostGpus() {
  std::vector<HostGpu> gpus;
  for (int index = 0; index < 16; ++index) {
    const std::string device =
        "/sys/class/drm/card" + std::to_string(index) + "/device";
    std::ifstream input(device + "/vendor");
    std::string raw;
    HostGpu gpu;
    if (!(input >> raw) || !ParsePciVendor(raw, &gpu.vendor)) {
      continue;
    }
    std::error_code error;
    const std::filesystem::path driver =
        std::filesystem::read_symlink(device + "/driver", error);
    if (!error) {
      gpu.kernel_driver = driver.filename().string();
    }
    gpus.push_back(std::move(gpu));
  }
  return gpus;
}

namespace {

const char* VendorName(unsigned int vendor) {
  switch (vendor) {
    case kPciVendorAmd:
      return "AMD";
    case kPciVendorNvidia:
      return "NVIDIA";
    case kPciVendorIntel:
      return "Intel";
    default:
      return "unknown";
  }
}

// ICD manifest names that can drive `gpu`, best first. Empty when the bound
// kernel driver has no Vulkan driver at all (radeon, vfio-pci, pci-stub).
// An unknown kernel driver (no sysfs link in a sandbox) matches by vendor.
std::vector<const char*> VulkanIcdsFor(const HostGpu& gpu) {
  const std::string& driver = gpu.kernel_driver;
  switch (gpu.vendor) {
    case kPciVendorNvidia:
      if (driver == "nvidia") {
        return {"nvidia_icd"};
      }
      if (driver == "nouveau") {
        return {"nouveau_icd"};
      }
      if (driver.empty()) {
        return {"nvidia_icd", "nouveau_icd"};
      }
      return {};
    case kPciVendorAmd:
      if (driver == "amdgpu" || driver.empty()) {
        return {"radeon_icd", "amd_icd", "amd_pro_icd"};
      }
      return {};
    case kPciVendorIntel:
      if (driver == "i915" || driver == "xe" || driver.empty()) {
        return {"intel_icd", "intel_hasvk_icd"};
      }
      return {};
    default:
      return {};
  }
}

std::string SkipReason(const HostGpu& gpu,
                       const std::vector<const char*>& icds) {
  std::string reason = std::string(VendorName(gpu.vendor)) + " card";
  if (!gpu.kernel_driver.empty()) {
    reason += " on the \"" + gpu.kernel_driver + "\" kernel driver";
  }
  if (icds.empty()) {
    return reason + " has no Vulkan support";
  }
  reason += " has no installed Vulkan driver (looked for";
  for (const char* icd : icds) {
    reason += std::string(" ") + icd;
  }
  return reason + ")";
}

// Match Mesa ANV: 75% of RAM when the machine has more than 4GiB, else 50%.
// Forcing 50 on an 8GiB UHD 620 iGPU advertises a smaller Vk heap than ANV
// would, which increases BO eviction inside GEM_EXECBUFFER2.
const char* AnvSysMemLimitPercent() {
  std::ifstream input("/proc/meminfo");
  std::string key;
  unsigned long kb = 0;
  std::string unit;
  while (input >> key >> kb >> unit) {
    if (key == "MemTotal:") {
      return kb > 4UL * 1024UL * 1024UL ? "75" : "50";
    }
  }
  return "50";
}

bool EnvSet(const char* name) {
  const char* value = std::getenv(name);
  return value != nullptr && value[0] != '\0';
}

struct VulkanIcdPolicy {
  unsigned int vendor = 0;  // Vendor of the pinned ICD; 0 when none pinned.
  bool user_pinned = false;
};

bool ApplyVulkanIcdPolicy(const std::vector<HostGpu>& gpus,
                          HostIcdLoader load_icds, VulkanIcdPolicy* policy,
                          std::string* error) {
  // A user-pinned driver list is used as given, lavapipe included.
  if (EnvSet("VK_DRIVER_FILES") || EnvSet("VK_ICD_FILENAMES")) {
    policy->user_pinned = true;
    return true;
  }
  // The loader matches comma-separated globs against the manifest file name;
  // old loaders ignore this variable.
  if (!SetDefault("VK_LOADER_DRIVERS_DISABLE", "*lvp_icd*,*dzn_icd*",
                  error)) {
    return false;
  }
  const bool prefer_discrete = !EnvIsOff("DRI_PRIME") &&
                               !EnvIsOff("__NV_PRIME_RENDER_OFFLOAD");
  const VulkanIcdSelection selection = SelectHostVulkanIcd(
      gpus,
      VulkanIcdDirectories(std::getenv("XDG_DATA_HOME"),
                           std::getenv("XDG_DATA_DIRS"), std::getenv("HOME")),
      prefer_discrete);
  for (const std::string& reason : selection.skipped) {
    std::fprintf(stderr, "  [runtime] vulkan: %s\n", reason.c_str());
  }
  if (selection.manifest.empty()) {
    return true;
  }
  // Pinning a driver that cannot load leaves the loader with nothing, and
  // skips the probe that would otherwise fall back to OpenGL.
  if (load_icds != nullptr && !load_icds(selection.manifest)) {
    std::fprintf(stderr,
                 "  [runtime] vulkan: not pinning %s; it cannot load\n",
                 selection.manifest.c_str());
    return true;
  }
  std::fprintf(stderr, "  [runtime] vulkan ICD=%s\n",
               selection.manifest.c_str());
  policy->vendor = selection.vendor;
  return SetDefault("VK_DRIVER_FILES", selection.manifest, error) &&
         SetDefault("VK_ICD_FILENAMES", selection.manifest, error);
}

// False when the child overran the deadline or waitpid failed; the child is
// then killed and reaped, never left behind.
bool WaitForChild(pid_t child, int* status) {
  constexpr auto kTimeout = std::chrono::seconds(5);
  const auto deadline = std::chrono::steady_clock::now() + kTimeout;
  pid_t waited = 0;
  for (;;) {
    waited = waitpid(child, status, WNOHANG);
    if (waited < 0 && errno == EINTR) {
      continue;
    }
    if (waited != 0 || std::chrono::steady_clock::now() >= deadline) {
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  if (waited > 0) {
    return true;
  }
  kill(child, SIGKILL);
  while (waitpid(child, status, 0) < 0 && errno == EINTR) {
  }
  return false;
}

void SilenceChildOutput() {
  const int null_fd = open("/dev/null", O_WRONLY | O_CLOEXEC);
  if (null_fd >= 0) {
    dup2(null_fd, STDOUT_FILENO);
    dup2(null_fd, STDERR_FILENO);
  }
}

#if defined(__x86_64__)
#define NIGHTCAP_LIBRARY_TRIPLET "x86_64-linux-gnu"
constexpr std::uint16_t kElfMachine = EM_X86_64;
#elif defined(__aarch64__)
#define NIGHTCAP_LIBRARY_TRIPLET "aarch64-linux-gnu"
constexpr std::uint16_t kElfMachine = EM_AARCH64;
#else
#error "unsupported architecture"
#endif

constexpr const char* kHostLibraryDirectories[] = {
    "/lib64",
    "/usr/lib64",
    "/lib/" NIGHTCAP_LIBRARY_TRIPLET,
    "/usr/lib/" NIGHTCAP_LIBRARY_TRIPLET,
    "/lib",
    "/usr/lib",
};

void AddUnique(std::vector<std::filesystem::path>* list,
               std::filesystem::path path) {
  if (std::find(list->begin(), list->end(), path) == list->end()) {
    list->push_back(std::move(path));
  }
}

// ldconfig's format: directories split by whitespace, commas or colons;
// `include` globs are relative to the including file.
void ReadLdSoConf(const std::filesystem::path& file, int depth,
                  std::vector<std::filesystem::path>* directories) {
  if (depth > 8) {
    return;
  }
  std::ifstream input(file);
  std::string line;
  while (std::getline(input, line)) {
    line = line.substr(0, line.find('#'));
    std::replace_if(
        line.begin(), line.end(),
        [](char c) { return c == ',' || c == ':' || c == '\t'; }, ' ');
    std::istringstream words(line);
    std::string word;
    if (!(words >> word) || word == "hwcap") {
      continue;
    }
    if (word != "include") {
      do {
        if (word.front() == '/') {
          AddUnique(directories, word);
        }
      } while (words >> word);
      continue;
    }
    while (words >> word) {
      const std::filesystem::path pattern =
          word.front() == '/' ? std::filesystem::path(word)
                              : file.parent_path() / word;
      glob_t matches{};
      if (glob(pattern.c_str(), 0, nullptr, &matches) == 0) {
        for (std::size_t index = 0; index < matches.gl_pathc; ++index) {
          ReadLdSoConf(matches.gl_pathv[index], depth + 1, directories);
        }
      }
      globfree(&matches);
    }
  }
}

bool ElfMatchesThisBuild(const std::filesystem::path& path) {
  std::ifstream input(path, std::ios::binary);
  unsigned char header[20] = {};
  if (!input.read(reinterpret_cast<char*>(header), sizeof(header))) {
    return false;
  }
  const std::uint16_t machine =
      static_cast<std::uint16_t>(header[18] | (header[19] << 8));
  return std::memcmp(header, ELFMAG, SELFMAG) == 0 &&
         header[EI_CLASS] == (sizeof(void*) == 8 ? ELFCLASS64 : ELFCLASS32) &&
         header[EI_DATA] == ELFDATA2LSB && machine == kElfMachine;
}

// glibc reports "<soname>: cannot open shared object file: ..." for a
// DT_NEEDED entry no search path holds.
std::string MissingLibrary(std::string_view error) {
  const std::size_t end = error.find(": cannot open shared object file");
  if (end == std::string_view::npos ||
      error.substr(0, end).find('/') != std::string_view::npos) {
    return {};
  }
  return std::string(error.substr(0, end));
}

std::string FindHostLibrary(
    const std::string& name,
    const std::vector<std::filesystem::path>& directories) {
  for (const std::filesystem::path& directory : directories) {
    const std::filesystem::path path = directory / name;
    std::error_code error;
    if (std::filesystem::is_regular_file(path, error) &&
        ElfMatchesThisBuild(path)) {
      return path.string();
    }
  }
  return {};
}

constexpr int kResolveLoads = 20;
constexpr int kResolveFails = 21;

// Runs in the forked child. Writes "L" and the preloads, or "F" and the
// dlerror text, one per line.
int ResolveHostIcdLibraryInChild(
    const std::string& library,
    const std::vector<std::filesystem::path>& directories, int output) {
  std::vector<std::string> pending = {library};
  std::vector<std::string> preloads;
  std::vector<std::string> looked_up;
  std::string failure = "too many missing libraries";
  for (int step = 0; step < 64 && !pending.empty(); ++step) {
    const std::string target = pending.back();
    if (dlopen(target.c_str(), RTLD_NOW | RTLD_LOCAL) != nullptr) {
      pending.pop_back();
      if (!pending.empty()) {
        preloads.push_back(target);
      }
      continue;
    }
    const char* raw = dlerror();
    failure = raw != nullptr ? raw : "dlopen failed";
    const std::string missing = MissingLibrary(failure);
    if (missing.empty() || std::find(looked_up.begin(), looked_up.end(),
                                     missing) != looked_up.end()) {
      break;
    }
    looked_up.push_back(missing);
    const std::string found = FindHostLibrary(missing, directories);
    if (found.empty()) {
      break;
    }
    pending.push_back(found);
  }
  std::string message = pending.empty() ? "L\n" : "F\n" + failure + "\n";
  if (pending.empty()) {
    for (const std::string& preload : preloads) {
      message += preload + "\n";
    }
  }
  for (std::size_t written = 0; written < message.size();) {
    const ssize_t count =
        write(output, message.data() + written, message.size() - written);
    if (count < 0 && errno == EINTR) {
      continue;
    }
    if (count <= 0) {
      break;
    }
    written += static_cast<std::size_t>(count);
  }
  return pending.empty() ? kResolveLoads : kResolveFails;
}

constexpr int kProbeHardware = 10;
constexpr int kProbeSoftwareOnly = 11;
constexpr int kProbeNone = 12;

// Runs in the forked child. Never destroys the instance: the child exits
// straight away, and some drivers crash on teardown.
int ProbeHostVulkanDevicesInChild() {
  void* loader = dlopen("libvulkan.so.1", RTLD_NOW | RTLD_LOCAL);
  if (loader == nullptr) {
    return kProbeNone;
  }
  const auto get_instance_proc = reinterpret_cast<PFN_vkGetInstanceProcAddr>(
      dlsym(loader, "vkGetInstanceProcAddr"));
  if (get_instance_proc == nullptr) {
    return kProbeNone;
  }
  const auto create_instance = reinterpret_cast<PFN_vkCreateInstance>(
      get_instance_proc(nullptr, "vkCreateInstance"));
  VkApplicationInfo application{};
  application.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
  application.apiVersion = VK_API_VERSION_1_0;
  VkInstanceCreateInfo create_info{};
  create_info.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
  create_info.pApplicationInfo = &application;
  VkInstance instance = VK_NULL_HANDLE;
  if (create_instance == nullptr ||
      create_instance(&create_info, nullptr, &instance) != VK_SUCCESS) {
    return kProbeNone;
  }
  const auto enumerate = reinterpret_cast<PFN_vkEnumeratePhysicalDevices>(
      get_instance_proc(instance, "vkEnumeratePhysicalDevices"));
  const auto properties = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties>(
      get_instance_proc(instance, "vkGetPhysicalDeviceProperties"));
  uint32_t count = 0;
  if (enumerate == nullptr || properties == nullptr ||
      enumerate(instance, &count, nullptr) < VK_SUCCESS || count == 0) {
    return kProbeNone;
  }
  std::vector<VkPhysicalDevice> devices(count);
  if (enumerate(instance, &count, devices.data()) < VK_SUCCESS) {
    return kProbeNone;
  }
  for (uint32_t index = 0; index < count; ++index) {
    VkPhysicalDeviceProperties device{};
    properties(devices[index], &device);
    if (device.deviceType != VK_PHYSICAL_DEVICE_TYPE_CPU) {
      return kProbeHardware;
    }
  }
  return kProbeSoftwareOnly;
}

const char* HostVulkanDevicesName(HostVulkanDevices devices) {
  switch (devices) {
    case HostVulkanDevices::kHardware:
      return "hardware";
    case HostVulkanDevices::kSoftwareOnly:
      return "software only";
    case HostVulkanDevices::kNone:
      return "none";
    case HostVulkanDevices::kUnknown:
      break;
  }
  return "unknown";
}

}  // namespace

std::vector<std::filesystem::path> VulkanIcdDirectories(
    const char* xdg_data_home, const char* xdg_data_dirs, const char* home) {
  std::vector<std::filesystem::path> directories;
  const auto add = [&directories](const std::filesystem::path& data_dir) {
    if (!data_dir.is_absolute()) {
      return;
    }
    std::filesystem::path directory = data_dir / "vulkan/icd.d";
    if (std::find(directories.begin(), directories.end(), directory) ==
        directories.end()) {
      directories.push_back(std::move(directory));
    }
  };
  for (const char* directory : kIcdDirectories) {
    directories.emplace_back(directory);
  }
  if (xdg_data_home != nullptr && xdg_data_home[0] != '\0') {
    add(xdg_data_home);
  } else if (home != nullptr && home[0] != '\0') {
    add(std::filesystem::path(home) / ".local/share");
  }
  std::string_view data_dirs =
      xdg_data_dirs != nullptr && xdg_data_dirs[0] != '\0'
          ? xdg_data_dirs
          : "/usr/local/share:/usr/share";
  while (!data_dirs.empty()) {
    const std::size_t colon = data_dirs.find(':');
    add(std::filesystem::path(data_dirs.substr(0, colon)));
    if (colon == std::string_view::npos) {
      break;
    }
    data_dirs.remove_prefix(colon + 1);
  }
  add("/run/opengl-driver/share");
  return directories;
}

HostVulkanDevices ProbeHostVulkanDevices() {
  std::fflush(nullptr);
  const pid_t child = fork();
  if (child < 0) {
    return HostVulkanDevices::kUnknown;
  }
  if (child == 0) {
    // Keep driver chatter out of the session log.
    const int null_fd = open("/dev/null", O_WRONLY | O_CLOEXEC);
    if (null_fd >= 0) {
      dup2(null_fd, STDOUT_FILENO);
      dup2(null_fd, STDERR_FILENO);
    }
    _exit(ProbeHostVulkanDevicesInChild());
  }
  int status = 0;
  if (!WaitForChild(child, &status) || !WIFEXITED(status)) {
    return HostVulkanDevices::kUnknown;
  }
  switch (WEXITSTATUS(status)) {
    case kProbeHardware:
      return HostVulkanDevices::kHardware;
    case kProbeSoftwareOnly:
      return HostVulkanDevices::kSoftwareOnly;
    case kProbeNone:
      return HostVulkanDevices::kNone;
    default:
      return HostVulkanDevices::kUnknown;
  }
}

VulkanIcdSelection SelectHostVulkanIcd(
    const std::vector<HostGpu>& gpus,
    const std::vector<std::filesystem::path>& directories,
    bool prefer_discrete) {
  constexpr unsigned int kDiscreteFirst[] = {kPciVendorNvidia, kPciVendorAmd,
                                             kPciVendorIntel};
  constexpr unsigned int kIntegratedFirst[] = {
      kPciVendorIntel, kPciVendorNvidia, kPciVendorAmd};
  VulkanIcdSelection selection;
  for (const unsigned int vendor :
       prefer_discrete ? kDiscreteFirst : kIntegratedFirst) {
    // ANV and hasvk each claim only their own Intel generations.
    const bool pin_every_driver = vendor == kPciVendorIntel;
    for (const HostGpu& gpu : gpus) {
      if (gpu.vendor != vendor) {
        continue;
      }
      const std::vector<const char*> icds = VulkanIcdsFor(gpu);
      for (const char* icd : icds) {
        const std::string manifest = SelectVulkanIcdManifest(directories, icd);
        if (manifest.empty()) {
          continue;
        }
        if (!selection.manifest.empty()) {
          selection.manifest += ':';
        }
        selection.manifest += manifest;
        if (!pin_every_driver) {
          break;
        }
      }
      if (!selection.manifest.empty()) {
        selection.vendor = vendor;
        return selection;
      }
      selection.skipped.push_back(SkipReason(gpu, icds));
    }
  }
  return selection;
}

std::string SelectVulkanIcdManifest(
    const std::vector<std::filesystem::path>& directories,
    std::string_view vendor) {
  if (vendor.empty()) {
    return {};
  }
  for (const std::filesystem::path& directory : directories) {
    std::error_code error;
    std::vector<std::string> names;
    for (std::filesystem::directory_iterator iterator(directory, error), end;
         !error && iterator != end; iterator.increment(error)) {
      if (!iterator->is_regular_file(error)) {
        continue;
      }
      const std::string name = iterator->path().filename().string();
      if (name.find(".json") == std::string::npos ||
          name.find(vendor) == std::string::npos || ForeignArchitecture(name)) {
        continue;
      }
      names.push_back(name);
    }
    std::sort(names.begin(), names.end());
    std::string generic;
    for (const std::string& name : names) {
      const std::string path = (directory / name).string();
      if (access(path.c_str(), R_OK) != 0) {
        continue;
      }
      if (name.find(kNativeArchitecture) != std::string::npos) {
        return path;
      }
      if (generic.empty()) {
        generic = path;
      }
    }
    if (!generic.empty()) {
      return generic;
    }
  }
  return {};
}

std::vector<std::filesystem::path> HostLibraryDirectories(
    const std::filesystem::path& ld_so_conf) {
  std::vector<std::filesystem::path> directories;
  ReadLdSoConf(ld_so_conf, 0, &directories);
  for (const char* directory : kHostLibraryDirectories) {
    AddUnique(&directories, directory);
  }
  return directories;
}

std::string IcdManifestLibrary(const std::filesystem::path& manifest) {
  std::ifstream input(manifest);
  if (!input) {
    return {};
  }
  const nlohmann::json json = nlohmann::json::parse(input, nullptr, false);
  if (!json.is_object()) {
    return {};
  }
  const auto icd = json.find("ICD");
  if (icd == json.end() || !icd->is_object()) {
    return {};
  }
  const auto path = icd->find("library_path");
  if (path == icd->end() || !path->is_string()) {
    return {};
  }
  const std::string library = path->get<std::string>();
  if (library.empty() || library.front() == '/' ||
      library.find('/') == std::string::npos) {
    return library;
  }
  return (manifest.parent_path() / library).string();
}

HostIcdLoad ResolveHostIcdLibrary(
    const std::string& library,
    const std::vector<std::filesystem::path>& directories) {
  HostIcdLoad load;
  int pipe_fds[2];
  if (pipe2(pipe_fds, O_CLOEXEC) != 0) {
    return load;
  }
  std::fflush(nullptr);
  const pid_t child = fork();
  if (child < 0) {
    close(pipe_fds[0]);
    close(pipe_fds[1]);
    return load;
  }
  if (child == 0) {
    close(pipe_fds[0]);
    SilenceChildOutput();
    _exit(ResolveHostIcdLibraryInChild(library, directories, pipe_fds[1]));
  }
  close(pipe_fds[1]);
  int status = 0;
  const bool exited = WaitForChild(child, &status);
  // Non-blocking: a process the driver spawned may still hold the write end.
  fcntl(pipe_fds[0], F_SETFL, O_NONBLOCK);
  std::string output;
  char buffer[4096];
  for (;;) {
    const ssize_t count = read(pipe_fds[0], buffer, sizeof(buffer));
    if (count < 0 && errno == EINTR) {
      continue;
    }
    if (count <= 0) {
      break;
    }
    output.append(buffer, static_cast<std::size_t>(count));
  }
  close(pipe_fds[0]);
  if (!exited || !WIFEXITED(status)) {
    return load;
  }
  std::istringstream lines(output);
  std::string line;
  std::getline(lines, line);
  if (WEXITSTATUS(status) == kResolveLoads && line == "L") {
    load.outcome = HostIcdLoad::Outcome::kLoads;
    while (std::getline(lines, line)) {
      if (!line.empty()) {
        load.preloads.push_back(line);
      }
    }
  } else if (WEXITSTATUS(status) == kResolveFails && line == "F") {
    load.outcome = HostIcdLoad::Outcome::kFails;
    std::getline(lines, load.error);
  }
  return load;
}

bool LoadPinnedHostIcds(const std::string& manifests) {
  // The host's own ld.so finds every dependency through ld.so.cache; only the
  // AppImage's bundled linker misses directories such as Gentoo's
  // /usr/lib/llvm/<N>/lib64.
  if (!EnvSet("SHARUN_DIR")) {
    return true;
  }
  const auto started = std::chrono::steady_clock::now();
  const std::vector<std::filesystem::path> directories =
      HostLibraryDirectories("/etc/ld.so.conf");
  bool any_loads = false;
  std::string_view rest = manifests;
  while (!rest.empty()) {
    const std::size_t colon = rest.find(':');
    const std::string manifest(rest.substr(0, colon));
    rest = colon == std::string_view::npos ? std::string_view()
                                           : rest.substr(colon + 1);
    const std::string library = IcdManifestLibrary(manifest);
    if (library.empty()) {
      any_loads = true;  // Unreadable here; leave it to the loader.
      continue;
    }
    const HostIcdLoad load = ResolveHostIcdLibrary(library, directories);
    if (load.outcome == HostIcdLoad::Outcome::kUnknown) {
      std::fprintf(stderr, "  [runtime] vulkan: could not check %s\n",
                   library.c_str());
      any_loads = true;
      continue;
    }
    if (load.outcome == HostIcdLoad::Outcome::kFails) {
      std::fprintf(stderr, "  [runtime] vulkan: %s cannot load: %s\n",
                   library.c_str(), load.error.c_str());
      continue;
    }
    bool preloaded = true;
    for (const std::string& preload : load.preloads) {
      if (dlopen(preload.c_str(), RTLD_NOW | RTLD_LOCAL) == nullptr) {
        const char* reason = dlerror();
        std::fprintf(stderr, "  [runtime] vulkan: cannot load host %s: %s\n",
                     preload.c_str(), reason != nullptr ? reason : "");
        preloaded = false;
        break;
      }
      std::fprintf(stderr, "  [runtime] vulkan: loaded host %s for %s\n",
                   preload.c_str(), library.c_str());
    }
    any_loads = any_loads || preloaded;
  }
  std::fprintf(stderr, "  [runtime] vulkan: host driver check %lld ms\n",
               static_cast<long long>(
                   std::chrono::duration_cast<std::chrono::milliseconds>(
                       std::chrono::steady_clock::now() - started)
                       .count()));
  return any_loads;
}

bool ApplyGraphicsLaunchPolicy(RuntimeConfig* runtime_config,
                               std::string* error, HostVulkanProbe probe,
                               HostGpuDetector detect_gpus,
                               HostIcdLoader load_icds) {
  const RuntimeConfig& config = *runtime_config;
  if (!RuntimeConfig::IsValidPresentMode(config.present_mode())) {
    if (error != nullptr) *error = "cannot apply an invalid present mode";
    return false;
  }
  if (config.present_mode() != "auto" &&
      unsetenv("MESA_VK_WSI_PRESENT_MODE") != 0) {
    if (error != nullptr) *error = "cannot clear Mesa present mode override";
    return false;
  }
  if (config.graphics_backend() == GraphicsBackend::kUnknown) {
    if (error != nullptr) {
      *error = "cannot apply an unknown graphics backend";
    }
    return false;
  }

  const bool direct_vulkan =
      config.graphics_backend() == GraphicsBackend::kVulkan;
  if (!SetValue("MOCKTAIL_GRAPHICS_BACKEND",
                config.graphics_backend_name(), error) ||
      !SetValue("MOCKTAIL_PRELOAD_VULKAN_SHIM",
                direct_vulkan ? "1" : "0", error) ||
      !SetDefault("MOCKTAIL_REQUIRE_REAL_GRAPHICS", "1", error)) {
    return false;
  }

  if (IsStrictOpenGlName(config.graphics_backend_name()) &&
      (!SetValue("MOCKTAIL_DISABLE_AUTO_ANGLE_FALLBACK", "1", error) ||
       !SetValue("MOCKTAIL_SOFTWARE_WINDOW_FALLBACK", "0", error))) {
    return false;
  }

  if (!direct_vulkan) {
    return true;
  }
  const std::vector<HostGpu> gpus = detect_gpus();
  VulkanIcdPolicy icd;
  if (!ApplyVulkanIcdPolicy(gpus, load_icds, &icd, error)) {
    return false;
  }
  if (icd.vendor == 0 && !icd.user_pinned && probe != nullptr) {
    const auto probe_started = std::chrono::steady_clock::now();
    const HostVulkanDevices devices = probe();
    const long long probe_ms =
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - probe_started)
            .count();
    std::fprintf(stderr, "  [runtime] vulkan devices=%s (probe %lld ms)\n",
                 HostVulkanDevicesName(devices), probe_ms);
    if (devices == HostVulkanDevices::kNone ||
        devices == HostVulkanDevices::kSoftwareOnly) {
      std::fprintf(stderr,
                   "  [runtime] vulkan: no hardware Vulkan device; using the "
                   "OpenGL backend (set VK_DRIVER_FILES to force Vulkan)\n");
      runtime_config->UseGraphicsBackend("opengl");
      return ApplyGraphicsLaunchPolicy(runtime_config, error, nullptr,
                                       detect_gpus);
    }
  }
  const bool intel =
      icd.vendor == kPciVendorIntel ||
      (icd.vendor == 0 &&
       std::any_of(gpus.begin(), gpus.end(), [](const HostGpu& gpu) {
         return gpu.vendor == kPciVendorIntel;
       }));
  // Mesa's device-select layer is what honours DRI_PRIME and orders an
  // iGPU+dGPU pair on one Mesa ICD; keep it for a pinned AMD or Intel ICD.
  const bool mesa_pinned =
      icd.vendor == kPciVendorAmd || icd.vendor == kPciVendorIntel;
  return SetDefault("MOCKTAIL_CLIENT_SETTINGS_OVERRIDES_JSON",
                    kVulkanClientSettingsOverrides, error) &&
         (!intel ||
          SetDefault("ANV_SYS_MEM_LIMIT", AnvSysMemLimitPercent(), error)) &&
         (config.present_mode() != "auto" ||
          SetDefault("MESA_VK_WSI_PRESENT_MODE",
                     UnthrottledPresentation(config) ? "immediate" : "mailbox",
                     error)) &&
         // Move GEM_EXECBUFFER2 off the application thread onto Mesa's submit
         // worker so the render thread is not stuck in i915 ioctl.
         (!intel || SetDefault("MESA_VK_ENABLE_SUBMIT_THREAD", "1", error)) &&
         (mesa_pinned || SetDefault("NODEVICE_SELECT", "1", error));
}

}  // namespace runtime
}  // namespace mocktail
