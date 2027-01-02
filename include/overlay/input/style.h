#ifndef NIGHTCAP_OVERLAY_INPUT_STYLE_H_
#define NIGHTCAP_OVERLAY_INPUT_STYLE_H_

#include <cstdint>

namespace nightcap::overlay {

enum class KeyStyle : std::uint8_t { kKeycaps, kOutline, kPill };
enum class KeyPreset : std::uint8_t { kMovement, kAction, kFull };
enum class MouseParts : std::uint8_t { kOff, kClicks, kMovement };

}  // namespace nightcap::overlay

#endif  // NIGHTCAP_OVERLAY_INPUT_STYLE_H_
