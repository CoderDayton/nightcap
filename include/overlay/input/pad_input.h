// Copyright 2026 CoderDayton
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>

#include "mocktail/platform/platform_runtime.h"

namespace nightcap::overlay {

enum class PadKind : std::uint8_t { kXbox, kPlayStation };

// The face buttons go by place, since each maker names them differently.
enum class PadKey : std::uint8_t {
    kSouth,
    kEast,
    kWest,
    kNorth,
    kUp,
    kRight,
    kDown,
    kLeft,
    kLeftBumper,
    kRightBumper,
    kLeftTrigger,
    kRightTrigger,
    kView,
    kMenu,
    kHome,
    kTouchpad,
    kLeftStick,
    kRightStick
};
inline constexpr std::size_t kPadKeyCount = 18;

// The controller used last, or connected last while none was used.
bool SetPadKind(PadKind kind);  // true if it changed
PadKind CurrentPadKind();

struct PadState {
    std::uint32_t held = 0;
    std::array<std::int16_t, 4> sticks{};  // left x and y, right x and y; down is positive
};

// Follows every controller and tells the current feed about the one in use. Only for the input thread.
class PadReader {
public:
    // `deadzone` is the player's own, 0 to 0.5 of a stick's travel.
    void Handle(const mocktail::platform::PlatformEvent& event,
                double deadzone);

private:
    struct Pad {
        PadKind kind = PadKind::kXbox;
        std::uint32_t held = 0;
        std::uint32_t engaged = 0;
        std::array<std::int16_t, 6> axes{};
    };

    void Connected(const mocktail::platform::GamepadConnectionEvent& event);
    void Tell(std::int64_t id, Pad& pad, double deadzone);

    std::map<std::int64_t, Pad> pads_;
    std::optional<std::int64_t> used_;
};

}
