#include "runtime/roblox_mouse_behavior_query.h"

#include <cinttypes>
#include <cstdio>
#include <cstring>

namespace mocktail::runtime {

namespace {

constexpr std::size_t kMaxFunctionBytes = 256;
constexpr std::uint8_t kCmpImm8 = 0x83;

bool IsCompareRegister(std::uint8_t modrm) { return (modrm & 0xf8) == 0xf8; }

bool IsCompareMemory(std::uint8_t modrm, std::uint8_t mod) {
  return (modrm & 0xf8) == (mod | 0x38) && (modrm & 0x07) != 0x04;
}

bool EndsCompare(const std::uint8_t* code, std::size_t immediate) {
  if (immediate >= 2 && code[immediate - 2] == kCmpImm8 &&
      IsCompareRegister(code[immediate - 1])) {
    return true;
  }
  if (immediate >= 3 && code[immediate - 3] == kCmpImm8 &&
      IsCompareMemory(code[immediate - 2], 0x40)) {
    return true;
  }
  return immediate >= 6 && code[immediate - 6] == kCmpImm8 &&
         IsCompareMemory(code[immediate - 5], 0x80);
}

// A call or jump offset can hold the bytes of pop rbp; ret.
bool InsideBranchOffset(const std::uint8_t* code, std::size_t at) {
  for (std::size_t back = 1; back <= 4 && back <= at; ++back) {
    const std::uint8_t opcode = code[at - back];
    if (opcode == 0xe8 || opcode == 0xe9) {
      return true;
    }
  }
  return false;
}

std::size_t FunctionSize(const std::uint8_t* code, const std::uint8_t* end) {
  const auto available = static_cast<std::size_t>(end - code);
  const std::size_t limit =
      available < kMaxFunctionBytes ? available : kMaxFunctionBytes;
  for (std::size_t i = 1; i < limit; ++i) {
    if (code[i - 1] == 0x5d && code[i] == 0xc3 &&
        !InsideBranchOffset(code, i - 1)) {
      return i + 1;
    }
  }
  return limit;
}

bool ExecutableRange(std::uintptr_t address, std::uintptr_t* begin,
                     std::uintptr_t* end) {
  std::FILE* maps = std::fopen("/proc/self/maps", "re");
  if (maps == nullptr) {
    return false;
  }
  std::uintptr_t run_begin = 0;
  std::uintptr_t run_end = 0;
  bool found = false;
  char line[512];
  while (std::fgets(line, sizeof(line), maps) != nullptr) {
    std::uintptr_t low = 0;
    std::uintptr_t high = 0;
    char perms[5] = {};
    if (std::sscanf(line, "%" SCNxPTR "-%" SCNxPTR " %4s", &low, &high,
                    perms) != 3) {
      continue;
    }
    if (perms[2] != 'x') {
      if (found) {
        break;
      }
      run_end = 0;
      continue;
    }
    if (low != run_end) {
      if (found) {
        break;
      }
      run_begin = low;
    }
    run_end = high;
    found = found || (address >= low && address < high);
  }
  std::fclose(maps);
  if (found) {
    *begin = run_begin;
    *end = run_end;
  }
  return found;
}

struct MemoryOperand {
  std::uint8_t rex = 0;
  int reg = 0;
  int base = 0;
  std::int32_t displacement = 0;
  std::size_t end = 0;
};

// [rex] opcode modrm disp8/disp32: a base register, no SIB, no RIP.
std::optional<MemoryOperand> DecodeMemoryOperand(const std::uint8_t* code,
                                                 std::size_t size,
                                                 std::size_t at,
                                                 std::uint8_t opcode) {
  MemoryOperand operand;
  if (at < size && (code[at] & 0xf0) == 0x40) {
    operand.rex = code[at++];
  }
  if (at + 2 > size || code[at] != opcode) {
    return std::nullopt;
  }
  const std::uint8_t modrm = code[at + 1];
  const int mod = modrm >> 6;
  if ((modrm & 0x07) == 0x04 || (mod != 1 && mod != 2)) {
    return std::nullopt;
  }
  const std::size_t width = mod == 1 ? 1 : 4;
  if (at + 2 + width > size) {
    return std::nullopt;
  }
  operand.reg = ((modrm >> 3) & 0x07) | ((operand.rex & 0x04) << 1);
  operand.base = (modrm & 0x07) | ((operand.rex & 0x01) << 3);
  if (width == 1) {
    operand.displacement = static_cast<std::int8_t>(code[at + 2]);
  } else {
    std::memcpy(&operand.displacement, code + at + 2, width);
  }
  operand.end = at + 2 + width;
  return operand;
}

struct FoundOffsets {
  MouseBehaviorOffsets offsets;
  // Where the window load starts in the function that holds it.
  std::size_t window_load = 0;
};

// `mov rax, [object+window]`, then either `cmp dword [rax+behavior], 1` or
// `mov reg32, [rax+behavior]` with reg the register the compare reads.
std::optional<FoundOffsets> FindOffsets(const std::uint8_t* code,
                                        std::size_t size) {
  const auto compare = FindLockCenterCompare(code, size);
  if (!compare.has_value()) {
    return std::nullopt;
  }
  for (std::size_t i = 0; i < *compare; ++i) {
    const auto window = DecodeMemoryOperand(code, size, i, 0x8b);
    if (!window || (window->rex & 0x08) == 0 || window->reg != 0) {
      continue;
    }
    if (const auto behavior =
            DecodeMemoryOperand(code, size, window->end, 0x83);
        behavior && behavior->reg == 7 && behavior->base == 0 &&
        behavior->end == *compare) {
      return FoundOffsets{{window->displacement, behavior->displacement}, i};
    }
    const auto behavior = DecodeMemoryOperand(code, size, window->end, 0x8b);
    if (!behavior || (behavior->rex & 0x08) != 0 || behavior->base != 0 ||
        behavior->end + 2 > *compare) {
      continue;
    }
    const bool high = *compare >= 3 && code[*compare - 3] == 0x41;
    if (code[*compare - 1] == (0xf8 | (behavior->reg & 0x07)) &&
        high == (behavior->reg >= 8)) {
      return FoundOffsets{{window->displacement, behavior->displacement}, i};
    }
  }
  return std::nullopt;
}

// The target of a `call rel32` at code[at], when it lands in [begin, end).
const std::uint8_t* CallTarget(const std::uint8_t* code, std::size_t at,
                               const std::uint8_t* begin,
                               const std::uint8_t* end) {
  if (code[at] != 0xe8) {
    return nullptr;
  }
  std::int32_t rel = 0;
  std::memcpy(&rel, code + at + 1, sizeof(rel));
  const auto address = reinterpret_cast<std::uintptr_t>(code + at + 5) +
                       static_cast<std::intptr_t>(rel);
  if (address < reinterpret_cast<std::uintptr_t>(begin) ||
      address >= reinterpret_cast<std::uintptr_t>(end)) {
    return nullptr;
  }
  return reinterpret_cast<const std::uint8_t*>(address);
}

// The offsets, and how far into `function` the getter call may sit: before
// the window load, or before the call into the helper that holds it.
std::optional<FoundOffsets> LocateOffsets(void* function,
                                          const std::uint8_t* begin,
                                          const std::uint8_t* end) {
  auto* code = static_cast<const std::uint8_t*>(function);
  if (code < begin || code >= end) {
    return std::nullopt;
  }
  const std::size_t size = FunctionSize(code, end);
  if (const auto found = FindOffsets(code, size)) {
    return found;
  }
  for (std::size_t i = 0; i + 5 <= size; ++i) {
    const std::uint8_t* target = CallTarget(code, i, begin, end);
    if (target == nullptr) {
      continue;
    }
    if (auto found = FindOffsets(target, FunctionSize(target, end))) {
      found->window_load = i;
      return found;
    }
  }
  return std::nullopt;
}

}

std::optional<std::size_t> FindLockCenterCompare(const std::uint8_t* code,
                                                 std::size_t size) {
  for (std::size_t i = 0; i + 3 <= size; ++i) {
    if (code[i] == 0x01 && code[i + 1] == 0x0f && code[i + 2] == 0x94 &&
        EndsCompare(code, i)) {
      return i;
    }
  }
  return std::nullopt;
}

std::optional<MouseBehaviorOffsets> LocateMouseBehaviorOffsets(
    void* function, const std::uint8_t* begin, const std::uint8_t* end) {
  const auto found = LocateOffsets(function, begin, end);
  if (!found.has_value()) {
    return std::nullopt;
  }
  return found->offsets;
}

std::optional<MouseBehaviorRead> LocateMouseBehaviorRead(
    void* function, const std::uint8_t* begin, const std::uint8_t* end) {
  const auto found = LocateOffsets(function, begin, end);
  if (!found.has_value()) {
    return std::nullopt;
  }
  auto* code = static_cast<const std::uint8_t*>(function);
  // The nearest `mov edi, imm32; call getter` ahead of the limit; a 41 prefix
  // makes it `mov r15d`, which is no argument.
  for (std::size_t i = found->window_load; i-- > 0;) {
    if (code[i] != 0xbf || i + 10 > found->window_load ||
        (i > 0 && code[i - 1] == 0x41)) {
      continue;
    }
    const std::uint8_t* getter = CallTarget(code, i + 5, begin, end);
    if (getter == nullptr) {
      continue;
    }
    MouseBehaviorRead read;
    read.getter = reinterpret_cast<MouseBehaviorRead::Getter>(
        const_cast<std::uint8_t*>(getter));
    std::int32_t argument = 0;
    std::memcpy(&argument, code + i + 1, sizeof(argument));
    read.argument = argument;
    read.offsets = found->offsets;
    return read;
  }
  return std::nullopt;
}

std::optional<MouseBehaviorRead> FindMouseBehaviorRead(void* function) {
  std::uintptr_t begin = 0;
  std::uintptr_t end = 0;
  if (function == nullptr ||
      !ExecutableRange(reinterpret_cast<std::uintptr_t>(function), &begin,
                       &end)) {
    return std::nullopt;
  }
  return LocateMouseBehaviorRead(function,
                                 reinterpret_cast<const std::uint8_t*>(begin),
                                 reinterpret_cast<const std::uint8_t*>(end));
}

std::optional<int> ReadMouseBehavior(const MouseBehaviorRead& read) {
  if (read.getter == nullptr) {
    return std::nullopt;
  }
  auto* object = static_cast<std::uint8_t*>(read.getter(read.argument));
  if (object == nullptr) {
    return std::nullopt;
  }
  std::uint8_t* window = __atomic_load_n(
      reinterpret_cast<std::uint8_t**>(object + read.offsets.window),
      __ATOMIC_RELAXED);
  if (window == nullptr) {
    return std::nullopt;
  }
  return __atomic_load_n(
      reinterpret_cast<std::int32_t*>(window + read.offsets.behavior),
      __ATOMIC_RELAXED);
}

}
