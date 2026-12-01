#include "mocktail/vr/roblox_vr_device_bridge.h"

#include <elf.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cinttypes>
#include <cmath>
#include "mocktail/vr/openxr_backend.h"
#include "mocktail/vr/vr_pose_math.h"
#include <cstdarg>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <limits>
#include <optional>
#include <string>
#include <thread>

#include "vr/roblox_vr_device_bridge_internal.h"

namespace mocktail::vr {
namespace {

using internal::kConstructorContractSize;
using internal::kExpectedObjectType;
using internal::kEyeGetterContractSize;
using internal::kEyeGetterVtableSlot;
using internal::kEyeInitializerVtableSlot;
using internal::kFramebufferSlotOffset;
using internal::kGraphicsDeviceOffset;
using internal::kHeightOffset;
using internal::kInitializerContractSize;
using internal::kObjectNameOffset;
using internal::kObjectTypeOffset;
using internal::kReadyByteOffset;
using internal::kStateGetterContractSize;
using internal::kStateGetterVtableSlot;
using internal::kTextureSlotOffset;
using internal::kWidthOffset;

std::uintptr_t RelativeTarget(const std::uint8_t* displacement,
                              std::uintptr_t next_instruction_rva) {
  std::int32_t relative;
  std::memcpy(&relative, displacement, sizeof(relative));
  return static_cast<std::uintptr_t>(
      static_cast<std::int64_t>(next_instruction_rva) + relative);
}

std::atomic<RobloxVrDeviceBridge *> g_active_bridge{nullptr};
// Guest calls currently inside an interposed hook. Shutdown unpublishes the
// bridge and then waits for this to drain, so no hook ever dereferences a
// bridge that is being destroyed.
std::atomic<int> g_hook_calls{0};
struct HookCall {
  HookCall() { g_hook_calls.fetch_add(1, std::memory_order_seq_cst); }
  ~HookCall() { g_hook_calls.fetch_sub(1, std::memory_order_release); }
  HookCall(const HookCall&) = delete;
  HookCall& operator=(const HookCall&) = delete;
};
// Roblox's original getters, kept for the process lifetime (libroblox is
// never unloaded) so a hook still reachable after shutdown, or whose vtable
// could not be restored, always forwards instead of returning garbage.
std::atomic<void *(*)(void *, void *)> g_original_state_getter{nullptr};
std::atomic<void *(*)(void *, int)> g_original_eye_getter{nullptr};
// Evidence queries expose only the current native call's provenance. These
// pointers are identities for the layer, never retained/dereferenced by it.
thread_local void *g_initializing_object = nullptr;
thread_local void *g_eye_object = nullptr;
thread_local void *g_eye_framebuffer = nullptr;
thread_local int g_eye_index = -1;
thread_local bool g_thread_presented = false;
std::mutex g_native_pose_mutex;
ScriptedPoseSample g_native_pose;
using PointerFrameFn = void *(*)(void *, void *);
std::atomic<PointerFrameFn> g_pointer_original{nullptr};
// Whole instructions, no RIP-relative operands; shared sret prologue.
constexpr std::array<unsigned char, 15> kPointerPrologue = {
    0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56,
    0x41, 0x54, 0x53, 0x48, 0x83, 0xec, 0x70};
std::uintptr_t g_pointer_target = 0;

void AbsoluteJump(unsigned char *code, std::uintptr_t target) {
  const unsigned char opcode[6] = {0xff, 0x25, 0, 0, 0, 0};
  std::memcpy(code, opcode, 6);
  std::memcpy(code + 6, &target, 8);
}

extern "C" void *mocktail_vr_pointer_frame(void *result, void *service) {
  HookCall in_flight;
  auto original = g_pointer_original.load(std::memory_order_acquire);
  if (!original)
    return result;
  original(result, service);
  auto *bridge = g_active_bridge.load(std::memory_order_seq_cst);
  if (!bridge || !bridge->active()) return result;
  bridge->OnPointerFrameCall(result, service);
  return result;
}

bool SetCodeWritable(std::uintptr_t target, bool writable) {
  const auto page_size = static_cast<std::uintptr_t>(sysconf(_SC_PAGESIZE));
  if (!page_size)
    return false;
  const auto first = target & ~(page_size - 1);
  const auto end =
      (target + kPointerPrologue.size() + page_size - 1) & ~(page_size - 1);
  return mprotect(reinterpret_cast<void *>(first), end - first,
                  PROT_READ | PROT_EXEC | (writable ? PROT_WRITE : 0)) == 0;
}

bool InstallPointerHook(std::uintptr_t base, std::uintptr_t pointer_rva) {
  // The jump stays installed for the process lifetime (see
  // RestorePointerHook); a later activation reuses it.
  if (g_pointer_target)
    return g_pointer_target == base + pointer_rva;
  auto* target = reinterpret_cast<unsigned char*>(base + pointer_rva);
  if (std::memcmp(target, kPointerPrologue.data(), kPointerPrologue.size()) !=
      0)
    return false;
  const auto page_size = static_cast<std::size_t>(sysconf(_SC_PAGESIZE));
  auto *code = static_cast<unsigned char *>(
      mmap(nullptr, page_size, PROT_READ | PROT_WRITE,
           MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
  if (code == MAP_FAILED)
    return false;
  std::memcpy(code, target, kPointerPrologue.size());
  AbsoluteJump(code + kPointerPrologue.size(),
               base + pointer_rva + kPointerPrologue.size());
  if (mprotect(code, page_size, PROT_READ | PROT_EXEC) != 0 ||
      !SetCodeWritable(base + pointer_rva, true)) {
    munmap(code, page_size);
    return false;
  }
  g_pointer_original.store(reinterpret_cast<PointerFrameFn>(code),
                           std::memory_order_release);
  AbsoluteJump(target,
               reinterpret_cast<std::uintptr_t>(&mocktail_vr_pointer_frame));
  target[14] = 0x90;
  if (!SetCodeWritable(base + pointer_rva, false)) {
    std::memcpy(target, kPointerPrologue.data(), kPointerPrologue.size());
    (void)SetCodeWritable(base + pointer_rva, false);
    return false;
  }
  // Retain this single RX page for process lifetime: an in-flight guest call
  // may still be returning through it when the entrypoint is restored.
  g_pointer_target = base + pointer_rva;
  return true;
}

// Never rewrites the guest prologue: guest threads may be executing those
// bytes, and a torn 15-byte store would crash them. The installed jump stays;
// with no active bridge mocktail_vr_pointer_frame only forwards to the
// original code through the retained trampoline.
bool RestorePointerHook() { return true; }

Status InvalidArgument(std::string message) {
  return Status::Error(StatusCode::kInvalidArgument, std::move(message));
}

Status FailedPrecondition(std::string message) {
  return Status::Error(StatusCode::kFailedPrecondition, std::move(message));
}

std::uint64_t CurrentThreadId() {
  return static_cast<std::uint64_t>(syscall(SYS_gettid));
}

bool IsValidElfImage(std::uintptr_t image_base) {
  if (image_base == 0) {
    return false;
  }
  const auto *header = reinterpret_cast<const Elf64_Ehdr *>(image_base);
  return std::memcmp(header->e_ident, ELFMAG, SELFMAG) == 0 &&
         header->e_ident[EI_CLASS] == ELFCLASS64 && header->e_phoff != 0 &&
         header->e_phnum != 0;
}

bool IsProgramHeaderRange(std::uintptr_t image_base, std::uintptr_t rva,
                          std::size_t size, std::uint32_t type,
                          std::uint32_t required_flags) {
  if (!IsValidElfImage(image_base) || size == 0 ||
      rva > std::numeric_limits<std::uintptr_t>::max() - size) {
    return false;
  }
  const auto *header = reinterpret_cast<const Elf64_Ehdr *>(image_base);
  const auto *program_headers = reinterpret_cast<const Elf64_Phdr *>(
      image_base + static_cast<std::uintptr_t>(header->e_phoff));
  const std::uintptr_t range_end = rva + size;
  for (std::size_t index = 0; index < header->e_phnum; ++index) {
    const Elf64_Phdr &segment = program_headers[index];
    if (segment.p_type != type ||
        (segment.p_flags & required_flags) != required_flags ||
        segment.p_vaddr >
            std::numeric_limits<std::uintptr_t>::max() - segment.p_memsz) {
      continue;
    }
    const std::uintptr_t segment_end =
        static_cast<std::uintptr_t>(segment.p_vaddr + segment.p_memsz);
    if (rva >= segment.p_vaddr && range_end <= segment_end) {
      return true;
    }
  }
  return false;
}

bool IsExecutableImageRange(std::uintptr_t image_base, std::uintptr_t rva,
                            std::size_t size) {
  return IsProgramHeaderRange(image_base, rva, size, PT_LOAD, PF_R | PF_X);
}

bool IsWritableDataImageRange(std::uintptr_t image_base, std::uintptr_t rva,
                              std::size_t size) {
  return IsProgramHeaderRange(image_base, rva, size, PT_LOAD, PF_R | PF_W);
}

bool IsRelroImageRange(std::uintptr_t image_base, std::uintptr_t rva,
                       std::size_t size) {
  return IsProgramHeaderRange(image_base, rva, size, PT_GNU_RELRO, 0);
}

std::uintptr_t ImageSize(std::uintptr_t image_base) {
  const auto *header = reinterpret_cast<const Elf64_Ehdr *>(image_base);
  const auto *program_headers = reinterpret_cast<const Elf64_Phdr *>(
      image_base + static_cast<std::uintptr_t>(header->e_phoff));
  std::uintptr_t highest = 0;
  for (std::size_t index = 0; index < header->e_phnum; ++index) {
    const Elf64_Phdr &segment = program_headers[index];
    if (segment.p_type != PT_LOAD ||
        segment.p_vaddr >
            std::numeric_limits<std::uintptr_t>::max() - segment.p_memsz) {
      continue;
    }
    highest = std::max(highest, static_cast<std::uintptr_t>(segment.p_vaddr +
                                                            segment.p_memsz));
  }
  return highest;
}

bool IsCodePointerInImage(std::uintptr_t image_base, std::uintptr_t image_size,
                          std::uintptr_t address) {
  return address > image_base && image_size != 0 &&
         address - image_base < image_size;
}

bool SetVtableRangeWritable(std::uintptr_t *first_slot,
                            std::uintptr_t *last_slot_exclusive,
                            bool writable) {
  if (first_slot == nullptr || last_slot_exclusive <= first_slot) {
    return false;
  }
  const long page_size_value = sysconf(_SC_PAGESIZE);
  if (page_size_value <= 0) {
    return false;
  }
  const std::uintptr_t page_size = static_cast<std::uintptr_t>(page_size_value);
  const std::uintptr_t first = reinterpret_cast<std::uintptr_t>(first_slot);
  const std::uintptr_t last =
      reinterpret_cast<std::uintptr_t>(last_slot_exclusive);
  const std::uintptr_t page_begin = first - first % page_size;
  const std::uintptr_t page_end =
      ((last + page_size - 1) / page_size) * page_size;
  const int protection = writable ? PROT_READ | PROT_WRITE : PROT_READ;
  return mprotect(reinterpret_cast<void *>(page_begin), page_end - page_begin,
                  protection) == 0;
}

bool ContainsBytes(const std::uint8_t *code, std::size_t size,
                   const std::uint8_t *expected, std::size_t expected_size) {
  if (code == nullptr || expected == nullptr || expected_size == 0 ||
      expected_size > size) {
    return false;
  }
  for (std::size_t index = 0; index + expected_size <= size; ++index) {
    if (std::memcmp(code + index, expected, expected_size) == 0) {
      return true;
    }
  }
  return false;
}

template <typename Function> std::uintptr_t FunctionAddress(Function function) {
  return reinterpret_cast<std::uintptr_t>(function);
}

void Log(const char *format, ...) {
  std::va_list arguments;
  va_start(arguments, format);
  std::vfprintf(stderr, format, arguments);
  va_end(arguments);
  std::fflush(stderr);
}

std::uintptr_t* g_is_vr_app_build_slot = nullptr;
std::uintptr_t g_is_vr_app_build_original = 0;

// Aligned: Roblox calls this through a C++ member function pointer, which
// reads an odd address as a vtable offset. Unoptimized builds do not align.
extern "C" __attribute__((aligned(16))) bool mocktail_vr_is_vr_app_build(
    const void*) {
  HookCall in_flight;
  auto* bridge = g_active_bridge.load(std::memory_order_seq_cst);
  return bridge != nullptr && bridge->active();
}

void InstallIsVrAppBuildHook(std::uintptr_t image_base) {
  if (g_is_vr_app_build_slot != nullptr || !IsValidElfImage(image_base)) {
    return;
  }
  const std::uintptr_t image_size = ImageSize(image_base);
  const auto* header = reinterpret_cast<const Elf64_Ehdr*>(image_base);
  const auto* program_headers = reinterpret_cast<const Elf64_Phdr*>(
      image_base + static_cast<std::uintptr_t>(header->e_phoff));
  static constexpr std::uint8_t kLeaRdxRip[3] = {0x48, 0x8d, 0x15};
  static constexpr char kMethodName[] = "IsVRAppBuild";
  for (std::size_t index = 0; index < header->e_phnum; ++index) {
    const Elf64_Phdr& segment = program_headers[index];
    if (segment.p_type != PT_LOAD ||
        (segment.p_flags & (PF_R | PF_X)) != (PF_R | PF_X) ||
        segment.p_memsz < 21) {
      continue;
    }
    const auto* seg_begin =
        reinterpret_cast<const std::uint8_t*>(image_base + segment.p_vaddr);
    const std::size_t seg_size = static_cast<std::size_t>(segment.p_memsz);
    std::size_t offset = 14;
    while (offset + 7 <= seg_size) {
      const void* match =
          memmem(seg_begin + offset, seg_size - offset - 4, kLeaRdxRip,
                 sizeof(kLeaRdxRip));
      if (match == nullptr) {
        break;
      }
      const std::size_t idx =
          static_cast<const std::uint8_t*>(match) - seg_begin;
      offset = idx + 1;
      if (idx < 14 || seg_begin[idx - 7] != 0x48 ||
          seg_begin[idx - 6] != 0x8d || seg_begin[idx - 5] != 0x35 ||
          seg_begin[idx - 14] != 0x48 || seg_begin[idx - 13] != 0x8d ||
          seg_begin[idx - 12] != 0x3d) {
        continue;
      }
      const std::uintptr_t rdx_rva = segment.p_vaddr + idx;
      const std::uintptr_t str_rva =
          RelativeTarget(seg_begin + idx + 3, rdx_rva + 7);
      if (str_rva >= image_size || image_size - str_rva < sizeof(kMethodName) ||
          std::memcmp(reinterpret_cast<const void*>(image_base + str_rva),
                      kMethodName, sizeof(kMethodName)) != 0) {
        continue;
      }
      const std::uintptr_t desc_rva =
          RelativeTarget(seg_begin + idx - 11, rdx_rva - 7);
      const std::uintptr_t fn_rva =
          RelativeTarget(seg_begin + idx - 4, rdx_rva);
      if (!IsExecutableImageRange(image_base, fn_rva, 3)) {
        continue;
      }
      const std::uintptr_t expected_fn = image_base + fn_rva;
      // Roblox grew the descriptor by 0x20 bytes in 2.746 (+0xa8).
      for (std::size_t slot_off :
           {std::size_t{0x80}, std::size_t{0x88}, std::size_t{0xa8}}) {
        if (!IsWritableDataImageRange(image_base, desc_rva,
                                      slot_off + sizeof(std::uintptr_t))) {
          continue;
        }
        auto* slot =
            reinterpret_cast<std::uintptr_t*>(image_base + desc_rva + slot_off);
        if (*slot == expected_fn) {
          g_is_vr_app_build_original = expected_fn;
          g_is_vr_app_build_slot = slot;
          __atomic_store_n(slot, FunctionAddress(&mocktail_vr_is_vr_app_build),
                           __ATOMIC_RELEASE);
          Log("  [vr-device] interposed VRService::IsVRAppBuild descriptor "
              "at +0x%" PRIxPTR "\n",
              desc_rva + slot_off);
          return;
        }
      }
    }
  }
}

void RestoreIsVrAppBuildHook() {
  if (g_is_vr_app_build_slot != nullptr) {
    __atomic_store_n(g_is_vr_app_build_slot, g_is_vr_app_build_original,
                     __ATOMIC_RELEASE);
    g_is_vr_app_build_slot = nullptr;
    g_is_vr_app_build_original = 0;
  }
}

// HapticService:SetMotor on the hand motors: a level the game holds until it
// sets another. (HapticEffect output plays from SetMotorState instead.)
constexpr std::uint64_t kHapticLeaseNs = 50000000;
std::atomic<float> g_set_motor_level[2] = {};

void ApplyHandHaptics(int hand) {
  auto* backend = ActiveVrBackend();
  if (backend == nullptr) return;
  const float level = g_set_motor_level[hand].load(std::memory_order_relaxed);
  // A short lease, refreshed every engine frame, so a stalled or
  // disconnected engine never leaves a controller vibrating.
  if (level > 0)
    backend->RequestControllerHaptics(hand, level, kHapticLeaseNs, 0);
  else
    backend->StopControllerHaptics(hand);
}

void ResetHandHaptics() {
  for (int hand = 0; hand < 2; ++hand)
    g_set_motor_level[hand].store(0, std::memory_order_relaxed);
}

using SetMotorFn = void (*)(void* service, std::int32_t input_type,
                            std::int32_t motor, const void* values);
std::uintptr_t* g_set_motor_slot = nullptr;
// Kept for the process lifetime, like the getters: a call already past the
// slot load still forwards after the slot is restored.
std::atomic<SetMotorFn> g_set_motor_original{nullptr};
std::atomic<std::uintptr_t> g_motor_intensity_reader{0};
std::atomic<internal::MotorIntensityAbi> g_motor_intensity_abi{
    internal::MotorIntensityAbi::kNone};

// `values` is the guest's shared_ptr<const Tuple>; a Tuple starts with its
// std::vector<Variant>.
std::optional<float> ReadMotorIntensity(const void* values) {
  const auto reader = g_motor_intensity_reader.load(std::memory_order_acquire);
  if (reader == 0 || values == nullptr) return std::nullopt;
  const void* tuple = nullptr;
  std::memcpy(&tuple, values, sizeof(tuple));
  if (tuple == nullptr) return std::nullopt;
  const void* span[2] = {};
  std::memcpy(span, tuple, sizeof(span));
  // SetMotor rejects an empty tuple; the reader would read past it.
  if (span[0] == nullptr || span[0] == span[1]) return std::nullopt;
  float intensity = 0;
  switch (g_motor_intensity_abi.load(std::memory_order_acquire)) {
  case internal::MotorIntensityAbi::kSharedTuple:
    intensity = reinterpret_cast<float (*)(const void*)>(reader)(values);
    break;
  case internal::MotorIntensityAbi::kTupleSpan:
    intensity = reinterpret_cast<float (*)(const void*, const void*)>(reader)(
        span[0], span[1]);
    break;
  case internal::MotorIntensityAbi::kNone:
    return std::nullopt;
  }
  if (!std::isfinite(intensity)) return 0.f;
  return std::clamp(intensity, 0.f, 1.f);
}

// Aligned for the same member function pointer reason as IsVRAppBuild.
extern "C" __attribute__((aligned(16))) void mocktail_vr_haptic_set_motor(
    void* service, std::int32_t input_type, std::int32_t motor,
    const void* values) {
  HookCall in_flight;
  if (const auto original =
          g_set_motor_original.load(std::memory_order_acquire)) {
    original(service, input_type, motor, values);
  }
  if (input_type != internal::kUserInputTypeGamepad1 ||
      (motor != internal::kVibrationMotorLeftHand &&
       motor != internal::kVibrationMotorRightHand)) {
    return;
  }
  auto* bridge = g_active_bridge.load(std::memory_order_seq_cst);
  if (bridge == nullptr || !bridge->active()) return;
  if (const auto intensity = ReadMotorIntensity(values)) {
    bridge->OnSetMotorCall(motor - internal::kVibrationMotorLeftHand,
                           *intensity);
  }
}

bool IsExecutableRva(std::uintptr_t image_base, std::uintptr_t rva) {
  return IsExecutableImageRange(image_base, rva, 1);
}

void InstallSetMotorHook(std::uintptr_t image_base) {
  if (g_set_motor_slot != nullptr || !IsValidElfImage(image_base)) return;
  const auto* image = reinterpret_cast<const std::uint8_t*>(image_base);
  const std::size_t image_size = ImageSize(image_base);
  const auto* header = reinterpret_cast<const Elf64_Ehdr*>(image_base);
  const auto* program_headers = reinterpret_cast<const Elf64_Phdr*>(
      image_base + static_cast<std::uintptr_t>(header->e_phoff));
  internal::MotorIntensityReader reader;
  std::uintptr_t descriptor = 0;
  for (std::size_t index = 0; index < header->e_phnum; ++index) {
    const Elf64_Phdr& segment = program_headers[index];
    if (segment.p_type != PT_LOAD ||
        (segment.p_flags & (PF_R | PF_X)) != (PF_R | PF_X)) {
      continue;
    }
    if (reader.abi == internal::MotorIntensityAbi::kNone) {
      reader = internal::FindMotorIntensityReader(
          image, image_size, segment.p_vaddr, segment.p_memsz);
    }
    if (descriptor == 0) {
      descriptor = internal::FindSetMotorDescriptor(
          image, image_size, segment.p_vaddr, segment.p_memsz);
    }
  }
  if (reader.abi == internal::MotorIntensityAbi::kNone ||
      !IsExecutableImageRange(image_base, reader.rva, 1) || descriptor == 0 ||
      !IsWritableDataImageRange(image_base, descriptor, 0xb8)) {
    Log("  [vr-device] SetMotor hand haptics unavailable: reader=+0x%" PRIxPTR
        " descriptor=+0x%" PRIxPTR "\n",
        reader.rva, descriptor);
    return;
  }
  const std::size_t slot_offset =
      internal::SetMotorDescriptorSlot(image_base, descriptor, &IsExecutableRva);
  if (slot_offset == 0) {
    Log("  [vr-device] SetMotor hand haptics unavailable: no method slot in "
        "descriptor +0x%" PRIxPTR "\n",
        descriptor);
    // Shows where a new build moved the method.
    for (std::size_t offset = 0x40; offset <= 0xc8; offset += 8) {
      std::uintptr_t value = 0;
      std::memcpy(&value,
                  reinterpret_cast<const void*>(image_base + descriptor + offset),
                  sizeof(value));
      const bool code = value > image_base && value % 2 == 0 &&
                        IsExecutableRva(image_base, value - image_base);
      Log("  [vr-device]   descriptor +0x%02zx = %s0x%" PRIxPTR "\n", offset,
          code ? "code +" : "", code ? value - image_base : value);
    }
    return;
  }
  auto* slot =
      reinterpret_cast<std::uintptr_t*>(image_base + descriptor + slot_offset);
  g_motor_intensity_reader.store(image_base + reader.rva,
                                 std::memory_order_release);
  g_motor_intensity_abi.store(reader.abi, std::memory_order_release);
  g_set_motor_original.store(reinterpret_cast<SetMotorFn>(*slot),
                             std::memory_order_release);
  g_set_motor_slot = slot;
  __atomic_store_n(slot, FunctionAddress(&mocktail_vr_haptic_set_motor),
                   __ATOMIC_RELEASE);
  Log("  [vr-device] interposed HapticService::SetMotor descriptor at +0x%" PRIxPTR
      " (hand motors -> OpenXR, reader +0x%" PRIxPTR ")\n",
      descriptor + slot_offset, reader.rva);
}

void RestoreSetMotorHook() {
  if (g_set_motor_slot != nullptr) {
    __atomic_store_n(
        g_set_motor_slot,
        reinterpret_cast<std::uintptr_t>(
            g_set_motor_original.load(std::memory_order_acquire)),
        __ATOMIC_RELEASE);
    g_set_motor_slot = nullptr;
  }
}

} // namespace

namespace internal {

constexpr VrBuildContract kContracts[] = {
    {"a67a91ef96c700c0730acd36a250c2f93cfafbc1",
     {0x7083a48, 0x549c884, 0x549cc66, 0x549cc56, 0x549cc88, 0x74d1640,
      0x190},
     0x6daad30,
     0x4fd8cb0,
     0x264bb76,
     0x3a0,
     0x74cf430,
     0x1e2fcf0,
     0x108,
     0x130,
     0x763fef8,
     0x74cf1e0,
     0x74cf458,
     0x74cfa10,
     "3222 (2.742.1059)"},
    // 2.746 dropped KeepHapticsOnMobileWhenGamepadConnected.
    {"1f8b6cc6597d6ae49104d32f0a30c79d029f400d",
     {0x6c33400, 0x500d640, 0x500da22, 0x500da12, 0x500da44, 0x6ed0dc0,
      0x1b0},
     0x695b0b0,
     0x4b3db74,
     0x21cc240,
     0x3a0,
     0x6ed07a8,
     0x1ac1df0,
     0x100,
     0x128,
     0,
     0x6ed0660,
     0x6ed07c0,
     0x6ed0a60,
     "20836 (2.746.1266)",
     0xd0},
    // 2.748 moved the eye initializer to vtable+0xe8 and dropped
    // SupportGenericHapticsOnVR and FixRegisterMotors.
    {"00ce2627eafafafe6257fdf5a544879fa2da7424",
     {0x6dac0f0, 0x51c44f0, 0x51c48d2, 0x51c48c2, 0x51c48f4, 0x7061fd8,
      0x1b0},
     0x6abfea0,
     0x4cfccec,
     0x21d9b14,
     0x3a0,
     0x7061ab0,
     0x1b293a0,
     0x100,
     0x128,
     0,
     0x7061920,
     0,
     0,
     "22294 (2.748.1527)",
     0xe8},
};

const VrBuildContract* FindVrBuildContract(std::string_view build_id) {
  for (const auto& contract : kContracts) {
    if (contract.build_id == build_id) return &contract;
  }
  return nullptr;
}

bool HasExpectedVrPointerContract(const std::uint8_t* code, std::size_t size,
                                  const VrBuildContract& contract) {
  if (code == nullptr || size < 0x1b2 ||
      std::memcmp(code, kPointerPrologue.data(), kPointerPrologue.size()) !=
          0 ||
      code[0x59] != 0xe8 || code[0x6d] != 0xff || code[0x6e] != 0x91) {
    return false;
  }
  // movsxd rax,[rsi+selector] at +0x24; movss xmm0,[r14+HeadScale] at +0x13d.
  static constexpr std::array<std::uint8_t, 3> kSelectorLoad = {0x48, 0x63,
                                                                0x86};
  static constexpr std::array<std::uint8_t, 5> kHeadScaleLoad = {
      0xf3, 0x41, 0x0f, 0x10, 0x86};
  if (std::memcmp(code + 0x24, kSelectorLoad.data(), kSelectorLoad.size()) !=
          0 ||
      std::memcmp(code + 0x13d, kHeadScaleLoad.data(),
                  kHeadScaleLoad.size()) != 0) {
    return false;
  }
  std::uint32_t camera_slot, selector, head_scale;
  std::memcpy(&camera_slot, code + 0x6f, sizeof(camera_slot));
  std::memcpy(&selector, code + 0x27, sizeof(selector));
  std::memcpy(&head_scale, code + 0x142, sizeof(head_scale));
  return RelativeTarget(code + 0x5a, contract.pointer_frame_rva + 0x5e) ==
             contract.workspace_getter_rva &&
         camera_slot == contract.camera_vtable_offset &&
         selector == contract.pointer_hand_selector_offset &&
         head_scale == contract.camera_head_scale_offset;
}

EyeResourceState InspectEyeResources(const void *object) {
  if (object == nullptr)
    return EyeResourceState::kInvalid;
  const auto *bytes = static_cast<const std::uint8_t *>(object);
  std::uintptr_t fb[2], tex[2];
  std::memcpy(&fb[0], bytes + kFramebufferSlotOffset, sizeof(fb[0]));
  std::memcpy(&fb[1], bytes + kFramebufferSlotOffset + kEyeSlotStride,
              sizeof(fb[1]));
  std::memcpy(&tex[0], bytes + kTextureSlotOffset, sizeof(tex[0]));
  std::memcpy(&tex[1], bytes + kTextureSlotOffset + kEyeSlotStride,
              sizeof(tex[1]));
  std::uint32_t width, height;
  std::memcpy(&width, bytes + kWidthOffset, sizeof(width));
  std::memcpy(&height, bytes + kHeightOffset, sizeof(height));
  if (width == 0 || height == 0 || width > 16384 || height > 16384)
    return EyeResourceState::kInvalid;
  if (bytes[kReadyByteOffset] == 0 && !fb[0] && !fb[1] && !tex[0] && !tex[1])
    return EyeResourceState::kEmpty;
  if (bytes[kReadyByteOffset] == 1 && fb[0] && fb[1] && tex[0] && tex[1] &&
      fb[0] != fb[1] && tex[0] != tex[1])
    return EyeResourceState::kReady;
  return EyeResourceState::kInvalid;
}

bool HasExpectedVrStateGetterContract(const std::uint8_t* code,
                                      std::size_t size,
                                      const VrBuildContract& contract) {
  // push rbp; mov rbp,rsp; push rbx; push rax; mov rbx,rdi; add rsi,0x14;
  // mov edx,0x138; call memcpy; mov rax,rbx; add rsp,8; pop rbx; pop rbp; ret
  static constexpr std::array<std::uint8_t, kStateGetterContractSize>
      kExpected = {0x55, 0x48, 0x89, 0xe5, 0x53, 0x50, 0x48, 0x89, 0xfb,
                   0x48, 0x83, 0xc6, 0x14, 0xba, 0x38, 0x01, 0x00, 0x00,
                   0xe8, 0xd3, 0xb5, 0x36, 0x03, 0x48, 0x89, 0xd8, 0x48,
                   0x83, 0xc4, 0x08, 0x5b, 0x5d, 0xc3};
  return code != nullptr && size >= kExpected.size() &&
         std::memcmp(code, kExpected.data(), 19) == 0 &&
         std::memcmp(code + 23, kExpected.data() + 23, 10) == 0 &&
         RelativeTarget(code + 19, contract.device.state_getter_rva + 23) ==
             contract.state_memcpy_rva;
}

bool HasExpectedVrEyeGetterContract(const std::uint8_t *code,
                                    std::size_t size) {
  // movsxd rax,esi; shl rax,4; mov rax,[rdi+rax+0x150]; ret
  static constexpr std::array<std::uint8_t, kEyeGetterContractSize> kExpected =
      {0x48, 0x63, 0xc6, 0x48, 0xc1, 0xe0, 0x04, 0x48,
       0x8b, 0x84, 0x07, 0x50, 0x01, 0x00, 0x00, 0xc3};
  return code != nullptr && size >= kExpected.size() &&
         std::memcmp(code, kExpected.data(), kExpected.size()) == 0;
}

bool HasExpectedVrConstructorContract(
    const std::uint8_t* code, std::size_t size,
    const compat::VrDebugDeviceBridgeProfile& profile) {
  static constexpr std::array<std::uint8_t, 29> kPrologue = {
      0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55,
      0x41, 0x54, 0x53, 0x48, 0x83, 0xec, 0x28, 0x49, 0x89, 0xcf,
      0x41, 0x89, 0xd4, 0x41, 0x89, 0xf5, 0x48, 0x89, 0xfb};
  // lea rax,[rip -> DebugDeviceVR vtable]; mov [rdi],rax
  static constexpr std::array<std::uint8_t, 3> kVtableStore = {0x48, 0x8d,
                                                               0x05};
  static constexpr std::array<std::uint8_t, 3> kVptrWrite = {0x48, 0x89, 0x07};
  // mov dword ptr [rdi+0x10], 6
  static constexpr std::array<std::uint8_t, 7> kTypeStore = {
      0xc7, 0x47, 0x10, 0x06, 0x00, 0x00, 0x00};
  // lea r14,[rdi+0x14]; mov edx,0x134 (state block memset)
  static constexpr std::array<std::uint8_t, 9> kStateMemset = {
      0x4c, 0x8d, 0x77, 0x14, 0xba, 0x34, 0x01, 0x00, 0x00};
  // mov [rbx+0x190],r13d ; mov [rbx+0x194],r12d
  static constexpr std::array<std::uint8_t, 14> kWidthHeightStore = {
      0x44, 0x89, 0xab, 0x90, 0x01, 0x00, 0x00,
      0x44, 0x89, 0xa3, 0x94, 0x01, 0x00, 0x00};
  // mov [rbx+0x198],r15 (graphics device captured from rcx)
  static constexpr std::array<std::uint8_t, 7> kDeviceStore = {
      0x4c, 0x89, 0xbb, 0x98, 0x01, 0x00, 0x00};
  if (code == nullptr || size < kConstructorContractSize) {
    return false;
  }
  return std::memcmp(code, kPrologue.data(), kPrologue.size()) == 0 &&
         std::memcmp(code + 43, kVtableStore.data(), kVtableStore.size()) ==
             0 &&
         RelativeTarget(code + 46, profile.constructor_rva + 50) ==
             profile.vtable_rva &&
         ContainsBytes(code, size, kVptrWrite.data(), kVptrWrite.size()) &&
         ContainsBytes(code, size, kTypeStore.data(), kTypeStore.size()) &&
         ContainsBytes(code, size, kStateMemset.data(), kStateMemset.size()) &&
         ContainsBytes(code, size, kWidthHeightStore.data(),
                       kWidthHeightStore.size()) &&
         ContainsBytes(code, size, kDeviceStore.data(), kDeviceStore.size());
}

bool HasExpectedVrEyeInitializerContract(
    const std::uint8_t *code, std::size_t size,
    const compat::VrDebugDeviceBridgeProfile &profile) {
  static constexpr std::array<std::uint8_t, 24> kPrologue = {
      0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54,
      0x53, 0x48, 0x81, 0xec, 0xa8, 0x00, 0x00, 0x00, 0x48, 0x89, 0xb5, 0x50};
  // mov cl,1; mov [rdi+0x147],cl; mov [rdi+0x94],cl; mov [rdi+0x144],cl
  static constexpr std::array<std::uint8_t, 20> kReadyBytes = {
      0xb1, 0x01, 0x88, 0x8f, 0x47, 0x01, 0x00, 0x00, 0x88, 0x8f,
      0x94, 0x00, 0x00, 0x00, 0x88, 0x8f, 0x44, 0x01, 0x00, 0x00};
  // lea rax,[rdi+0x170] (texture slots)
  static constexpr std::array<std::uint8_t, 7> kTextureSlotBase = {
      0x48, 0x8d, 0x87, 0x70, 0x01, 0x00, 0x00};
  // lea rax,[rdi+0x150] (framebuffer slots)
  static constexpr std::array<std::uint8_t, 7> kFramebufferSlotBase = {
      0x48, 0x8d, 0x87, 0x50, 0x01, 0x00, 0x00};
  // mov rsi,[rbp-0xb0]; mov rax,[rsi]; mov rax,[rax+createSlot]; call rax
  std::array<std::uint8_t, 13> device_call = {0x48, 0x8b, 0x06, 0x48, 0x8b,
                                              0x80, 0x00, 0x00, 0x00, 0x00,
                                              0x00, 0x00, 0x00};
  const std::uint32_t create_slot = static_cast<std::uint32_t>(
      profile.device_create_framebuffer_vtable_offset);
  device_call[6] = static_cast<std::uint8_t>(create_slot);
  device_call[7] = static_cast<std::uint8_t>(create_slot >> 8);
  device_call[8] = static_cast<std::uint8_t>(create_slot >> 16);
  device_call[9] = static_cast<std::uint8_t>(create_slot >> 24);
  // Two-iteration eye loop: mov r15d,1; test [rbp-0xa4],1; mov ecx,0; jne back
  static constexpr std::array<std::uint8_t, 15> kEyeLoopTail = {
      0x41, 0xbf, 0x01, 0x00, 0x00, 0x00, 0xf6, 0x85,
      0x5c, 0xff, 0xff, 0xff, 0x01, 0xb9, 0x00};
  if (code == nullptr || size < kInitializerContractSize) {
    return false;
  }
  return std::memcmp(code, kPrologue.data(), kPrologue.size()) == 0 &&
         ContainsBytes(code, size, kReadyBytes.data(), kReadyBytes.size()) &&
         ContainsBytes(code, size, kTextureSlotBase.data(),
                       kTextureSlotBase.size()) &&
         ContainsBytes(code, size, kFramebufferSlotBase.data(),
                       kFramebufferSlotBase.size()) &&
         ContainsBytes(code, size, device_call.data(), 10) &&
         ContainsBytes(code, size, kEyeLoopTail.data(), kEyeLoopTail.size());
}

bool HasExpectedVrDebugDeviceVtable(
    const std::uintptr_t *vtable, std::uintptr_t image_base,
    const compat::VrDebugDeviceBridgeProfile &profile,
    std::size_t eye_initializer_slot) {
  return vtable != nullptr && image_base != 0 &&
         vtable[kStateGetterVtableSlot / sizeof(std::uintptr_t)] ==
             image_base + profile.state_getter_rva &&
         vtable[kEyeGetterVtableSlot / sizeof(std::uintptr_t)] ==
             image_base + profile.eye_getter_rva &&
         vtable[eye_initializer_slot / sizeof(std::uintptr_t)] ==
             image_base + profile.eye_initializer_rva;
}

} // namespace internal

namespace {

// Guest-callable interposed vtable entries. The guest Android ABI for these
// methods is SysV amd64: the state getter is sret (rdi = hidden 0x138-byte
// result buffer, rsi = device object, returns the buffer) and the eye getter
// takes (rdi = device object, esi = eye index) and returns the framebuffer
// object pointer.
extern "C" void mocktail_vr_debug_device_haptics(void* object, int hand, float amplitude) {
  HookCall in_flight;
  if (auto* bridge = g_active_bridge.load(std::memory_order_seq_cst))
    bridge->OnHapticsCall(object, hand, amplitude);
}

extern "C" void *mocktail_vr_debug_device_state_getter(void *result_buffer,
                                                       void *device_object) {
  HookCall in_flight;
  RobloxVrDeviceBridge *bridge =
      g_active_bridge.load(std::memory_order_seq_cst);
  if (bridge != nullptr) {
    bridge->OnStateGetterCall(result_buffer, device_object);
  } else if (const auto original =
                 g_original_state_getter.load(std::memory_order_acquire)) {
    // Bridge gone but the slot still points here: Roblox's own answer.
    original(result_buffer, device_object);
  }
  return result_buffer;
}

extern "C" void *mocktail_vr_debug_device_eye_getter(void *device_object,
                                                     int eye_index) {
  HookCall in_flight;
  RobloxVrDeviceBridge *bridge =
      g_active_bridge.load(std::memory_order_seq_cst);
  const auto original = g_original_eye_getter.load(std::memory_order_acquire);
  void *framebuffer =
      original != nullptr ? original(device_object, eye_index) : nullptr;
  if (bridge != nullptr) {
    bridge->OnEyeGetterCall(device_object, eye_index, framebuffer);
  }
  return framebuffer;
}

} // namespace

extern "C" void *mocktail_vr_initializing_object() {
  return g_initializing_object;
}

extern "C" bool mocktail_vr_current_eye(void **self, int *eye,
                                        void **framebuffer) {
  *self = g_eye_object;
  *eye = g_eye_index;
  *framebuffer = g_eye_framebuffer;
  return g_eye_object != nullptr && g_eye_index >= 0 &&
         g_eye_framebuffer != nullptr;
}

extern "C" void mocktail_vr_consume_eye() {
  g_eye_object = nullptr;
  g_eye_framebuffer = nullptr;
  g_eye_index = -1;
}

extern "C" void mocktail_vr_note_host_present_begin() {
  HookCall in_flight;
  RobloxVrDeviceBridge *bridge =
      g_active_bridge.load(std::memory_order_seq_cst);
  if (bridge != nullptr) {
    bridge->NoteHostPresent();
  }
}

const compat::VrDebugDeviceBridgeProfile* FindRobloxVrDeviceProfile(
    std::string_view build_id) {
  const auto* contract = internal::FindVrBuildContract(build_id);
  return contract == nullptr ? nullptr : &contract->device;
}

std::string DescribeSupportedVrBuilds() {
  std::string description;
  const std::size_t count = std::size(internal::kContracts);
  for (std::size_t index = 0; index < count; ++index) {
    if (index > 0) description += index + 1 == count ? " and " : ", ";
    description += internal::kContracts[index].version;
  }
  return description;
}

namespace internal {

int ReadPointerHandIndex(const void* service, const VrBuildContract& contract) {
  int index = 0;
  std::memcpy(&index,
              static_cast<const unsigned char*>(service) +
                  contract.pointer_hand_selector_offset,
              sizeof(index));
  return index;
}

float ReadCameraHeadScale(const void* camera, const VrBuildContract& contract) {
  float scale = 0.f;
  std::memcpy(&scale,
              static_cast<const unsigned char*>(camera) +
                  contract.camera_head_scale_offset,
              sizeof(scale));
  return scale;
}

bool EnableNamedFastFlag(std::uintptr_t image_base, std::uintptr_t rva,
                         std::string_view name) {
  constexpr std::size_t kNamePointerOffset = 8;
  if (rva == 0 || !IsWritableDataImageRange(
                      image_base, rva, kNamePointerOffset + sizeof(void*))) {
    return false;
  }
  std::uintptr_t name_address = 0;
  std::memcpy(&name_address,
              reinterpret_cast<const void*>(image_base + rva +
                                            kNamePointerOffset),
              sizeof(name_address));
  // The stored name is NUL-terminated, so a longer flag name never matches.
  if (name_address < image_base ||
      !IsProgramHeaderRange(image_base, name_address - image_base,
                            name.size() + 1, PT_LOAD, PF_R)) {
    return false;
  }
  const auto* stored = reinterpret_cast<const char*>(name_address);
  if (std::memcmp(stored, name.data(), name.size()) != 0 ||
      stored[name.size()] != '\0') {
    return false;
  }
  *reinterpret_cast<std::uint8_t*>(image_base + rva) = 1;
  return true;
}

MotorIntensityReader FindMotorIntensityReader(const std::uint8_t* image,
                                              std::size_t image_size,
                                              std::uintptr_t scan_rva,
                                              std::size_t scan_size) {
  // cmp esi,0xc; jne rel32; cmp edx,1; je rel8; test edx,edx; jne rel8
  static constexpr std::uint8_t kDispatch[] = {0x83, 0xfe, 0x0c, 0x0f, 0x85};
  static constexpr std::size_t kDispatchSize = 18;
  // 3222: lea r15,[rbp+disp8]; mov rdi,r15 (a copy of the shared_ptr).
  static constexpr std::uint8_t kSharedTuple[] = {0x4c, 0x89, 0xff, 0xe8};
  // 2998: mov rdi,[rax]; mov rsi,[rax+8] (the tuple's begin and end).
  static constexpr std::uint8_t kTupleSpan[] = {0x48, 0x8b, 0x38, 0x48,
                                                0x8b, 0x70, 0x08, 0xe8};
  // movss [r14+0x54],xmm0: the Large motor store after the call.
  static constexpr std::uint8_t kLargeStore[] = {0xf3, 0x41, 0x0f, 0x11,
                                                 0x46, 0x54};
  static constexpr std::size_t kCallWindow = 48;
  // Longest read past a window offset: the span setup, rel32 and the store.
  static constexpr std::size_t kWindowTail =
      sizeof(kTupleSpan) + 4 + sizeof(kLargeStore);
  if (scan_rva > image_size || scan_size > image_size - scan_rva) return {};
  MotorIntensityReader found;
  int matches = 0;
  for (std::size_t at = scan_rva;
       at + kDispatchSize + kCallWindow + kWindowTail <= scan_rva + scan_size;
       ++at) {
    const std::uint8_t* code = image + at;
    if (std::memcmp(code, kDispatch, sizeof(kDispatch)) != 0 ||
        code[9] != 0x83 || code[10] != 0xfa || code[11] != 0x01 ||
        code[12] != 0x74 || code[14] != 0x85 || code[15] != 0xd2 ||
        code[16] != 0x75) {
      continue;
    }
    for (std::size_t offset = kDispatchSize; offset < kDispatchSize + kCallWindow;
         ++offset) {
      MotorIntensityAbi abi = MotorIntensityAbi::kNone;
      std::size_t call = 0;
      if (std::memcmp(code + offset, kSharedTuple, sizeof(kSharedTuple)) == 0) {
        abi = MotorIntensityAbi::kSharedTuple;
        call = offset + sizeof(kSharedTuple) - 1;
      } else if (std::memcmp(code + offset, kTupleSpan, sizeof(kTupleSpan)) ==
                 0) {
        abi = MotorIntensityAbi::kTupleSpan;
        call = offset + sizeof(kTupleSpan) - 1;
      } else {
        continue;
      }
      if (std::memcmp(code + call + 5, kLargeStore, sizeof(kLargeStore)) != 0) {
        break;
      }
      found = {RelativeTarget(code + call + 1, at + call + 5), abi};
      ++matches;
      break;
    }
  }
  if (matches != 1 || found.rva >= image_size) return {};
  return found;
}

std::uintptr_t FindSetMotorDescriptor(const std::uint8_t* image,
                                      std::size_t image_size,
                                      std::uintptr_t scan_rva,
                                      std::size_t scan_size) {
  static constexpr char kName[] = "SetMotor";
  if (scan_rva > image_size || scan_size > image_size - scan_rva) return 0;
  std::uintptr_t found = 0;
  int matches = 0;
  // lea rdi,[rip+descriptor]; lea rdx,[rip+"SetMotor"]
  for (std::size_t at = scan_rva; at + 14 <= scan_rva + scan_size; ++at) {
    const std::uint8_t* code = image + at;
    if (code[0] != 0x48 || code[1] != 0x8d || code[2] != 0x3d ||
        code[7] != 0x48 || code[8] != 0x8d || code[9] != 0x15) {
      continue;
    }
    const std::uintptr_t name = RelativeTarget(code + 10, at + 14);
    if (name >= image_size || image_size - name < sizeof(kName) ||
        std::memcmp(image + name, kName, sizeof(kName)) != 0) {
      continue;
    }
    found = RelativeTarget(code + 3, at + 7);
    ++matches;
  }
  return matches == 1 ? found : 0;
}

std::size_t SetMotorDescriptorSlot(std::uintptr_t image_base,
                                   std::uintptr_t descriptor_rva,
                                   bool (*is_code)(std::uintptr_t image_base,
                                                   std::uintptr_t rva)) {
  // Roblox grows this descriptor between builds; 2.746 added 0x20 bytes.
  for (const std::size_t slot :
       {std::size_t{0x80}, std::size_t{0x88}, std::size_t{0xa8}}) {
    std::uintptr_t function = 0;
    std::uintptr_t adjust = 0;
    std::memcpy(&function,
                reinterpret_cast<const void*>(image_base + descriptor_rva +
                                              slot),
                sizeof(function));
    std::memcpy(&adjust,
                reinterpret_cast<const void*>(image_base + descriptor_rva +
                                              slot + sizeof(function)),
                sizeof(adjust));
    // An odd pointer is a virtual-call offset, not code.
    if (function > image_base && function % 2 == 0 && adjust == 0 &&
        is_code(image_base, function - image_base)) {
      return slot;
    }
  }
  return 0;
}

float GetHandPitchOffsetDeg() {
  static const float offset = [] {
    if (const char* env = std::getenv("MOCKTAIL_VR_HAND_PITCH_OFFSET")) {
      char* end = nullptr;
      const float val = std::strtof(env, &end);
      if (end != env && std::isfinite(val)) {
        Log("  [vr-device] hand pitch offset (MOCKTAIL_VR_HAND_PITCH_OFFSET): %.1f deg\n", val);
        return val;
      }
    }
    // Default -20 deg matches user preference for controller/laser pitch.
    return -20.f;
  }();
  return offset;
}

namespace {
// Engine default hand pitch; replaced by the guest's stored value once read.
std::atomic<float> g_native_hand_pitch_deg{20.f};
}  // namespace

void NoteNativeHandPitchDeg(int degrees) {
  if (std::abs(degrees) <= 360)
    g_native_hand_pitch_deg.store(static_cast<float>(degrees),
                                  std::memory_order_relaxed);
}

float NativeHandPitchDeg() {
  return g_native_hand_pitch_deg.load(std::memory_order_relaxed);
}

float GetTotalHandPitchDeg(float native_pitch_deg) {
  static const std::optional<float> override_deg =
      []() -> std::optional<float> {
    if (const char* env = std::getenv("MOCKTAIL_VR_HAND_PITCH")) {
      char* end = nullptr;
      const float val = std::strtof(env, &end);
      if (end != env && std::isfinite(val)) {
        Log("  [vr-device] hand pitch override (MOCKTAIL_VR_HAND_PITCH): %.1f deg\n", val);
        return val;
      }
    }
    return std::nullopt;
  }();
  // Cancel the pitch the engine itself applies (read from the guest, not
  // assumed), then add the configurable offset.
  return override_deg ? *override_deg
                      : native_pitch_deg + GetHandPitchOffsetDeg();
}

pose::Quat ComputeHandRecordOrientation(const VrHandPose& source,
                                        float native_pitch_deg) {
  const float total_pitch_deg = GetTotalHandPitchDeg(native_pitch_deg);

  static const bool use_grip = [] {
    if (const char* env = std::getenv("MOCKTAIL_VR_HAND_POSE_SOURCE")) {
      if (std::strcmp(env, "grip") == 0) {
        Log("  [vr-device] hand pose source override: grip\n");
        return true;
      }
    }
    return false;
  }();

  if (!source.aim_valid && !use_grip) {
    pose::Quat grip{};
    if (pose::QuatNormalize(
            {source.grip_orientation[0], source.grip_orientation[1],
             source.grip_orientation[2], source.grip_orientation[3]},
            &grip)) {
      return grip;
    }
    return {source.grip_orientation[0], source.grip_orientation[1],
            source.grip_orientation[2], source.grip_orientation[3]};
  }

  pose::Quat base_ori{};
  bool have_base = false;
  if (!use_grip && source.aim_valid) {
    float aim_norm = 0.f;
    bool aim_finite = true;
    for (float v : source.aim_orientation) {
      aim_finite = aim_finite && std::isfinite(v);
      aim_norm += v * v;
    }
    if (aim_finite && aim_norm >= 0.99f && aim_norm <= 1.01f) {
      have_base = pose::QuatNormalize(
          {source.aim_orientation[0], source.aim_orientation[1],
           source.aim_orientation[2], source.aim_orientation[3]},
          &base_ori);
    }
  }
  // The grip source, or an unusable aim pose: rotate from the grip pose.
  // (base_ori starts as identity, so a norm check alone never caught this.)
  if (!have_base) {
    if (!pose::QuatNormalize(
            {source.grip_orientation[0], source.grip_orientation[1],
             source.grip_orientation[2], source.grip_orientation[3]},
            &base_ori)) {
      base_ori = {0.f, 0.f, 0.f, 1.f};
    }
  }

  const float half_angle = total_pitch_deg * pose::kPi / 360.f;
  return pose::QuatMultiply(
      base_ori, {std::sin(half_angle), 0.f, 0.f, std::cos(half_angle)});
}

}  // namespace internal

RobloxVrDeviceBridge::~RobloxVrDeviceBridge() {
  Shutdown();
  RobloxVrDeviceBridge *expected = this;
  (void)g_active_bridge.compare_exchange_strong(
      expected, nullptr, std::memory_order_acq_rel, std::memory_order_acquire);
}

void RobloxVrDeviceBridge::OnPointerFrameCall(void* result, void* service) {
  if (!active() || contract_ == nullptr) return;
  ScriptedPoseSample native_pose;
  {
    std::lock_guard<std::mutex> lock(g_native_pose_mutex);
    native_pose = g_native_pose;
  }
  if (!native_pose.valid) return;
  auto* backend = ActiveVrBackend();
  if (!backend) return;
  const auto current = backend->PublishedHeadPose();
  if (!current.valid) return;
  const int index = internal::ReadPointerHandIndex(service, *contract_);
  if (index != 1 && index != 2) return;
  if (!current.hands[index - 1].aim_valid) return;
  const auto& hand = native_pose.hands[index - 1];
  if (!hand.grip_valid || !hand.aim_valid) return;
  const auto base = image_base();
  // Follow the same workspace/camera path as the guest pointer getter.
  auto get_workspace = reinterpret_cast<void* (*)(void*)>(
      base + contract_->workspace_getter_rva);
  void* workspace = get_workspace(service);
  if (!workspace) return;
  auto* vtable = *static_cast<std::uintptr_t**>(workspace);
  void* camera = reinterpret_cast<void* (*)(void*)>(
      vtable[contract_->camera_vtable_offset / sizeof(void*)])(workspace);
  if (!camera) return;
  const float scale = internal::ReadCameraHeadScale(camera, *contract_);
  int degrees = 0;
  std::memcpy(&degrees,
              reinterpret_cast<void*>(base + contract_->hand_pitch_storage_rva),
              4);
  internal::NoteNativeHandPitchDeg(degrees);
  {
    static std::atomic<float> last_scale{-1.f};
    const float previous = last_scale.exchange(scale);
    if (std::abs(previous - scale) > 1e-4f)
      std::fprintf(stderr,
                   "  [vr-device][evidence] camera HeadScale=%.4f hand_pitch=%d\n",
                   scale, degrees);
  }
  VrHandPose pointer_hand = hand;
  const pose::Quat pitched =
      internal::ComputeHandRecordOrientation(hand, static_cast<float>(degrees));
  pointer_hand.grip_orientation[0] = pitched.x;
  pointer_hand.grip_orientation[1] = pitched.y;
  pointer_hand.grip_orientation[2] = pitched.z;
  pointer_hand.grip_orientation[3] = pitched.w;
  // Apply the same hand pitch offset to aim orientation so that the native
  // pointer ray rotates in lockstep with the controller and laser beam.
  const float pitch_offset_rad =
      internal::GetHandPitchOffsetDeg() * pose::kPi / 180.f;
  const float half_pitch = pitch_offset_rad * 0.5f;
  const pose::Quat aim_rot = pose::QuatMultiply(
      {pointer_hand.aim_orientation[0], pointer_hand.aim_orientation[1],
       pointer_hand.aim_orientation[2], pointer_hand.aim_orientation[3]},
      {std::sin(half_pitch), 0.f, 0.f, std::cos(half_pitch)});
  pointer_hand.aim_orientation[0] = aim_rot.x;
  pointer_hand.aim_orientation[1] = aim_rot.y;
  pointer_hand.aim_orientation[2] = aim_rot.z;
  pointer_hand.aim_orientation[3] = aim_rot.w;
  // Keep ray origin identical to UserCFrame[hand].p (grip origin), so the
  // C++ pointer ray and Luau's LaserPointer share the exact same origin
  // with zero vertical or lateral offset.
  pointer_hand.aim_position[0] = pointer_hand.grip_position[0];
  pointer_hand.aim_position[1] = pointer_hand.grip_position[1];
  pointer_hand.aim_position[2] = pointer_hand.grip_position[2];

  if (internal::ApplyAimToWorldFrame(static_cast<float*>(result), pointer_hand,
                                     scale, -static_cast<float>(degrees),
                                     index - 1)) {
    static std::atomic<bool> logged[2]{};
    if (!logged[index - 1].exchange(true))
      std::fprintf(
          stderr, "  [vr-input] native menu pointer uses OpenXR aim: hand=%d\n",
          index - 1);
  }
}

Status RobloxVrDeviceBridge::Install(const compat::BuildProfile &profile) {
  if (installed_) {
    return FailedPrecondition("Roblox VR device bridge is already armed");
  }
  if (!profile.vr_debug_device_bridge.has_value()) {
    return FailedPrecondition(
        "experimental Roblox VR requires vr_debug_device_bridge metadata in "
        "the exact-build compatibility profile");
  }
  const auto* contract = internal::FindVrBuildContract(profile.elf_build_id);
  if (contract == nullptr) {
    return FailedPrecondition("VR is not verified for Roblox Build ID " +
                              profile.elf_build_id + "; VR supports builds " +
                              DescribeSupportedVrBuilds());
  }
  const auto& actual = *profile.vr_debug_device_bridge;
  const auto& expected_profile = contract->device;
  if (actual.vtable_rva != expected_profile.vtable_rva ||
      actual.constructor_rva != expected_profile.constructor_rva ||
      actual.state_getter_rva != expected_profile.state_getter_rva ||
      actual.eye_getter_rva != expected_profile.eye_getter_rva ||
      actual.eye_initializer_rva != expected_profile.eye_initializer_rva ||
      actual.emulator_flag_storage_rva !=
          expected_profile.emulator_flag_storage_rva ||
      actual.device_create_framebuffer_vtable_offset !=
          expected_profile.device_create_framebuffer_vtable_offset) {
    return FailedPrecondition(
        "VR metadata does not match the verified Build ID");
  }
  if (!profile.allow_host_abi_bridges) {
    return FailedPrecondition(
        "Roblox VR device bridge profile requires host ABI bridges");
  }

  RobloxVrDeviceBridge *expected = nullptr;
  if (!g_active_bridge.compare_exchange_strong(expected, this,
                                               std::memory_order_acq_rel,
                                               std::memory_order_acquire)) {
    return FailedPrecondition("another Roblox VR device bridge owns the "
                              "process");
  }
  profile_ = *profile.vr_debug_device_bridge;
  contract_ = contract;
  installed_ = true;
  std::fprintf(stderr,
               "  [vr-device] native stereo bridge armed for Build ID %s "
               "(vtable +0x28/+0x48 interposition; init phase: %s)\n",
               profile.elf_build_id.c_str(), "live render-thread state getter");
  return Status::Ok();
}

Status RobloxVrDeviceBridge::Activate(std::uintptr_t image_base) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (!installed_) {
    return FailedPrecondition("Roblox VR device bridge is not armed");
  }
  if (active_.load(std::memory_order_acquire)) {
    return image_base == image_base_.load(std::memory_order_relaxed)
               ? Status::Ok()
               : FailedPrecondition("Roblox VR device bridge saw a second "
                                    "image");
  }
  if (!IsValidElfImage(image_base)) {
    return InvalidArgument("libroblox image base is not a valid ELF64 image");
  }
  const std::size_t eye_initializer_slot = contract_->eye_initializer_vtable_slot;
  const std::uintptr_t largest_rva = std::max(
      {profile_.vtable_rva + eye_initializer_slot + sizeof(std::uintptr_t),
       profile_.constructor_rva + kConstructorContractSize,
       profile_.state_getter_rva + kStateGetterContractSize,
       profile_.eye_getter_rva + kEyeGetterContractSize,
       profile_.eye_initializer_rva + kInitializerContractSize,
       profile_.emulator_flag_storage_rva + 1, contract_->state_memcpy_rva + 1,
       contract_->pointer_frame_rva + 0x1b2,
       contract_->workspace_getter_rva + 1,
       contract_->hand_pitch_storage_rva + sizeof(int),
       contract_->haptic_sink_rva + 1,
       contract_->keep_haptics_flag_rva + 1,
       contract_->vr_haptics_flag_rva + 1,
       contract_->support_generic_haptics_flag_rva + 1,
       contract_->fix_register_motors_flag_rva + 1});
  if (image_base > std::numeric_limits<std::uintptr_t>::max() - largest_rva) {
    return InvalidArgument("VR device profile address overflows");
  }

  const std::uintptr_t vtable_rva_size =
      eye_initializer_slot + sizeof(std::uintptr_t);
  if (!IsRelroImageRange(image_base, profile_.vtable_rva, vtable_rva_size)) {
    return FailedPrecondition(
        "DebugDeviceVR vtable is not inside the verified RELRO range");
  }
  if (!IsExecutableImageRange(image_base, profile_.constructor_rva,
                              kConstructorContractSize) ||
      !IsExecutableImageRange(image_base, profile_.state_getter_rva,
                              kStateGetterContractSize) ||
      !IsExecutableImageRange(image_base, profile_.eye_getter_rva,
                              kEyeGetterContractSize) ||
      !IsExecutableImageRange(image_base, profile_.eye_initializer_rva,
                              kInitializerContractSize) ||
      !IsExecutableImageRange(image_base, contract_->state_memcpy_rva, 1) ||
      !IsExecutableImageRange(image_base, contract_->workspace_getter_rva, 1)) {
    return FailedPrecondition(
        "VR device profile functions are not in executable image ranges");
  }
  if (!IsWritableDataImageRange(image_base, profile_.emulator_flag_storage_rva,
                                1) ||
      !IsWritableDataImageRange(image_base, contract_->hand_pitch_storage_rva,
                                sizeof(int))) {
    return FailedPrecondition(
        "VR emulator flag storage is not in a writable data range");
  }

  const auto *vtable = reinterpret_cast<const std::uintptr_t *>(
      image_base + profile_.vtable_rva);
  if (!internal::HasExpectedVrDebugDeviceVtable(vtable, image_base, profile_,
                                                eye_initializer_slot)) {
    return FailedPrecondition(
        "DebugDeviceVR vtable does not match the Build-ID profile");
  }
  const auto *state_getter_code = reinterpret_cast<const std::uint8_t *>(
      image_base + profile_.state_getter_rva);
  const auto *eye_getter_code = reinterpret_cast<const std::uint8_t *>(
      image_base + profile_.eye_getter_rva);
  const auto *constructor_code = reinterpret_cast<const std::uint8_t *>(
      image_base + profile_.constructor_rva);
  const auto *initializer_code = reinterpret_cast<const std::uint8_t *>(
      image_base + profile_.eye_initializer_rva);
  if (!internal::HasExpectedVrStateGetterContract(
          state_getter_code, kStateGetterContractSize, *contract_) ||
      !internal::HasExpectedVrEyeGetterContract(eye_getter_code,
                                                kEyeGetterContractSize)) {
    return FailedPrecondition(
        "DebugDeviceVR getter machine contracts do not match the profile");
  }
  if (!internal::HasExpectedVrConstructorContract(
          constructor_code, kConstructorContractSize, profile_) ||
      !internal::HasExpectedVrEyeInitializerContract(
          initializer_code, kInitializerContractSize, profile_)) {
    return FailedPrecondition(
        "DebugDeviceVR constructor/initializer machine contracts do not "
        "match the profile");
  }

  if (!IsExecutableImageRange(image_base, contract_->pointer_frame_rva,
                              0x1b2) ||
      !internal::HasExpectedVrPointerContract(
          reinterpret_cast<const std::uint8_t*>(image_base +
                                                contract_->pointer_frame_rva),
          0x1b2, *contract_)) {
    return FailedPrecondition("VR pointer function contract mismatch");
  }
  if (vtable[3] != image_base + contract_->haptic_sink_rva ||
      !IsExecutableImageRange(image_base, contract_->haptic_sink_rva, 1) ||
      *reinterpret_cast<const unsigned char*>(
          image_base + contract_->haptic_sink_rva) != 0xc3) {
    return FailedPrecondition("VR haptic vtable contract mismatch");
  }
  image_base_.store(image_base, std::memory_order_relaxed);
  image_size_.store(ImageSize(image_base), std::memory_order_relaxed);
  vtable_ = reinterpret_cast<std::uintptr_t*>(image_base + profile_.vtable_rva);
  original_haptic_slot_ = vtable_[3];
  original_state_slot_ = vtable_[kStateGetterVtableSlot / sizeof(void *)];
  original_eye_slot_ = vtable_[kEyeGetterVtableSlot / sizeof(void *)];

  std::uintptr_t *first_slot = vtable_ + 3;
  std::uintptr_t *last_slot_exclusive =
      vtable_ + eye_initializer_slot / 8 + 1;
  if (!SetVtableRangeWritable(first_slot, last_slot_exclusive, true)) {
    vtable_ = nullptr;
    return Status::Error(StatusCode::kPlatformError,
                         "cannot make DebugDeviceVR vtable writable");
  }
  original_state_getter_.store(
      reinterpret_cast<StateGetterFn>(original_state_slot_),
      std::memory_order_release);
  original_eye_getter_.store(reinterpret_cast<EyeGetterFn>(original_eye_slot_),
                             std::memory_order_release);
  g_original_state_getter.store(
      reinterpret_cast<StateGetterFn>(original_state_slot_),
      std::memory_order_release);
  g_original_eye_getter.store(reinterpret_cast<EyeGetterFn>(original_eye_slot_),
                              std::memory_order_release);
  __atomic_store_n(&vtable_[3], FunctionAddress(&mocktail_vr_debug_device_haptics), __ATOMIC_RELEASE);
  __atomic_store_n(&vtable_[kStateGetterVtableSlot / 8],
                   FunctionAddress(&mocktail_vr_debug_device_state_getter),
                   __ATOMIC_RELEASE);
  __atomic_store_n(&vtable_[kEyeGetterVtableSlot / 8],
                   FunctionAddress(&mocktail_vr_debug_device_eye_getter),
                   __ATOMIC_RELEASE);
  if (!SetVtableRangeWritable(first_slot, last_slot_exclusive, false)) {
    __atomic_store_n(&vtable_[3], original_haptic_slot_, __ATOMIC_RELEASE);
    __atomic_store_n(&vtable_[kStateGetterVtableSlot / 8], original_state_slot_,
                     __ATOMIC_RELEASE);
    __atomic_store_n(&vtable_[kEyeGetterVtableSlot / 8], original_eye_slot_,
                     __ATOMIC_RELEASE);
    (void)SetVtableRangeWritable(first_slot, last_slot_exclusive, false);
    original_state_getter_.store(nullptr, std::memory_order_release);
    original_eye_getter_.store(nullptr, std::memory_order_release);
    vtable_ = nullptr;
    return Status::Error(StatusCode::kPlatformError,
                         "cannot restore DebugDeviceVR vtable RELRO "
                         "protection");
  }

  if (!InstallPointerHook(image_base, contract_->pointer_frame_rva)) {
    (void)RestoreVtableLocked();
    return FailedPrecondition("could not install verified VR aim pointer hook");
  }
  InstallIsVrAppBuildHook(image_base);
  ResetHandHaptics();
  InstallSetMotorHook(image_base);
  if (internal::EnableNamedFastFlag(image_base,
                                    contract_->keep_haptics_flag_rva,
                                    "KeepHapticsOnMobileWhenGamepadConnected")) {
    Log("  [vr-device] enabled KeepHapticsOnMobileWhenGamepadConnected at +0x%" PRIxPTR "\n",
        contract_->keep_haptics_flag_rva);
  }
  if (internal::EnableNamedFastFlag(image_base, contract_->vr_haptics_flag_rva,
                                    "VRHaptics")) {
    Log("  [vr-device] enabled VRHaptics at +0x%" PRIxPTR "\n",
        contract_->vr_haptics_flag_rva);
  }
  if (internal::EnableNamedFastFlag(image_base,
                                    contract_->support_generic_haptics_flag_rva,
                                    "SupportGenericHapticsOnVR")) {
    Log("  [vr-device] enabled SupportGenericHapticsOnVR at +0x%" PRIxPTR "\n",
        contract_->support_generic_haptics_flag_rva);
  }
  if (internal::EnableNamedFastFlag(image_base,
                                    contract_->fix_register_motors_flag_rva,
                                    "FixRegisterMotors")) {
    Log("  [vr-device] enabled FixRegisterMotors at +0x%" PRIxPTR "\n",
        contract_->fix_register_motors_flag_rva);
  }
  {
    std::lock_guard<std::mutex> pose_lock(g_native_pose_mutex);
    g_native_pose = {};
  }
  active_.store(true, std::memory_order_release);
  Log("  [vr-device] activated: DebugDeviceVR haptics/input/eyes +0x18/+0x28/+0x48 and aim pointer "
      "interposed at image base 0x%" PRIxPTR "\n",
      image_base);
  return Status::Ok();
}

void RobloxVrDeviceBridge::Shutdown() {
  if (!installed_) {
    return;
  }
  bool restored = true;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (active_.load(std::memory_order_acquire)) {
      active_.store(false, std::memory_order_release);
      restored = RestoreVtableLocked();
      Log("  [vr-device] shutdown: captured=%d initialized=%d "
          "eye0_calls=%" PRIu64 " eye1_calls=%" PRIu64 " presents=%" PRIu64
          " vtable_restored=%d\n",
          captured_device_count(), initialized_device_count(),
          eye_getter_call_count(0), eye_getter_call_count(1),
          present_count_.load(std::memory_order_relaxed), restored ? 1 : 0);
      vtable_ = nullptr;
      image_base_.store(0, std::memory_order_relaxed);
      image_size_.store(0, std::memory_order_relaxed);
    }
  }
  if (!restored) {
    std::fprintf(stderr, "  [vr-device] failed to restore DebugDeviceVR vtable "
                         "protection\n");
  }
  // Unpublish, then wait out guest calls already inside a hook: they hold a
  // raw pointer to this bridge. New calls see no bridge and only forward.
  RobloxVrDeviceBridge *expected = this;
  (void)g_active_bridge.compare_exchange_strong(
      expected, nullptr, std::memory_order_seq_cst, std::memory_order_seq_cst);
  const auto deadline =
      std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (g_hook_calls.load(std::memory_order_acquire) != 0 &&
         std::chrono::steady_clock::now() < deadline) {
    std::this_thread::yield();
  }
  if (g_hook_calls.load(std::memory_order_acquire) != 0) {
    std::fprintf(stderr, "  [vr-device] shutdown: a guest call is still "
                         "inside a VR hook after 2 s\n");
  }
  installed_ = false;
}

bool RobloxVrDeviceBridge::RestoreVtableLocked() {
  RestoreIsVrAppBuildHook();
  RestoreSetMotorHook();
  ResetHandHaptics();
  (void)RestorePointerHook();
  if (vtable_ == nullptr) {
    return false;
  }
  const std::size_t eye_initializer_slot =
      contract_ != nullptr ? contract_->eye_initializer_vtable_slot
                           : kEyeInitializerVtableSlot;
  std::uintptr_t *first_slot = vtable_ + 3;
  std::uintptr_t *last_slot_exclusive =
      vtable_ + eye_initializer_slot / 8 + 1;
  if (!SetVtableRangeWritable(first_slot, last_slot_exclusive, true)) {
    return false;
  }
  __atomic_store_n(&vtable_[3], original_haptic_slot_, __ATOMIC_RELEASE);
  __atomic_store_n(&vtable_[kStateGetterVtableSlot / 8], original_state_slot_,
                   __ATOMIC_RELEASE);
  __atomic_store_n(&vtable_[kEyeGetterVtableSlot / 8], original_eye_slot_,
                   __ATOMIC_RELEASE);
  return SetVtableRangeWritable(first_slot, last_slot_exclusive, false);
}

void RobloxVrDeviceBridge::NoteHostPresent() {
  if (!active_.load(std::memory_order_acquire)) {
    return;
  }
  const std::uint64_t thread_id = CurrentThreadId();
  std::uint64_t expected_thread = 0;
  if (present_thread_.compare_exchange_strong(expected_thread, thread_id,
                                              std::memory_order_acq_rel)) {
    Log("  [vr-device] render thread observed: tid=%" PRIu64 "\n", thread_id);
  }
  const std::uint64_t presents =
      present_count_.fetch_add(1, std::memory_order_relaxed) + 1;
  if (presents == 1) {
    Log("  [vr-device] first host present completed on tid=%" PRIu64 "\n",
        thread_id);
  }
  g_thread_presented = true;
  // SetMotor is a held level with no engine-side refresh; renew its lease.
  for (int hand = 0; hand < 2; ++hand) {
    if (g_set_motor_level[hand].load(std::memory_order_relaxed) > 0)
      ApplyHandHaptics(hand);
  }
  mocktail_vr_consume_eye();
}

bool RobloxVrDeviceBridge::ValidateObjectHeader(void *self) const {
  const std::uintptr_t base = image_base_.load(std::memory_order_acquire);
  if (self == nullptr || base == 0) {
    return false;
  }
  auto *bytes = static_cast<std::uint8_t *>(self);
  const std::uintptr_t vptr = *reinterpret_cast<const std::uintptr_t *>(bytes);
  if (vptr != base + profile_.vtable_rva) {
    return false;
  }
  const std::uint32_t type =
      *reinterpret_cast<const std::uint32_t *>(bytes + kObjectTypeOffset);
  if (type != kExpectedObjectType) {
    return false;
  }
  const char *name =
      *reinterpret_cast<const char *const *>(bytes + kObjectNameOffset);
  return name != nullptr && std::strcmp(name, "DebugDevice") == 0;
}

void *RobloxVrDeviceBridge::ValidatedGraphicsDevice(void *self) const {
  auto *bytes = static_cast<std::uint8_t *>(self);
  void *device =
      *reinterpret_cast<void *const *>(bytes + kGraphicsDeviceOffset);
  if (device == nullptr) {
    return nullptr;
  }
  const std::uintptr_t base = image_base_.load(std::memory_order_acquire);
  const std::uintptr_t size = image_size_.load(std::memory_order_acquire);
  const std::uintptr_t device_vtable =
      *reinterpret_cast<const std::uintptr_t *>(device);
  if (!IsCodePointerInImage(base, size, device_vtable)) {
    return nullptr;
  }
  const std::uintptr_t create_framebuffer =
      *reinterpret_cast<const std::uintptr_t *>(
          device_vtable + profile_.device_create_framebuffer_vtable_offset);
  if (!IsCodePointerInImage(base, size, create_framebuffer)) {
    return nullptr;
  }
  return device;
}

namespace {

struct GripCorrectionAngles {
  float pitch = 0.f;
  float yaw = 0.f;
  float roll = 0.f;
};

float ReadGripAngleEnv(const char *name) {
  const char *value = std::getenv(name);
  if (!value || !*value)
    return 0.f;
  char *end = nullptr;
  const float parsed = std::strtof(value, &end);
  if (end == value || !std::isfinite(parsed) || std::abs(parsed) > 180.f) {
    std::fprintf(stderr, "  [vr-input] ignoring invalid %s\n", name);
    return 0.f;
  }
  return parsed;
}

pose::Quat GripCorrection(int hand, bool *active) {
  static const GripCorrectionAngles angles = [] {
    GripCorrectionAngles result;
    result.pitch = ReadGripAngleEnv("MOCKTAIL_VR_GRIP_PITCH_DEG");
    result.yaw = ReadGripAngleEnv("MOCKTAIL_VR_GRIP_YAW_DEG");
    result.roll = ReadGripAngleEnv("MOCKTAIL_VR_GRIP_ROLL_DEG");
    if (result.pitch != 0.f || result.yaw != 0.f || result.roll != 0.f)
      std::fprintf(stderr,
                   "  [vr-input] grip correction: pitch=%.2f yaw=%.2f "
                   "roll=%.2f deg\n",
                   result.pitch, result.yaw, result.roll);
    return result;
  }();
  *active = angles.pitch != 0.f || angles.yaw != 0.f || angles.roll != 0.f;
  if (!*active)
    return {0, 0, 0, 1};
  const float mirror = hand == 0 ? -1.f : 1.f;
  const float half = pose::kPi / 360.f;
  const float px = angles.pitch * half;
  const float py = mirror * angles.yaw * half;
  const float pz = mirror * angles.roll * half;
  const pose::Quat rx{std::sin(px), 0, 0, std::cos(px)};
  const pose::Quat ry{0, std::sin(py), 0, std::cos(py)};
  const pose::Quat rz{0, 0, std::sin(pz), std::cos(pz)};
  return pose::QuatMultiply(pose::QuatMultiply(ry, rx), rz);
}

}

bool internal::ApplyAimToWorldFrame(float *frame, const VrHandPose &hand,
                                    float head_scale, float degrees,
                                    int hand_index) {
  if (!frame || !hand.grip_valid || !hand.aim_valid ||
      !std::isfinite(head_scale) || head_scale <= 0 ||
      !std::isfinite(degrees) || std::abs(degrees) > 360)
    return false;
  for (int i = 0; i < 12; ++i)
    if (!std::isfinite(frame[i]))
      return false;
  for (int i = 0; i < 3; ++i)
    if (!std::isfinite(hand.grip_position[i]) ||
        !std::isfinite(hand.aim_position[i]))
      return false;
  pose::Quat grip, aim;
  if (!pose::QuatNormalize({hand.grip_orientation[0], hand.grip_orientation[1],
                            hand.grip_orientation[2], hand.grip_orientation[3]},
                           &grip) ||
      !pose::QuatNormalize({hand.aim_orientation[0], hand.aim_orientation[1],
                            hand.aim_orientation[2], hand.aim_orientation[3]},
                           &aim))
    return false;
  bool corrected_hand = false;
  const pose::Quat correction = GripCorrection(hand_index, &corrected_hand);
  if (corrected_hand)
    grip = pose::QuatMultiply(grip, correction);
  const float angle = degrees * pose::kPi / 360.f;
  grip = pose::QuatMultiply(grip, {std::sin(angle), 0, 0, std::cos(angle)});
  const auto inverse = pose::QuatConjugate(grip);
  const auto delta = pose::QuatMultiply(inverse, aim);
  auto translation =
      pose::QuatRotate(inverse, {hand.aim_position[0] - hand.grip_position[0],
                                 hand.aim_position[1] - hand.grip_position[1],
                                 hand.aim_position[2] - hand.grip_position[2]});
  const float scale = (10.f / 3.f) * head_scale;
  const float offset[3] = {translation.x * scale, translation.y * scale,
                           translation.z * scale};
  float out[12];
  for (int col = 0; col < 3; ++col) {
    const auto axis =
        pose::QuatRotate(delta, {col == 0 ? 1.f : 0.f, col == 1 ? 1.f : 0.f,
                                 col == 2 ? 1.f : 0.f});
    const float component[3] = {axis.x, axis.y, axis.z};
    for (int row = 0; row < 3; ++row) {
      out[row * 3 + col] = 0;
      for (int k = 0; k < 3; ++k)
        out[row * 3 + col] += frame[row * 3 + k] * component[k];
    }
  }
  for (int row = 0; row < 3; ++row) {
    out[9 + row] = frame[9 + row];
    for (int k = 0; k < 3; ++k)
      out[9 + row] += frame[row * 3 + k] * offset[k];
  }
  for (float value : out)
    if (!std::isfinite(value))
      return false;
  std::memcpy(frame, out, sizeof(out));
  return true;
}

bool internal::ApplyXrPose(void *state, const ScriptedPoseSample &pose) {
  if (!state)
    return false;
  auto *bytes = static_cast<std::uint8_t *>(state);
  bytes[0] = 0;
  bytes[0x80] = bytes[0x132] = 0;
  const std::uint32_t changed = 0x0fffffff;
  std::memcpy(bytes + 0x84, &changed, sizeof(changed));
  std::memset(bytes + 0x88, 0, 28 * sizeof(float));
  // Hand records are cleared unless a tracked grip pose is supplied below.
  // Clearing the valid byte (never the whole record) makes the guest report
  // the hand as untracked instead of holding a stale pose. Index 3 is Floor.
  bytes[kExtraRecordOffset + kRecordValidOffset] = 0;
  bytes[kLeftHandRecordOffset + kRecordValidOffset] = 0;
  bytes[kRightHandRecordOffset + kRecordValidOffset] = 0;
  if (!pose.valid)
    return false;
  float norm = 0;
  for (float v : pose.orientation) {
    if (!std::isfinite(v))
      return false;
    norm += v * v;
  }
  if (norm < 0.99f || norm > 1.01f)
    return false;
  for (float v : pose.position)
    if (!std::isfinite(v))
      return false;
  for (int eye = 0; eye < 2; ++eye) {
    for (float v : pose.eye_offset[eye])
      if (!std::isfinite(v))
        return false;
    for (float v : pose.eye_fov[eye])
      if (!std::isfinite(v) || std::abs(v) >= pose::kMaxEyeFovAngle)
        return false;
  }
  bytes[0x80] = pose.valid && pose.controllers_connected;
  for (int channel = 0; channel < 28; ++channel) {
    const float raw = pose.controller_channels[channel];
    const float value =
        pose.valid && pose.controllers_connected && std::isfinite(raw)
            ? std::clamp(raw, -1.f, 1.f)
            : 0.f;
    std::memcpy(bytes + 0x88 + channel * 4, &value, sizeof(value));
  }
  bytes[0x132] = pose.valid && pose.controllers_connected;

  // World scale factor: scales spatial tracking metrics (head, hands, floor,
  // eye separation). Defaults to 1.0f (raw metres, unscaled); configurable
  // via MOCKTAIL_VR_WORLD_SCALE or MOCKTAIL_VR_EYE_OFFSET_SCALE.
  static const float world_scale = [] {
    for (const char* var : {"MOCKTAIL_VR_WORLD_SCALE", "MOCKTAIL_VR_EYE_OFFSET_SCALE"}) {
      if (const char *env = std::getenv(var)) {
        char *end = nullptr;
        const float value = std::strtof(env, &end);
        if (end != env && std::isfinite(value) && value > 0.f && value < 100.f) {
          Log("  [vr-device] world scale override (%s): %.4f\n", var, value);
          return value;
        }
      }
    }
    return 1.0f;
  }();

  // The verified guest pose helper applies metres-to-studs conversion.
  const float head_pos[3] = {pose.position[0] * world_scale,
                             pose.position[1] * world_scale,
                             pose.position[2] * world_scale};
  std::memcpy(bytes + 4, head_pos, sizeof(head_pos));
  std::memcpy(bytes + 0x10, pose.orientation, sizeof(pose.orientation));
  if (pose.floor_valid) {
    bool finite = true;
    float floor_norm = 0.f;
    for (float value : pose.floor_position) finite &= std::isfinite(value);
    for (float value : pose.floor_orientation) {
      finite &= std::isfinite(value);
      floor_norm += value * value;
    }
    if (finite && floor_norm >= .99f && floor_norm <= 1.01f) {
      const float floor_pos[3] = {pose.floor_position[0] * world_scale,
                                  pose.floor_position[1] * world_scale,
                                  pose.floor_position[2] * world_scale};
      std::memcpy(bytes + kExtraRecordOffset + kRecordPositionOffset,
                  floor_pos, sizeof(floor_pos));
      std::memcpy(bytes + kExtraRecordOffset + kRecordOrientationOffset,
                  pose.floor_orientation, sizeof(pose.floor_orientation));
      bytes[kExtraRecordOffset + kRecordValidOffset] = 1;
    }
  }
  // Tracked hands go into the same state copy the head uses, so the guest's
  // own conversion (10/3 studs) and -20 deg hand pitch offset apply once,
  // exactly as they do for the head. Grip is the held-object pose; a hand
  // without a valid grip pose stays marked untracked rather than being
  // fabricated at the origin.
  for (int hand = 0; hand < 2; ++hand) {
    const auto &source = pose.hands[hand];
    if (!source.grip_valid)
      continue;
    float hand_norm = 0;
    bool finite = true;
    for (float v : source.grip_position)
      finite = finite && std::isfinite(v);
    for (float v : source.grip_orientation) {
      finite = finite && std::isfinite(v);
      hand_norm += v * v;
    }
    if (!finite || hand_norm < 0.99f || hand_norm > 1.01f)
      continue;
    const pose::Quat pitched =
        ComputeHandRecordOrientation(source, NativeHandPitchDeg());
    float orientation[4] = {pitched.x, pitched.y, pitched.z, pitched.w};
    const std::size_t record =
        hand == 0 ? kLeftHandRecordOffset : kRightHandRecordOffset;
    const float grip_pos[3] = {source.grip_position[0] * world_scale,
                               source.grip_position[1] * world_scale,
                               source.grip_position[2] * world_scale};
    std::memcpy(bytes + record + kRecordPositionOffset, grip_pos,
                sizeof(grip_pos));
    bool corrected_hand = false;
    const pose::Quat correction = GripCorrection(hand, &corrected_hand);
    if (corrected_hand) {
      pose::Quat corrected;
      if (pose::QuatNormalize(
              pose::QuatMultiply({orientation[0], orientation[1],
                                  orientation[2], orientation[3]},
                                 correction),
              &corrected)) {
        orientation[0] = corrected.x;
        orientation[1] = corrected.y;
        orientation[2] = corrected.z;
        orientation[3] = corrected.w;
      }
    }
    std::memcpy(bytes + record + kRecordOrientationOffset, orientation,
                sizeof(orientation));
    bytes[record + kRecordValidOffset] = 1;
  }
  for (int eye = 0; eye < 2; ++eye) {
    const float offset[3] = {pose.eye_offset[eye][0] * world_scale,
                             pose.eye_offset[eye][1] * world_scale,
                             pose.eye_offset[eye][2] * world_scale};
    std::memcpy(bytes + 0xf8 + eye * 12, offset, sizeof(offset));
    const auto *fov = pose.eye_fov[eye];
    const float tangents[4] = {std::tan(fov[2]), -std::tan(fov[3]),
                               -std::tan(fov[0]), std::tan(fov[1])};
    std::memcpy(bytes + 0x110 + eye * 16, tangents, sizeof(tangents));
  }
  bytes[0] = 1;
  return true;
}

void RobloxVrDeviceBridge::OnHapticsCall(void *device_object, int hand,
                                         float amplitude) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (!active() || !ValidateObjectHeader(device_object) || hand < 0 || hand > 1)
    return;
  // Observed only. The engine pulls this every frame but with each mix
  // buffer's first sample, which it holds until the next buffer (~1 s): a
  // 50 ms click arrives as a 1 s buzz. The same HapticEffect output plays
  // sample by sample from SetMotorState in the HapticProtocol bridge.
  static std::atomic<bool> logged[2]{};
  if (amplitude > 0 && !logged[hand].exchange(true))
    Log("  [vr-input] native haptic callback observed: hand=%d "
        "amplitude=%.3f (played from SetMotorState instead)\n",
        hand, amplitude);
}

