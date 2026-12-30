#include "overlay/input/keys.h"

#include <algorithm>
#include <atomic>
#include <cstring>

namespace nightcap::overlay {
namespace {

constexpr Letters kUsual = {'W', 'A', 'S', 'D', 'Q', 'E', 'R', 'F'};

static_assert(sizeof(Letters) == sizeof(std::uint64_t));

std::uint64_t Packed(const Letters& letters) {
  std::uint64_t packed = 0;
  std::memcpy(&packed, letters.data(), sizeof packed);
  return packed;
}

std::atomic<std::uint64_t>& Shown() {
  static std::atomic<std::uint64_t> letters{Packed(kUsual)};
  return letters;
}

}  // namespace

std::optional<Key> KeyOf(std::uint32_t scancode) {
  if (const auto letter = std::find(kLetterScancodes.begin(),
                                    kLetterScancodes.end(), scancode);
      letter != kLetterScancodes.end()) {
    return static_cast<Key>(letter - kLetterScancodes.begin());
  }
  switch (scancode) {
    case 30:
      return Key::kOne;
    case 31:
      return Key::kTwo;
    case 32:
      return Key::kThree;
    case 33:
      return Key::kFour;
    case 43:
      return Key::kTab;
    case 44:
      return Key::kSpace;
    case 225:
    case 229:
      return Key::kShift;
    case 224:
    case 228:
      return Key::kCtrl;
    default:
      return std::nullopt;
  }
}

bool SetLetters(const Letters& letters) {
  Letters shown = letters;
  for (std::size_t i = 0; i < kLetterCount; ++i) {
    char& letter = shown[i];
    if (letter >= 'a' && letter <= 'z')
      letter = static_cast<char>(letter - 'a' + 'A');
    // A Cyrillic or Greek layout has no such letter, and games there still say
    // WASD.
    if (letter <= ' ' || letter > '~') letter = kUsual[i];
  }
  const std::uint64_t packed = Packed(shown);
  return Shown().exchange(packed, std::memory_order_relaxed) != packed;
}

Letters CurrentLetters() {
  const std::uint64_t packed = Shown().load(std::memory_order_relaxed);
  Letters letters{};
  std::memcpy(letters.data(), &packed, sizeof packed);
  return letters;
}

}  // namespace nightcap::overlay
