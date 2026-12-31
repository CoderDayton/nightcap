// Copyright 2026 CoderDayton
// SPDX-License-Identifier: GPL-3.0-or-later

#include "overlay/input/pad_input.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <memory>
#include <variant>

#include "overlay/input/feed.h"

namespace nightcap::overlay {
namespace {

constexpr std::uint32_t Bit(PadKey key) { return 1U << static_cast<unsigned>(key); }

constexpr std::uint32_t kTriggers = Bit(PadKey::kLeftTrigger) | Bit(PadKey::kRightTrigger);
// Bits past the buttons', for a stick pushed far enough to count as used.
constexpr std::uint32_t kPushed = 1U << kPadKeyCount;

constexpr double kFull = 32767.0;
// A stick at rest is a little off its middle, so the picture always has some deadzone.
constexpr double kLeastDeadzone = 0.08;

struct Range {
    double on;
    double off;
};
constexpr Range kPulled = {0.05, 0.03};
// A worn stick or trigger drifts below this, and must not take the overlay from the keys.
constexpr Range kUsed = {0.3, 0.2};

bool Past(const Range& range, double value, bool was) { return value >= (was ? range.off : range.on); }

std::uint32_t ButtonBit(std::uint8_t button) {
    switch (button) {  // as SDL numbers them
    case 0: return Bit(PadKey::kSouth);
    case 1: return Bit(PadKey::kEast);
    case 2: return Bit(PadKey::kWest);
    case 3: return Bit(PadKey::kNorth);
    case 4: return Bit(PadKey::kView);
    case 5: return Bit(PadKey::kHome);
    case 6: return Bit(PadKey::kMenu);
    case 7: return Bit(PadKey::kLeftStick);
    case 8: return Bit(PadKey::kRightStick);
    case 9: return Bit(PadKey::kLeftBumper);
    case 10: return Bit(PadKey::kRightBumper);
    case 11: return Bit(PadKey::kUp);
    case 12: return Bit(PadKey::kDown);
    case 13: return Bit(PadKey::kLeft);
    case 14: return Bit(PadKey::kRight);
    case 20: return Bit(PadKey::kTouchpad);
    default: return 0;
    }
}

PadKind KindOf(mocktail::platform::GamepadFamily family) {
    const bool sony =
        family == mocktail::platform::GamepadFamily::kPlayStation4 || family == mocktail::platform::GamepadFamily::kPlayStation5;
    return sony ? PadKind::kPlayStation : PadKind::kXbox;
}

struct StickAt {
    double x = 0.0;
    double y = 0.0;
};

// Radial, with the rest of the travel stretched back to the full range. A square-gated stick reaches past radius 1
// in the corners, so each axis is capped and not the radius.
StickAt PastDeadzone(StickAt at, double deadzone) {
    const double length = std::hypot(at.x, at.y);
    if (length <= deadzone) return {};
    const double scale = (length - deadzone) / ((1.0 - deadzone) * length);
    return {std::clamp(at.x * scale, -1.0, 1.0), std::clamp(at.y * scale, -1.0, 1.0)};
}

std::atomic<PadKind> g_kind{PadKind::kXbox};

void TellKind(PadKind kind) {
    if (const std::shared_ptr<Feed> feed = CurrentFeed()) {
        feed->Kind(kind);
    } else {
        SetPadKind(kind);
    }
}

}

bool SetPadKind(PadKind kind) { return g_kind.exchange(kind, std::memory_order_relaxed) != kind; }

PadKind CurrentPadKind() { return g_kind.load(std::memory_order_relaxed); }

void PadReader::Handle(const mocktail::platform::PlatformEvent& event, double deadzone) {
    if (const auto* connection = std::get_if<mocktail::platform::GamepadConnectionEvent>(&event.payload)) {
        Connected(*connection);
    } else if (const auto* button = std::get_if<mocktail::platform::GamepadButtonEvent>(&event.payload)) {
        const std::uint32_t bit = ButtonBit(button->button);
        if (bit == 0) return;
        Pad& pad = pads_[button->instance_id];
        pad.held = button->pressed ? pad.held | bit : pad.held & ~bit;
        Tell(button->instance_id, pad, deadzone);
    } else if (const auto* axis = std::get_if<mocktail::platform::GamepadAxisEvent>(&event.payload)) {
        Pad& pad = pads_[axis->instance_id];
        if (axis->axis >= pad.axes.size()) return;
        pad.axes[axis->axis] = axis->value;
        Tell(axis->instance_id, pad, deadzone);
    }
}

void PadReader::Connected(const mocktail::platform::GamepadConnectionEvent& event) {
    if (event.connected) {
        Pad& pad = pads_[event.instance_id];
        pad.kind = KindOf(event.descriptor.family);
        if (!used_ || used_ == event.instance_id) TellKind(pad.kind);
        return;
    }
    pads_.erase(event.instance_id);
    const bool was_used = used_ == event.instance_id;
    if (was_used) used_.reset();
    // Ids only grow, so the last one was connected last.
    if (!used_ && !pads_.empty()) TellKind(pads_.rbegin()->second.kind);
    if (!was_used) return;
    if (const std::shared_ptr<Feed> feed = CurrentFeed()) feed->Pad({}, false);
}

void PadReader::Tell(std::int64_t id, Pad& pad, double deadzone) {
    PadState state;
    std::uint32_t engaged = pad.held & ~kTriggers;
    for (std::size_t side = 0; side < 2; ++side) {
        const std::uint32_t trigger = Bit(PadKey::kLeftTrigger) << side, push = kPushed << side;
        const double pull = pad.axes[4 + side] / kFull;
        pad.held = Past(kPulled, pull, (pad.held & trigger) != 0) ? pad.held | trigger : pad.held & ~trigger;
        if (Past(kUsed, pull, (pad.engaged & trigger) != 0)) engaged |= trigger;

        const StickAt at = PastDeadzone(
            {pad.axes[side * 2] / kFull, pad.axes[side * 2 + 1] / kFull}, std::max(deadzone, kLeastDeadzone));
        const double length = std::hypot(at.x, at.y);
        if (Past(kUsed, length, (pad.engaged & push) != 0)) engaged |= push;
        // Some sticks reach further on the diagonals; the drawn one stays in its ring.
        const double fit = kFull / std::max(length, 1.0);
        state.sticks[side * 2] = static_cast<std::int16_t>(std::lround(at.x * fit));
        state.sticks[side * 2 + 1] = static_cast<std::int16_t>(std::lround(at.y * fit));
    }
    state.held = pad.held;
    const bool used = (engaged & ~pad.engaged) != 0;
    pad.engaged = engaged;
    if (used) {
        used_ = id;
        TellKind(pad.kind);
    }
    if (used_ != id) return;
    if (const std::shared_ptr<Feed> feed = CurrentFeed()) feed->Pad(state, used);
}

}