void RobloxVrDeviceBridge::OnSetMotorCall(int hand, float amplitude) {
  if (!active() || hand < 0 || hand > 1) return;
  static std::atomic<bool> logged[2]{};
  if (amplitude > 0 && !logged[hand].exchange(true))
    Log("  [vr-input] SetMotor hand haptics observed: hand=%d amplitude=%.3f\n",
        hand, amplitude);
  g_set_motor_level[hand].store(amplitude, std::memory_order_relaxed);
  ApplyHandHaptics(hand);
}

void RobloxVrDeviceBridge::OnStateGetterCall(void *result_buffer,
                                             void *device_object) {
  // Serialize initialization with all copies of readiness: the initializer
  // raises the guest ready byte before its resources have been allocated.
  std::lock_guard<std::mutex> lock(mutex_);
  if (active_.load(std::memory_order_acquire) && g_thread_presented &&
      ValidateObjectHeader(device_object) &&
      internal::InspectEyeResources(device_object) ==
          internal::EyeResourceState::kEmpty) {
    TryInitializeEyes(device_object);
  }
  const auto original = original_state_getter();
  if (original != nullptr)
    original(result_buffer, device_object);
  if (active_.load(std::memory_order_acquire) && result_buffer && original) {
    if (auto* backend = ActiveVrBackend()) {
      const auto pose = backend->PublishedHeadPose();
      {
        std::lock_guard<std::mutex> pose_lock(g_native_pose_mutex);
        g_native_pose = pose;
      }
      if (internal::ApplyXrPose(result_buffer, pose)) {
        backend->NotePoseApplied(device_object, pose.frame);
        static thread_local std::uint64_t last_logged = 0;
        if (pose.frame != last_logged && (pose.frame == 1 || pose.frame % 20 == 0)) {
          last_logged = pose.frame;
          Log("  [vr-device][evidence] pose-applied frame=%llu owner=%p "
              "pos=(%.4f,%.4f,%.4f) ori=(%.4f,%.4f,%.4f,%.4f) hands=%d/%d input=%d\n",
              static_cast<unsigned long long>(pose.frame), device_object,
              pose.position[0], pose.position[1], pose.position[2],
              pose.orientation[0], pose.orientation[1], pose.orientation[2], pose.orientation[3],
              pose.hands[0].grip_valid, pose.hands[1].grip_valid, pose.controllers_connected);
        }
      }
    }
  }
  if (active_.load(std::memory_order_acquire) && result_buffer != nullptr &&
      internal::InspectEyeResources(device_object) !=
          internal::EyeResourceState::kReady) {
    // Fail closed in the returned state, without changing guest ownership or
    // manufacturing readiness. Partial/failed resources must never be rendered.
    static_cast<std::uint8_t *>(
        result_buffer)[internal::kStateReadyOffsetInCopy] = 0;
  }
}

