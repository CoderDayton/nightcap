#ifndef NIGHTCAP_OVERLAY_FADE_H_
#define NIGHTCAP_OVERLAY_FADE_H_

#include <algorithm>

namespace nightcap::overlay {

// True while it still moves.
inline bool Toward(float& value, float target, float step) {
  value = value < target ? std::min(target, value + step)
                         : std::max(target, value - step);
  return value != target;
}

inline float Eased(float t) { return t * t * (3.0F - 2.0F * t); }

inline float Mix(float from, float to, float t) {
  return from + (to - from) * t;
}

}  // namespace nightcap::overlay

#endif  // NIGHTCAP_OVERLAY_FADE_H_
