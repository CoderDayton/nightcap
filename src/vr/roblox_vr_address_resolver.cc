#include "vr/roblox_vr_address_resolver.h"

#include <elf.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cinttypes>
#include <cstdio>
#include <cstring>
#include <set>
#include <string_view>
#include <utility>

namespace mocktail::vr::internal {
namespace {

constexpr std::string_view kRttiName = "N3RBX8Graphics13DebugDeviceVRE";
constexpr std::string_view kEyeLabel = "VR Eye";
constexpr std::string_view kDeviceName = "DebugDevice";
constexpr std::string_view kEmulatorFlag = "DebugEnableVREmulator";
constexpr std::string_view kHandPitchFlag = "NewVRSystemHandPitch";
constexpr std::string_view kHapticsFlag = "VRHaptics";

constexpr std::size_t kMaxVtableScanBytes = 0x200;
constexpr std::size_t kMinVtableSlots = 16;
constexpr std::size_t kVtableRelroBytes = 0xE0;
constexpr std::uintptr_t kMaxFunctionBytes = 1 << 20;
constexpr std::uintptr_t kConstructorWindow = 0x10000;

std::uint32_t U32(const std::uint8_t* p) {
  std::uint32_t value;
  std::memcpy(&value, p, sizeof(value));
  return value;
}

std::string Hex(std::uintptr_t value) {
  char text[24];
  std::snprintf(text, sizeof(text), "0x%" PRIxPTR, value);
  return text;
}

std::int32_t I32(const std::uint8_t* p) {
  std::int32_t value;
  std::memcpy(&value, p, sizeof(value));
  return value;
}

const VrImageSegment* LoadFor(const VrImageView& view, std::uintptr_t rva,
                              std::size_t size) {
  for (const auto& segment : view.loads) {
    if (rva >= segment.vaddr && size <= segment.memsz &&
        rva - segment.vaddr <= segment.memsz - size) {
      return &segment;
    }
  }
  return nullptr;
}

const std::uint8_t* At(const VrImageView& view, std::uintptr_t rva,
                       std::size_t size) {
  return LoadFor(view, rva, size) != nullptr ? view.bytes + rva : nullptr;
}

// Function starts from the .eh_frame_hdr search table. A function ends where
// the next one starts, the last one at the end of its executable segment.
class FunctionTable {
 public:
  std::string Load(const VrImageView& view) {
    const std::uint8_t* header = At(view, view.eh_frame_hdr_rva, 12);
    if (header == nullptr || view.eh_frame_hdr_size < 12) {
      return ".eh_frame_hdr is missing";
    }
    if (header[0] != 1 || header[1] != 0x1b || header[2] != 0x03 ||
        header[3] != 0x3b) {
      return ".eh_frame_hdr uses an unsupported encoding";
    }
    const std::uint32_t count = U32(header + 8);
    if (count == 0 || count > (view.eh_frame_hdr_size - 12) / 8) {
      return ".eh_frame_hdr table size is invalid";
    }
    const std::uint8_t* table = At(view, view.eh_frame_hdr_rva + 12,
                                   static_cast<std::size_t>(count) * 8);
    if (table == nullptr) return ".eh_frame_hdr table is truncated";
    starts_.resize(count);
    for (std::uint32_t index = 0; index < count; ++index) {
      const std::int64_t start =
          static_cast<std::int64_t>(view.eh_frame_hdr_rva) +
          I32(table + static_cast<std::size_t>(index) * 8);
      if (start < 0) return ".eh_frame_hdr has a negative function start";
      starts_[index] = static_cast<std::uintptr_t>(start);
      if (index > 0 && starts_[index] <= starts_[index - 1]) {
        return ".eh_frame_hdr table is not sorted";
      }
    }
    const VrImageSegment* text = LoadFor(view, starts_.back(), 1);
    if (text == nullptr || (text->flags & PF_X) == 0) {
      return ".eh_frame_hdr functions are not in executable memory";
    }
    text_end_ = text->vaddr + text->filesz;
    if (starts_.back() >= text_end_) {
      return ".eh_frame_hdr last function lies past the code";
    }
    return {};
  }

  bool Bounds(std::uintptr_t rva, std::uintptr_t* start,
              std::uintptr_t* end) const {
    const auto next = std::upper_bound(starts_.begin(), starts_.end(), rva);
    if (next == starts_.begin()) return false;
    const std::uintptr_t found_start = *(next - 1);
    const std::uintptr_t found_end =
        next == starts_.end() ? text_end_ : *next;
    if (rva >= found_end) return false;
    *start = found_start;
    *end = found_end;
    return true;
  }

  std::uintptr_t first_start() const { return starts_.front(); }
  std::uintptr_t text_end() const { return text_end_; }