void RobloxVrDeviceBridge::TryInitializeEyes(void *self) {
  if (self == nullptr || !ValidateObjectHeader(self)) {
    Log("  [vr-device] eye-init aborted: object header no longer valid "
        "(self=%p)\n",
        self);
    return;
  }
  const auto *flag = reinterpret_cast<const std::uint8_t *>(
      image_base_.load(std::memory_order_acquire) +
      profile_.emulator_flag_storage_rva);
  if (*flag == 0) {
    bool expected = false;
    if (flag_warning_logged_.compare_exchange_strong(expected, true)) {
      Log("  [vr-device] eye-init deferred: FFlagDebugEnableVREmulator "
          "storage byte is 0\n");
    }
    return;
  }
  void *device = ValidatedGraphicsDevice(self);
  if (device == nullptr) {
    Log("  [vr-device] eye-init failed: graphics device at self+0x198 did "
        "not pass the machine contract (self=%p)\n",
        self);
    return;
  }
  captured_count_.fetch_add(1, std::memory_order_relaxed);
  auto *bytes = static_cast<std::uint8_t *>(self);
  Log("  [vr-device] captured DebugDeviceVR object self=%p device=%p\n", self,
      device);
  const auto initializer = reinterpret_cast<EyeInitializerFn>(
      image_base_.load(std::memory_order_acquire) +
      profile_.eye_initializer_rva);

  if (auto* backend = ActiveVrBackend()) {
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    if (backend->RecommendedEyeExtent(&width, &height)) {
      *reinterpret_cast<std::uint32_t*>(bytes + kWidthOffset) = width;
      *reinterpret_cast<std::uint32_t*>(bytes + kHeightOffset) = height;
      Log("  [vr-device][evidence] using OpenXR recommended eye extent %ux%u\n",
          width, height);
    }
  }

  Log("  [vr-device][evidence] eye-init-begin self=%p device=%p tid=%" PRIu64
      " presents=%" PRIu64 "\n",
      self, device, CurrentThreadId(),
      present_count_.load(std::memory_order_relaxed));
  g_initializing_object = self;
  initializer(self, device);
  g_initializing_object = nullptr;
  Log("  [vr-device][evidence] eye-init-returned self=%p\n", self);

  const std::uint8_t ready = bytes[kReadyByteOffset];
  const void *framebuffer0 =
      *reinterpret_cast<void *const *>(bytes + kFramebufferSlotOffset);
  const void *framebuffer1 = *reinterpret_cast<void *const *>(
      bytes + kFramebufferSlotOffset + internal::kEyeSlotStride);
  const void *texture0 =
      *reinterpret_cast<void *const *>(bytes + kTextureSlotOffset);
  const void *texture1 = *reinterpret_cast<void *const *>(
      bytes + kTextureSlotOffset + internal::kEyeSlotStride);
  const std::uint32_t width =
      *reinterpret_cast<const std::uint32_t *>(bytes + kWidthOffset);
  const std::uint32_t height =
      *reinterpret_cast<const std::uint32_t *>(bytes + kHeightOffset);
  const bool slots_valid = framebuffer0 != nullptr && framebuffer1 != nullptr &&
                           texture0 != nullptr && texture1 != nullptr &&
                           framebuffer0 != framebuffer1 && texture0 != texture1;
  if (ready == 1 && slots_valid &&
      internal::InspectEyeResources(self) ==
          internal::EyeResourceState::kReady) {
    initialized_count_.fetch_add(1, std::memory_order_relaxed);
    Log("  [vr-device][evidence] eye-init-complete self=%p ready=1 fb0=%p "
        "fb1=%p tex0=%p tex1=%p width=%u height=%u\n",
        self, framebuffer0, framebuffer1, texture0, texture1, width, height);
    const auto *eye0_view =
        reinterpret_cast<const float *>(bytes + internal::kEye0ViewOffset);
    const auto *eye1_view =
        reinterpret_cast<const float *>(bytes + internal::kEye1ViewOffset);
    const auto *eye0_projection = reinterpret_cast<const float *>(
        bytes + internal::kEye0ProjectionOffset);
    const auto *eye1_projection = reinterpret_cast<const float *>(
        bytes + internal::kEye1ProjectionOffset);
    const auto *field_of_view =
        reinterpret_cast<const float *>(bytes + internal::kFieldOfViewOffset);
    const float half_ipd = *reinterpret_cast<const float *>(
        bytes + internal::kHalfInterpupillaryOffset);
    Log("  [vr-device][evidence] eye-params self=%p eye0_view=(%.4f,%.4f,"
        "%.4f) eye1_view=(%.4f,%.4f,%.4f) eye0_proj=(%.4f,%.4f,%.4f,%.4f) "
        "eye1_proj=(%.4f,%.4f,%.4f,%.4f) fov_deg=(%.1f,%.1f,%.1f,%.1f) "
        "half_ipd=%.4f\n",
        self, eye0_view[0], eye0_view[1], eye0_view[2], eye1_view[0],
        eye1_view[1], eye1_view[2], eye0_projection[0], eye0_projection[1],
        eye0_projection[2], eye0_projection[3], eye1_projection[0],
        eye1_projection[1], eye1_projection[2], eye1_projection[3],
        field_of_view[0], field_of_view[1], field_of_view[2], field_of_view[3],
        half_ipd);
  } else {
    Log("  [vr-device][evidence] eye-init-failed self=%p ready=%u fb0=%p "
        "fb1=%p tex0=%p tex1=%p width=%u height=%u\n",
        self, ready, framebuffer0, framebuffer1, texture0, texture1, width,
        height);
  }
}

