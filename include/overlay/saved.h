#ifndef NIGHTCAP_OVERLAY_SAVED_H_
#define NIGHTCAP_OVERLAY_SAVED_H_

#include <array>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>

#include "overlay/spot.h"

namespace nightcap::overlay {

inline constexpr float kSmallestSize = 0.5F;
inline constexpr float kLargestSize = 2.5F;

struct Style {
  float size = 1.0F;
  float opacity = 0.75F;  // of what is behind the text
  friend bool operator==(const Style& a, const Style& b) {
    return a.size == b.size &&
           a.opacity == b.opacity;
  }
  friend bool operator!=(const Style& a, const Style& b) {
    return !(a == b);
  }
};

// Inside the limits and on a step of 5%, so a drag redraws the item a few times
// rather than at every pixel.
Style Stepped(Style style);

using Styles = std::array<Style, kItemCount>;

struct Saved {
  Spots spots;
  Styles styles;
  // Which of an item's parts were last on, for turning it on again. The item
  // says what each bit is; 0 is never.
  std::array<std::uint32_t, kItemCount> parts{};
  friend bool operator==(const Saved& a, const Saved& b) {
    return a.spots == b.spots &&
           a.styles == b.styles &&
           a.parts == b.parts;
  }
  friend bool operator!=(const Saved& a, const Saved& b) {
    return !(a == b);
  }
};

// A missing file holds nothing; an entry that can't be used is left out.
std::optional<Saved> Load(const std::filesystem::path& file,
                          std::string* error);
bool Save(const std::filesystem::path& file, const Saved& saved,
          std::string* error);

}  // namespace nightcap::overlay

#endif  // NIGHTCAP_OVERLAY_SAVED_H_
