#ifndef NIGHTCAP_OVERLAY_INPUT_KEYS_H_
#define NIGHTCAP_OVERLAY_INPUT_KEYS_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>

namespace nightcap::overlay {

// The letters come first: their labels follow the keyboard layout, by this
// order.
enum class Key : std::uint8_t {
  kW,
  kA,
  kS,
  kD,
  kQ,
  kE,
  kR,
  kF,
  kOne,
  kTwo,
  kThree,
  kFour,
  kTab,
  kSpace,
  kShift,
  kCtrl,
  kLeftButton,
  kMiddleButton,
  kRightButton
};
inline constexpr std::size_t kLetterCount = 8;
inline constexpr std::size_t kKeyCount = 19;

// As SDL numbers them.
inline constexpr std::array<std::uint32_t, kLetterCount> kLetterScancodes = {
    26, 4, 22, 7, 20, 8, 21, 9};
std::optional<Key> KeyOf(std::uint32_t scancode);

// What the keyboard layout has on each letter's key; W, A, S, D and so on until
// told.
using Letters = std::array<char, kLetterCount>;
bool SetLetters(const Letters& letters);  // true if any changed
Letters CurrentLetters();

}  // namespace nightcap::overlay

#endif  // NIGHTCAP_OVERLAY_INPUT_KEYS_H_