 private:
  std::vector<std::uintptr_t> starts_;
  std::uintptr_t text_end_ = 0;
};

struct Function {
  std::uintptr_t start = 0;
  const std::uint8_t* code = nullptr;
  std::size_t size = 0;
};

bool FunctionAt(const VrImageView& view, const FunctionTable& table,
                std::uintptr_t rva, Function* function) {
  std::uintptr_t start, end;
  if (!table.Bounds(rva, &start, &end) || end - start > kMaxFunctionBytes) {
    return false;
  }
  const std::uint8_t* code = At(view, start, end - start);
  if (code == nullptr) return false;
  *function = {start, code, end - start};
  return true;
}

const std::uint8_t* Find(const std::uint8_t* haystack, std::size_t size,
                         const void* needle, std::size_t needle_size) {
  return static_cast<const std::uint8_t*>(
      memmem(haystack, size, needle, needle_size));
}

template <std::size_t N>
bool Contains(const Function& function, const std::array<std::uint8_t, N>& bytes) {
  return Find(function.code, function.size, bytes.data(), N) != nullptr;
}

// lea r64,[rip+disp32] whose target is `target`.
bool HasRipLea(const Function& function, std::uintptr_t target) {
  for (std::size_t i = 0; i + 7 <= function.size; ++i) {
    const std::uint8_t* p = function.code + i;
    if ((p[0] == 0x48 || p[0] == 0x4c) && p[1] == 0x8d &&
        (p[2] & 0xc7) == 0x05 &&
        static_cast<std::uintptr_t>(static_cast<std::int64_t>(
            function.start + i + 7) + I32(p + 3)) == target) {
      return true;
    }
  }
  return false;
}

// lea r64,[r+disp32] with the given displacement.
bool HasLeaDisp32(const Function& function, std::uint32_t disp) {
  for (std::size_t i = 0; i + 7 <= function.size; ++i) {
    const std::uint8_t* p = function.code + i;
    if ((p[0] == 0x48 || p[0] == 0x4c) && p[1] == 0x8d && (p[2] >> 6) == 2 &&
        (p[2] & 7) != 4 && U32(p + 3) == disp) {
      return true;
    }
  }
  return false;
}

// Read-only bytes outside code: whole non-executable read-only segments, and
// an executable segment up to its first function (.rodata in these builds).
std::vector<std::pair<std::uintptr_t, std::uintptr_t>> ReadOnlyDataRanges(
    const VrImageView& view, const FunctionTable& table) {
  std::vector<std::pair<std::uintptr_t, std::uintptr_t>> ranges;
  for (const auto& segment : view.loads) {
    if (segment.flags & PF_W) continue;
    std::uintptr_t end = segment.vaddr + segment.filesz;
    if ((segment.flags & PF_X) && table.first_start() >= segment.vaddr &&
        table.first_start() < end) {
      end = table.first_start();
    }
    if (end > segment.vaddr) ranges.emplace_back(segment.vaddr, end);
  }
  return ranges;
}

// The unique NUL-terminated occurrence of `needle` in read-only data.
std::string FindString(const VrImageView& view,
                       const std::vector<std::pair<std::uintptr_t, std::uintptr_t>>& ranges,
                       std::string_view needle, std::uintptr_t* rva) {
  std::size_t hits = 0;
  const std::size_t wanted = needle.size() + 1;  // includes the NUL
  for (const auto& [begin, end] : ranges) {
    const std::uint8_t* base = view.bytes + begin;
    const std::size_t size = end - begin;
    std::size_t offset = 0;
    while (offset < size) {
      const std::uint8_t* hit =
          Find(base + offset, size - offset, needle.data(), wanted);
      if (hit == nullptr) break;
      if (++hits == 1) *rva = begin + static_cast<std::uintptr_t>(hit - base);
      offset = static_cast<std::size_t>(hit - base) + 1;
    }
  }
  if (hits == 0) return "anchor string \"" + std::string(needle) + "\" not found";
  if (hits > 1) return "anchor string \"" + std::string(needle) + "\" is ambiguous";
  return {};
}

// RVAs of 8-aligned words in writable segments that hold a relocated pointer
// to one of `targets`; result[i] lists the words pointing at targets[i].
std::vector<std::vector<std::uintptr_t>> FindPointers(
    const VrImageView& view, const std::vector<std::uintptr_t>& targets) {
  std::vector<std::vector<std::uintptr_t>> found(targets.size());
  std::vector<std::uint64_t> wanted;
  for (const std::uintptr_t target : targets) {
    wanted.push_back(static_cast<std::uint64_t>(view.pointer_base + target));
  }
  for (const auto& segment : view.loads) {
    if ((segment.flags & PF_W) == 0) continue;
    const std::uintptr_t end = segment.vaddr + segment.filesz;
    for (std::uintptr_t rva = (segment.vaddr + 7) & ~std::uintptr_t{7};
         rva + 8 <= end; rva += 8) {
      std::uint64_t word;
      std::memcpy(&word, view.bytes + rva, sizeof(word));
      for (std::size_t index = 0; index < wanted.size(); ++index) {
        if (word == wanted[index]) found[index].push_back(rva);
      }
    }
  }
  return found;
}

bool ReadPointerTarget(const VrImageView& view, std::uintptr_t rva,
                       std::uintptr_t* target) {
  const std::uint8_t* p = At(view, rva, 8);
  if (p == nullptr) return false;
  std::uint64_t word;
  std::memcpy(&word, p, sizeof(word));
  if (word < view.pointer_base) return false;
  *target = static_cast<std::uintptr_t>(word - view.pointer_base);
  return true;
}

using Slots = std::vector<std::pair<std::size_t, std::uintptr_t>>;

// Slots whose targets are code the function table covers; segment flags
// alone cannot tell .text from .rodata here.
bool CollectSlots(const VrImageView& view, const FunctionTable& table,
                  std::uintptr_t vtable, Slots* slots) {
  slots->clear();
  int misses = 0;
  for (std::size_t slot = 0; slot < kMaxVtableScanBytes; slot += 8) {
    std::uintptr_t target, start, end;
    if (ReadPointerTarget(view, vtable + slot, &target) &&
        IsVrImageRange(view, target, 1, PF_X) &&
        table.Bounds(target, &start, &end)) {
      slots->emplace_back(slot, target);
      misses = 0;
    } else if (++misses >= 8) {
      break;
    }
  }
  return slots->size() >= kMinVtableSlots;
}

// Storage of a flag defined in a static table: the live entry holds a
// relocated name pointer at storage+8 in writable, non-RELRO data.
std::string StaticFlagStorage(const VrImageView& view,
                              const std::vector<std::uintptr_t>& name_words,
                              std::string_view name, std::uintptr_t* storage) {
  std::set<std::uintptr_t> found;
  for (const std::uintptr_t word : name_words) {
    if (word < 8 || IsVrRelroRange(view, word, 1) ||
        !IsVrImageRange(view, word - 8, 16, PF_W)) {
      continue;
    }
    found.insert(word - 8);
  }
  if (found.empty()) {
    return "no static flag entry names " + std::string(name);
  }
  if (found.size() > 1) {
    return "static flag entry for " + std::string(name) + " is ambiguous";
  }
  *storage = *found.begin();
  return {};
}

// mov rX,[rX+disp32] loaded from a vtable (mov rX,[rY]) shortly before and
// called (call rX) shortly after: the device's createFramebuffer slot.
std::set<std::uint32_t> FramebufferSlots(const Function& function) {
  std::set<std::uint32_t> slots;
  for (std::size_t i = 0; i + 7 <= function.size; ++i) {
    const std::uint8_t* p = function.code + i;
    if (p[0] != 0x48 || p[1] != 0x8b || (p[2] >> 6) != 2) continue;
    const std::uint8_t reg = (p[2] >> 3) & 7;
    const std::uint8_t rm = p[2] & 7;
    if (reg != rm || rm == 4 || rm == 5) continue;
    const std::uint32_t disp = U32(p + 3);
    if (disp < 0x40 || disp >= 0x1000) continue;
    bool loaded = false;
    for (std::size_t back = 3; back <= 12 && back <= i; ++back) {
      const std::uint8_t* q = p - back;
      if (q[0] == 0x48 && q[1] == 0x8b && (q[2] >> 6) == 0 &&
          ((q[2] >> 3) & 7) == reg && (q[2] & 7) != 4 && (q[2] & 7) != 5) {
        loaded = true;
        break;
      }
    }
    if (!loaded) continue;
    // 2.749 puts the argument setup between: call *%rax is 0x28 bytes on.
    for (std::size_t ahead = 7; ahead + 2 <= 64 && i + ahead + 2 <= function.size;
         ++ahead) {
      if (p[ahead] == 0xff && p[ahead + 1] == (0xd0 | reg)) {
        slots.insert(disp);
        break;
      }
    }
  }
  return slots;
}

struct PointerGetter {
  std::uintptr_t start = 0;
  std::uintptr_t workspace = 0;
  std::uint32_t camera = 0;
  std::uint32_t selector = 0;
  std::uint32_t head_scale = 0;
};

// Pointer getter: UserCFrame row = [rsi + base + selector_index * 0x30]
// copied as three movups, then workspace(rsi)->camera()->HeadScale.
bool MatchPointerGetter(const Function& function, std::uint32_t selector,
                        std::uint32_t base, PointerGetter* match) {
  std::array<std::uint8_t, 8> row1 = {0x0f, 0x10, 0x8c, 0x06};
  std::array<std::uint8_t, 8> row2 = {0x0f, 0x10, 0x94, 0x06};
  const std::uint32_t base1 = base + 0x10, base2 = base + 0x20;
  std::memcpy(row1.data() + 4, &base1, 4);
  std::memcpy(row2.data() + 4, &base2, 4);
  if (!Contains(function, row1) || !Contains(function, row2)) return false;

  static constexpr std::array<std::uint8_t, 4> kWorkspaceCall = {0x48, 0x89,
                                                                 0xf7, 0xe8};
  const std::uint8_t* call = Find(function.code, function.size,
                                  kWorkspaceCall.data(), kWorkspaceCall.size());
  if (call == nullptr ||
      static_cast<std::size_t>(call - function.code) + 8 > function.size) {
    return false;
  }
  const std::size_t call_end =
      static_cast<std::size_t>(call - function.code) + 8;
  const std::uintptr_t workspace = static_cast<std::uintptr_t>(
      static_cast<std::int64_t>(function.start + call_end) + I32(call + 4));

  // mov rcx,[rax]; mov rdi,rax; call [rcx+disp32]
  static constexpr std::array<std::uint8_t, 8> kCameraCall = {
      0x48, 0x8b, 0x08, 0x48, 0x89, 0xc7, 0xff, 0x91};
  const std::uint8_t* camera_call = Find(function.code, function.size,
                                         kCameraCall.data(), kCameraCall.size());
  if (camera_call == nullptr ||
      static_cast<std::size_t>(camera_call - function.code) + 12 > function.size) {
    return false;
  }
  const std::uint32_t camera = U32(camera_call + 8);
  if (camera <= 0x100) return false;

  // movss xmm,[r+disp32]: exactly one field read at 0x100 or above.
  std::set<std::uint32_t> head_scales;
  for (std::size_t i = 0; i + 8 <= function.size; ++i) {
    const std::uint8_t* p = function.code + i;
    if (p[0] != 0xf3) continue;
    std::size_t j = 1;
    if ((p[j] & 0xf0) == 0x40) ++j;
    if (i + j + 7 > function.size || p[j] != 0x0f || p[j + 1] != 0x10) continue;
    const std::uint8_t modrm = p[j + 2];
    if ((modrm >> 6) != 2 || (modrm & 7) == 4) continue;
    const std::uint32_t disp = U32(p + j + 3);
    if (disp >= 0x100 && disp < 0x10000) head_scales.insert(disp);
  }
  if (head_scales.size() != 1) return false;
  *match = {function.start, workspace, camera, selector, *head_scales.begin()};
  return true;
}

}  // namespace

bool IsVrImageRange(const VrImageView& view, std::uintptr_t rva,
                    std::size_t size, std::uint32_t flags) {
  const VrImageSegment* segment = LoadFor(view, rva, size);
  return segment != nullptr && (segment->flags & flags) == flags;
}

bool IsVrRelroRange(const VrImageView& view, std::uintptr_t rva,
                    std::size_t size) {
  for (const auto& range : view.relro) {
    if (rva >= range.vaddr && size <= range.memsz &&
        rva - range.vaddr <= range.memsz - size) {
      return true;
    }
  }
  return false;
}

std::string MakeLoadedVrImageView(std::uintptr_t image_base,
                                  VrImageView* view) {
  if (image_base == 0 || view == nullptr) return "no image base";
  const auto* header = reinterpret_cast<const Elf64_Ehdr*>(image_base);
  if (std::memcmp(header->e_ident, ELFMAG, SELFMAG) != 0 ||
      header->e_ident[EI_CLASS] != ELFCLASS64 ||
      header->e_machine != EM_X86_64 ||
      header->e_phentsize != sizeof(Elf64_Phdr) || header->e_phnum == 0) {
    return "image is not an x86-64 ELF";
  }
  *view = {};
  view->bytes = reinterpret_cast<const std::uint8_t*>(image_base);
  view->pointer_base = image_base;
  const auto* phdrs =
      reinterpret_cast<const Elf64_Phdr*>(image_base + header->e_phoff);
  for (std::size_t index = 0; index < header->e_phnum; ++index) {
    const Elf64_Phdr& phdr = phdrs[index];
    const VrImageSegment segment{static_cast<std::uintptr_t>(phdr.p_vaddr),
                                 static_cast<std::uintptr_t>(phdr.p_memsz),
                                 static_cast<std::uintptr_t>(phdr.p_filesz),
                                 phdr.p_flags};
    if (phdr.p_type == PT_LOAD) {
      if (segment.filesz > segment.memsz) return "PT_LOAD filesz exceeds memsz";
      view->loads.push_back(segment);
    } else if (phdr.p_type == PT_GNU_RELRO) {
      view->relro.push_back(segment);
    } else if (phdr.p_type == PT_GNU_EH_FRAME) {
      view->eh_frame_hdr_rva = segment.vaddr;
      view->eh_frame_hdr_size = segment.memsz;
    }
  }
  if (view->loads.empty()) return "image has no PT_LOAD segment";
  if (view->eh_frame_hdr_size == 0) return "image has no PT_GNU_EH_FRAME";
  return {};
}

std::string ResolveVrAddresses(const VrImageView& view, VrAddresses* out) {
  FunctionTable table;
  if (std::string error = table.Load(view); !error.empty()) return error;
  const auto data_ranges = ReadOnlyDataRanges(view, table);

  std::uintptr_t rtti_name = 0, eye_label = 0, device_name = 0;
  std::uintptr_t emulator_name = 0, pitch_name = 0, haptics_name = 0;
  for (const auto& [needle, rva] :
       {std::pair{kRttiName, &rtti_name}, std::pair{kEyeLabel, &eye_label},
        std::pair{kDeviceName, &device_name},
        std::pair{kEmulatorFlag, &emulator_name},
        std::pair{kHandPitchFlag, &pitch_name}}) {
    if (std::string error = FindString(view, data_ranges, needle, rva);
        !error.empty()) {
      return error;
    }
  }
  const bool has_haptics_flag =
      FindString(view, data_ranges, kHapticsFlag, &haptics_name).empty();

  std::vector<std::uintptr_t> names = {rtti_name, emulator_name, pitch_name};
  if (has_haptics_flag) names.push_back(haptics_name);
  const auto name_words = FindPointers(view, names);

  // Itanium RTTI: name <- typeinfo+8; typeinfo <- vtable-8.
  VrAddresses resolved;
  Slots slots;
  bool have_vtable = false;
  for (const std::uintptr_t name_word : name_words[0]) {
    if (name_word < 8) continue;
    const std::uintptr_t typeinfo = name_word - 8;
    // Named: a range-for over FindPointers(...)[0] dangles before C++23.
    const auto references = FindPointers(view, {typeinfo});
    for (const std::uintptr_t reference : references[0]) {
      const std::uintptr_t vtable = reference + 8;
      if (IsVrRelroRange(view, vtable, kVtableRelroBytes) &&
          CollectSlots(view, table, vtable, &slots)) {
        resolved.vtable_rva = vtable;
        have_vtable = true;
        break;
      }
    }
    if (have_vtable) break;
  }
  if (!have_vtable) {
    return name_words[0].empty()
               ? "no relocated pointer references the DebugDeviceVR RTTI name"
               : "DebugDeviceVR vtable not found from its typeinfo";
  }
  const std::uint8_t* offset_to_top = At(view, resolved.vtable_rva - 16, 8);
  if (offset_to_top == nullptr ||
      std::any_of(offset_to_top, offset_to_top + 8,
                  [](std::uint8_t byte) { return byte != 0; })) {
    return "DebugDeviceVR vtable is not a primary vtable";
  }

  // State getter: add rsi,0x14; mov edx,0x138; call memcpy.
  static constexpr std::array<std::uint8_t, 10> kStateCopy = {
      0x48, 0x83, 0xc6, 0x14, 0xba, 0x38, 0x01, 0x00, 0x00, 0xe8};
  static constexpr std::array<std::uint8_t, 4> kShl4 = {0x48, 0xc1, 0xe0, 0x04};
  static constexpr std::array<std::uint8_t, 4> kDisp150 = {0x50, 0x01, 0x00,
                                                           0x00};
  int state_matches = 0, eye_matches = 0, init_matches = 0;
  bool haptic_found = false;
  for (const auto& [slot, target] : slots) {
    Function function;
    if (!FunctionAt(view, table, target, &function) ||
        function.start != target) {
      continue;
    }
    const std::size_t head = std::min<std::size_t>(function.size, 32);
    if (const std::uint8_t* copy =
            Find(function.code, head, kStateCopy.data(), kStateCopy.size());
        copy != nullptr &&
        static_cast<std::size_t>(copy - function.code) + 14 <= function.size) {
      const std::size_t call_end =
          static_cast<std::size_t>(copy - function.code) + 14;
      resolved.state_getter_rva = target;
      resolved.state_memcpy_rva = static_cast<std::uintptr_t>(
          static_cast<std::int64_t>(target + call_end) + I32(copy + 10));
      ++state_matches;
    }
    const std::size_t eye_head = std::min<std::size_t>(function.size, 16);
    if (Find(function.code, eye_head, kShl4.data(), kShl4.size()) &&
        Find(function.code, eye_head, kDisp150.data(), kDisp150.size())) {
      resolved.eye_getter_rva = target;
      ++eye_matches;
    }
    if (HasRipLea(function, eye_label) && HasLeaDisp32(function, 0x150) &&
        HasLeaDisp32(function, 0x170)) {
      resolved.eye_initializer_rva = target;
      resolved.eye_initializer_vtable_slot = slot;
      ++init_matches;
    }
    // Slot 3 (+0x18): a lone ret, maybe followed by int3 padding the FDE
    // covers. Activate hooks only that slot.
    if (!haptic_found && slot == 0x18 && function.size <= 16 &&
        function.code[0] == 0xc3 &&
        std::all_of(function.code + 1, function.code + function.size,
                    [](std::uint8_t byte) { return byte == 0xcc; })) {
      resolved.haptic_sink_rva = target;
      haptic_found = true;
    }
  }
  for (const auto& [label, count] :
       {std::pair{"state getter", state_matches},
        std::pair{"eye getter", eye_matches},
        std::pair{"eye initializer", init_matches}}) {
    if (count == 0) {
      return std::string("no DebugDeviceVR vtable slot matches the ") + label;
    }
    if (count > 1) {
      return std::string("several DebugDeviceVR vtable slots match the ") +
             label;
    }
  }
  if (!haptic_found) return "DebugDeviceVR vtable slot 3 is not a ret-only haptic sink";

  Function initializer;
  FunctionAt(view, table, resolved.eye_initializer_rva, &initializer);
  const std::set<std::uint32_t> framebuffer_slots = FramebufferSlots(initializer);
  if (framebuffer_slots.size() != 1) {
    std::string slots;
    for (const std::uint32_t slot : framebuffer_slots) {
      slots += " " + Hex(slot);
    }
    return "eye initializer at " + Hex(resolved.eye_initializer_rva) +
           " has no unique device createFramebuffer call (slots:" +
           (slots.empty() ? std::string(" none") : slots) + ")";
  }
  resolved.device_create_framebuffer_vtable_offset = *framebuffer_slots.begin();

  // Constructor: stores the vtable and the "DebugDevice" name, type 6 at
  // +0x10, and memsets the 0x134-byte state block. Look near the getters
  // first, then in all code.
  static constexpr std::array<std::uint8_t, 4> kStateMemsetSize = {0x34, 0x01,
                                                                   0x00, 0x00};
  auto find_constructors = [&](std::uintptr_t begin, std::uintptr_t end) {
    std::set<std::uintptr_t> found;
    const std::uint8_t* code = view.bytes;
    for (std::uintptr_t rva = begin; rva + 7 <= end; ++rva) {
      const std::uint8_t* p = code + rva;
      if ((p[0] != 0x48 && p[0] != 0x4c) || p[1] != 0x8d ||
          (p[2] & 0xc7) != 0x05 ||
          static_cast<std::uintptr_t>(static_cast<std::int64_t>(rva + 7) +
                                      I32(p + 3)) != resolved.vtable_rva) {
        continue;
      }
      Function function;
      if (!FunctionAt(view, table, rva, &function) ||
          found.count(function.start) != 0) {
        continue;
      }
      bool type_store = false, memset_size = false;
      for (std::size_t i = 0; i + 7 <= function.size; ++i) {
        const std::uint8_t* q = function.code + i;
        if (q[0] == 0xc7 && (q[1] >> 6) == 1 && q[2] == 0x10 &&
            U32(q + 3) == 6) {
          type_store = true;
        }
        if (q[0] >= 0xb8 && q[0] <= 0xbf &&
            std::memcmp(q + 1, kStateMemsetSize.data(), 4) == 0) {
          memset_size = true;
        }
      }
      const bool is_slot = std::any_of(
          slots.begin(), slots.end(),
          [&](const auto& entry) { return entry.second == function.start; });
      if (type_store && memset_size && !is_slot &&
          HasRipLea(function, device_name)) {
        found.insert(function.start);
      }
    }
    return found;
  };
  const std::uintptr_t low = std::min({resolved.state_getter_rva,
                                       resolved.eye_getter_rva,
                                       resolved.eye_initializer_rva});
  const std::uintptr_t high = std::max({resolved.state_getter_rva,
                                        resolved.eye_getter_rva,
                                        resolved.eye_initializer_rva});
  const std::uintptr_t text_begin = table.first_start();
  std::set<std::uintptr_t> constructors = find_constructors(
      std::max(text_begin, low > kConstructorWindow ? low - kConstructorWindow : 0),
      std::min(table.text_end(), high + kConstructorWindow));
  if (constructors.empty()) {
    constructors = find_constructors(text_begin, table.text_end());
  }
  if (constructors.size() != 1) {
    return constructors.empty()
               ? "no function matches the DebugDeviceVR constructor"
               : "several functions match the DebugDeviceVR constructor";
  }
  resolved.constructor_rva = *constructors.begin();

  if (std::string error = StaticFlagStorage(view, name_words[1], kEmulatorFlag,
                                            &resolved.emulator_flag_storage_rva);
      !error.empty()) {
    return error;
  }
  if (std::string error = StaticFlagStorage(view, name_words[2], kHandPitchFlag,
                                            &resolved.hand_pitch_storage_rva);
      !error.empty()) {
    return error;
  }
  if (has_haptics_flag &&
      !StaticFlagStorage(view, name_words[3], kHapticsFlag,
                         &resolved.vr_haptics_flag_rva)
           .empty()) {
    resolved.vr_haptics_flag_rva = 0;
  }

  // movsxd rax,[rsi+selector]; lea rax,[rax+rax*2]; shl rax,4;
  // movups xmm0,[rsi+rax+base]
  static constexpr std::array<std::uint8_t, 12> kUserCFrameRow = {
      0x48, 0x8d, 0x04, 0x40, 0x48, 0xc1, 0xe0, 0x04, 0x0f, 0x10, 0x84, 0x06};
  std::vector<std::pair<std::uintptr_t, std::pair<std::uint32_t, std::uint32_t>>>
      candidates;
  {
    const std::uint8_t* begin = view.bytes + text_begin;
    const std::size_t size = table.text_end() - text_begin;
    std::size_t offset = 7;
    while (offset < size) {
      const std::uint8_t* hit =
          Find(begin + offset, size - offset, kUserCFrameRow.data(),
               kUserCFrameRow.size());
      if (hit == nullptr) break;
      offset = static_cast<std::size_t>(hit - begin) + 1;
      if (static_cast<std::size_t>(hit - begin) + 16 > size ||
          hit[-7] != 0x48 || hit[-6] != 0x63 || hit[-5] != 0x86) {
        continue;
      }
      const std::uint32_t selector = U32(hit - 4), base = U32(hit + 12);
      std::uintptr_t start, end;
      if (selector == 0 || base == 0 ||
          !table.Bounds(text_begin + static_cast<std::uintptr_t>(hit - begin),
                        &start, &end)) {
        continue;
      }
      if (candidates.empty() || candidates.back().first != start) {
        candidates.push_back({start, {selector, base}});
      }
    }
  }
  int pointer_matches = 0;
  PointerGetter getter;
  for (const auto& [start, offsets] : candidates) {
    Function function;
    PointerGetter match;
    if (FunctionAt(view, table, start, &function) &&
        MatchPointerGetter(function, offsets.first, offsets.second, &match)) {
      getter = match;
      ++pointer_matches;
    }
  }
  if (pointer_matches != 1) {
    return pointer_matches == 0
               ? "no function matches the world-space pointer getter"
               : "several functions match the world-space pointer getter";
  }
  resolved.pointer_frame_rva = getter.start;
  resolved.workspace_getter_rva = getter.workspace;
  resolved.camera_vtable_offset = getter.camera;
  resolved.pointer_hand_selector_offset = getter.selector;
  resolved.camera_head_scale_offset = getter.head_scale;

  *out = resolved;
  return {};
}

namespace {
constexpr std::uint64_t kDtAndroidRela = 0x60000011;
constexpr std::uint64_t kDtAndroidRelaSize = 0x60000012;
}  // namespace

VrFileImage::~VrFileImage() {
  if (image_ != nullptr) munmap(image_, image_size_);
}

std::string VrFileImage::Load(const std::string& path) {
  const int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC);
  if (fd < 0) return "cannot open " + path;
  struct stat info {};
  if (fstat(fd, &info) != 0 || info.st_size < 64) {
    close(fd);
    return "cannot stat " + path;
  }
  const auto file_size = static_cast<std::size_t>(info.st_size);
  void* mapped = mmap(nullptr, file_size, PROT_READ, MAP_PRIVATE, fd, 0);
  close(fd);
  if (mapped == MAP_FAILED) return "cannot map " + path;
  const auto* file = static_cast<const std::uint8_t*>(mapped);
  struct Unmap {
    void* at;
    std::size_t size;
    ~Unmap() { munmap(at, size); }
  } unmap_file{mapped, file_size};

