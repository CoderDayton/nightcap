#include "runtime/roblox_small_texture_hook.h"

#include <sys/mman.h>
#include <unistd.h>

#include <array>
#include <cstdio>
#include <cstring>

namespace mocktail {
namespace runtime {
namespace {

constexpr std::size_t kStreamingKind = 0x160;
// Low nibble: sharpest level loaded. High: level needed, reset every frame.
constexpr std::size_t kLevels = 0x164;
constexpr std::size_t kLevelBytes = 0x168;
constexpr std::uint8_t kNoLevel = 0xF;

// mov al,0xf; cmp esi,0xe: not RIP-relative, so safe to run in the trampoline.
constexpr std::array<std::uint8_t, 5> kEntry = {0xB0, 0x0F, 0x83, 0xFE, 0x0E};
// movzx ecx,word [rdi+0x163]; movzx eax,byte [rdi+0x165]; shl eax,16;
// or eax,ecx; mov ecx,0xf000
constexpr std::array<std::uint8_t, 24> kReadsLevels = {
    0x0F, 0xB7, 0x8F, 0x63, 0x01, 0x00, 0x00, 0x0F, 0xB6, 0x87, 0x65, 0x01,
    0x00, 0x00, 0xC1, 0xE0, 0x10, 0x09, 0xC8, 0xB9, 0x00, 0xF0, 0x00, 0x00};
constexpr std::size_t kReadsLevelsOffset = 0x1E;
// cmp byte [rdi+0x160],1
constexpr std::array<std::uint8_t, 7> kReadsKind = {0x80, 0xBF, 0x60, 0x01,
                                                    0x00, 0x00, 0x01};
constexpr std::size_t kReadsKindOffset = 0x10;
// add eax,[rbx+rcx*4+0x168], in the function just before.
constexpr std::array<std::uint8_t, 7> kAddsLevelBytes = {
    0x03, 0x84, 0x8B, 0x68, 0x01, 0x00, 0x00};
constexpr std::size_t kMaxAddsDistance = 0x300;

bool Fail(std::string* error, const char* message) {
  if (error != nullptr) {
    *error = message;
  }
  return false;
}

void WantedMipHook(std::uint8_t* texture, int bias) {
  if (bias < 0) {
    RequestNightcapSmallTexture(texture);
  }
}

}  // namespace

std::optional<std::uintptr_t> LocateNightcapWantedMipFunction(
    const std::vector<CursorHookSegment>& segments, std::string* error) {
  std::optional<std::uintptr_t> found;
  for (const CursorHookSegment& segment : segments) {
    if (!segment.executable) {
      continue;
    }
    const std::uint8_t* const end = segment.data + segment.size;
    const std::uint8_t* from = segment.data;
    while (const void* match =
               memmem(from, static_cast<std::size_t>(end - from),
                      kReadsLevels.data(), kReadsLevels.size())) {
      const auto* const reads = static_cast<const std::uint8_t*>(match);
      from = reads + 1;
      const auto at = static_cast<std::size_t>(reads - segment.data);
      if (at < kReadsLevelsOffset + kMaxAddsDistance) {
        continue;
      }
      const std::uint8_t* const entry = reads - kReadsLevelsOffset;
      if (std::memcmp(entry, kEntry.data(), kEntry.size()) != 0 ||
          std::memcmp(entry + kReadsKindOffset, kReadsKind.data(),
                      kReadsKind.size()) != 0 ||
          memmem(entry - kMaxAddsDistance, kMaxAddsDistance,
                 kAddsLevelBytes.data(), kAddsLevelBytes.size()) == nullptr) {
        continue;
      }
      if (found.has_value()) {
        Fail(error, "more than one wanted-level function");
        return std::nullopt;
      }
      found = segment.address + at - kReadsLevelsOffset;
    }
  }
  if (!found.has_value()) {
    Fail(error, "no wanted-level function");
  }
  return found;
}

bool RequestNightcapSmallTexture(std::uint8_t* texture) {
  const std::uint8_t levels = texture[kLevels];
  const std::uint8_t resident = levels & 0x0F;
  if (texture[kStreamingKind] == 0 || levels >> 4 != kNoLevel ||
      resident == 0 || resident == kNoLevel) {
    return false;
  }
  std::uint32_t full_bytes = 0;
  std::memcpy(&full_bytes, texture + kLevelBytes, sizeof(full_bytes));
  if (full_bytes == 0 || full_bytes > kNightcapSmallTextureBytes) {
    return false;
  }
  texture[kLevels] = resident;
  return true;
}

bool InstallNightcapSmallTextureHook(std::uintptr_t image_base,
                                     std::string* error) {
  std::uintptr_t image_end = image_base;
  const std::vector<CursorHookSegment> segments =
      LoadedImageSegments(image_base, &image_end);
  if (segments.empty()) {
    return Fail(error, "not an x86-64 ELF image");
  }
  const std::optional<std::uintptr_t> function =
      LocateNightcapWantedMipFunction(segments, error);
  if (!function.has_value()) {
    return false;
  }
  const long page_size = sysconf(_SC_PAGESIZE);
  if (page_size <= 0) {
    return Fail(error, "no page size");
  }
  const auto size = static_cast<std::size_t>(page_size);
  std::uint8_t* const stub = AllocateNearImage(image_base, image_end, size);
  if (stub == nullptr) {
    return Fail(error, "no memory within reach of the image");
  }
  // push rdi; push rsi; sub rsp,8; mov rax,hook; call rax; add rsp,8;
  // pop rsi; pop rdi; the moved entry; jmp back.
  std::uint8_t code[] = {0x57, 0x56, 0x48, 0x83, 0xEC, 0x08, 0x48, 0xB8, 0, 0,
                         0,    0,    0,    0,    0,    0,    0xFF, 0xD0, 0x48,
                         0x83, 0xC4, 0x08, 0x5E, 0x5F, 0,    0,    0,    0,
                         0,    0,    0,    0,    0,    0};
  constexpr std::size_t kHookAddress = 8;
  constexpr std::size_t kMovedEntry = 24;
  constexpr std::size_t kJumpBack = kMovedEntry + kEntry.size();
  static_assert(sizeof(code) == kJumpBack + 5);
  const auto hook = reinterpret_cast<std::uintptr_t>(&WantedMipHook);
  std::memcpy(code + kHookAddress, &hook, sizeof(hook));
  std::memcpy(code + kMovedEntry, kEntry.data(), kEntry.size());
  const auto stub_address = reinterpret_cast<std::uintptr_t>(stub);
  const std::uintptr_t resume = *function + kEntry.size();
  EncodeRel32(0xE9, stub_address + kJumpBack, resume, code + kJumpBack);
  std::memcpy(stub, code, sizeof(code));
  if (!FitsRel32(*function, stub_address) ||
      !FitsRel32(stub_address + kJumpBack, resume) ||
      mprotect(stub, size, PROT_READ | PROT_EXEC) != 0) {
    munmap(stub, size);
    return Fail(error, "trampoline out of reach");
  }
  std::uint8_t jump[kEntry.size()];
  EncodeRel32(0xE9, *function, stub_address, jump);
  if (!WriteCode(*function, jump, sizeof(jump))) {
    return Fail(error, "could not patch the wanted-level function");
  }
  std::fprintf(stderr,
               "  [texture] small images load at full size: hook @+0x%lx, at "
               "most %u KiB for the largest level\n",
               static_cast<unsigned long>(*function - image_base),
               kNightcapSmallTextureBytes / 1024U);
  return true;
}

}  // namespace runtime
}  // namespace mocktail