void RobloxVrDeviceBridge::OnEyeGetterCall(void *device_object, int eye_index,
                                           void *framebuffer) {
  if (!active_.load(std::memory_order_acquire)) {
    return;
  }
  if (eye_index < 0 || eye_index > 1) {
    Log("  [vr-device] eye getter called with unexpected index %d self=%p\n",
        eye_index, device_object);
    return;
  }
  g_eye_object = device_object;
  g_eye_framebuffer = framebuffer;
  g_eye_index = eye_index;
  const std::uint64_t calls =
      eye_call_totals_[eye_index].fetch_add(1, std::memory_order_relaxed) + 1;
  if (calls <= 4) {
    Log("  [vr-device][evidence] eye-getter self=%p eye=%d framebuffer=%p "
        "call=%" PRIu64 " tid=%" PRIu64 "\n",
        device_object, eye_index, framebuffer, calls, CurrentThreadId());
  } else if (calls % kEyeGetterSummaryInterval == 0) {
    Log("  [vr-device][evidence] eye-getter-summary self=%p eye0=%" PRIu64
        " eye1=%" PRIu64 " last_framebuffer=%p\n",
        device_object, eye_getter_call_count(0), eye_getter_call_count(1),
        framebuffer);
  }
}

int RobloxVrDeviceBridge::captured_device_count() const {
  return captured_count_.load(std::memory_order_relaxed);
}

int RobloxVrDeviceBridge::initialized_device_count() const {
  return initialized_count_.load(std::memory_order_relaxed);
}

std::uint64_t RobloxVrDeviceBridge::eye_getter_call_count(int eye_index) const {
  if (eye_index < 0 || eye_index > 1) {
    return 0;
  }
  return eye_call_totals_[eye_index].load(std::memory_order_relaxed);
}

Status NotifyRobloxVrImageLoaded(std::uintptr_t image_base) {
  RobloxVrDeviceBridge *bridge =
      g_active_bridge.load(std::memory_order_acquire);
  if (bridge == nullptr) {
    return Status::Ok();
  }
  if (image_base == 0) {
    return FailedPrecondition(
        "Roblox VR device bridge is armed but libroblox base is unknown");
  }
  return bridge->Activate(image_base);
}

bool NativeControllerInputActive() {
  auto* bridge = g_active_bridge.load(std::memory_order_acquire);
  return bridge && bridge->active() && ActiveVrBackend();
}

} // namespace mocktail::vr

extern "C" bool mocktail_vr_native_controller_input_active() {
  // Query through the bridge's public ownership API below.
  return mocktail::vr::NativeControllerInputActive();
}