  Elf64_Ehdr header;
  std::memcpy(&header, file, sizeof(header));
  if (std::memcmp(header.e_ident, ELFMAG, SELFMAG) != 0 ||
      header.e_machine != EM_X86_64 ||
      header.e_phentsize != sizeof(Elf64_Phdr) ||
      header.e_phoff + header.e_phnum * sizeof(Elf64_Phdr) > file_size) {
    return "not an x86-64 ELF";
  }
  std::vector<Elf64_Phdr> phdrs(header.e_phnum);
  std::memcpy(phdrs.data(), file + header.e_phoff,
              phdrs.size() * sizeof(Elf64_Phdr));
  std::uint64_t end = 0;
  for (const auto& phdr : phdrs) {
    if (phdr.p_type == PT_LOAD) end = std::max(end, phdr.p_vaddr + phdr.p_memsz);
  }
  image_size_ = (end + 0xfff) & ~std::uint64_t{0xfff};
  void* image = mmap(nullptr, image_size_, PROT_READ | PROT_WRITE,
                     MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (image == MAP_FAILED) {
    image_size_ = 0;
    return "cannot map the image";
  }
  image_ = static_cast<std::uint8_t*>(image);
  for (const auto& phdr : phdrs) {
    if (phdr.p_type != PT_LOAD) continue;
    if (phdr.p_offset + phdr.p_filesz > file_size ||
        phdr.p_filesz > phdr.p_memsz) {
      return "PT_LOAD lies outside the file";
    }
    std::memcpy(image_ + phdr.p_vaddr, file + phdr.p_offset, phdr.p_filesz);
  }
  return Relocate(reinterpret_cast<const std::uint8_t*>(phdrs.data()),
                  phdrs.size());
}

void VrFileImage::Apply(std::uint64_t offset, std::uint64_t info,
                        std::uint64_t addend) {
  const std::uint32_t type = static_cast<std::uint32_t>(info);
  if ((type != R_X86_64_RELATIVE && type != R_X86_64_IRELATIVE) ||
      offset + 8 > image_size_) {
    return;
  }
  const std::uint64_t value = base() + addend;
  std::memcpy(image_ + offset, &value, sizeof(value));
}

std::string VrFileImage::Relocate(const std::uint8_t* phdr_bytes,
                                  std::size_t count) {
  std::uint64_t rela = 0, rela_size = 0, android = 0, android_size = 0;
  for (std::size_t index = 0; index < count; ++index) {
    Elf64_Phdr phdr;
    std::memcpy(&phdr, phdr_bytes + index * sizeof(phdr), sizeof(phdr));
    if (phdr.p_type != PT_DYNAMIC) continue;
    for (std::uint64_t at = phdr.p_vaddr;
         at + sizeof(Elf64_Dyn) <= phdr.p_vaddr + phdr.p_filesz &&
         at + sizeof(Elf64_Dyn) <= image_size_;
         at += sizeof(Elf64_Dyn)) {
      Elf64_Dyn entry;
      std::memcpy(&entry, image_ + at, sizeof(entry));
      if (entry.d_tag == DT_NULL) break;
      const std::uint64_t tag = static_cast<std::uint64_t>(entry.d_tag);
      if (tag == DT_RELA) rela = entry.d_un.d_ptr;
      if (tag == DT_RELASZ) rela_size = entry.d_un.d_val;
      if (tag == kDtAndroidRela) android = entry.d_un.d_ptr;
      if (tag == kDtAndroidRelaSize) android_size = entry.d_un.d_val;
    }
  }
  if (rela != 0) {
    if (rela + rela_size > image_size_) return "DT_RELA is out of range";
    for (std::uint64_t at = rela; at + sizeof(Elf64_Rela) <= rela + rela_size;
         at += sizeof(Elf64_Rela)) {
      Elf64_Rela entry;
      std::memcpy(&entry, image_ + at, sizeof(entry));
      Apply(entry.r_offset, entry.r_info,
            static_cast<std::uint64_t>(entry.r_addend));
    }
  }
  if (android != 0) return DecodeAps2(android, android_size);
  return rela != 0 ? std::string() : "no dynamic relocations";
}

// Android packed relocations (bionic's APS2 format).
std::string VrFileImage::DecodeAps2(std::uint64_t at, std::uint64_t size) {
  if (at + size > image_size_ || size < 4 ||
      std::memcmp(image_ + at, "APS2", 4) != 0) {
    return "DT_ANDROID_RELA is not APS2";
  }
  const std::uint8_t* cursor = image_ + at + 4;
  const std::uint8_t* const end = image_ + at + size;
  bool bad = false;
  const auto pop = [&]() -> std::int64_t {
    std::uint64_t value = 0;
    unsigned shift = 0;
    std::uint8_t byte = 0;
    do {
      if (cursor >= end || shift >= 64) {
        bad = true;
        return 0;
      }
      byte = *cursor++;
      value |= static_cast<std::uint64_t>(byte & 0x7f) << shift;
      shift += 7;
    } while (byte & 0x80);
    if (shift < 64 && (byte & 0x40)) value |= ~std::uint64_t{0} << shift;
    return static_cast<std::int64_t>(value);
  };
  constexpr std::int64_t kByInfo = 1, kByOffsetDelta = 2, kByAddend = 4,
                         kHasAddend = 8;
  const std::int64_t count = pop();
  std::uint64_t offset = static_cast<std::uint64_t>(pop());
  std::uint64_t info = 0, addend = 0;
  for (std::int64_t emitted = 0; emitted < count && !bad;) {
    const std::int64_t group_size = pop();
    const std::int64_t flags = pop();
    if (group_size <= 0 || group_size > count - emitted) return "bad APS2 group";
    const std::uint64_t delta =
        (flags & kByOffsetDelta) ? static_cast<std::uint64_t>(pop()) : 0;
    if (flags & kByInfo) info = static_cast<std::uint64_t>(pop());
    const std::int64_t addend_mode = flags & (kHasAddend | kByAddend);
    if (addend_mode == (kHasAddend | kByAddend)) {
      addend += static_cast<std::uint64_t>(pop());
    } else if (addend_mode != kHasAddend) {
      addend = 0;
    }
    for (std::int64_t index = 0; index < group_size && !bad; ++index) {
      offset += (flags & kByOffsetDelta) ? delta
                                         : static_cast<std::uint64_t>(pop());
      if (!(flags & kByInfo)) info = static_cast<std::uint64_t>(pop());
      if (addend_mode == kHasAddend) addend += static_cast<std::uint64_t>(pop());
      Apply(offset, info, addend);
      ++emitted;
    }
  }
  return bad ? "truncated APS2 stream" : "";
}

}  // namespace mocktail::vr::internal
