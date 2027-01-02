// Copyright 2026 CoderDayton
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <vector>

#include "overlay/input/pad_input.h"
#include "overlay/input/picture.h"

namespace nightcap::overlay {

struct PadLook {
    KeyStyle style = KeyStyle::kKeycaps;  // kPill leaves out the controller around the buttons
    PadKind kind = PadKind::kXbox;
    float scale = 1.0F;
    float opacity = 0.75F;
    friend bool operator==(const PadLook& a, const PadLook& b) {
        return a.style == b.style && a.kind == b.kind && a.scale == b.scale && a.opacity == b.opacity;
    }
    friend bool operator!=(const PadLook& a, const PadLook& b) { return !(a == b); }
};

// One bitmap: the controller at rest in its corner, and below it each part that changes.
struct PadPicture {
    struct Part {
        PadKey key = PadKey::kSouth;
        graphics::OverlayPiece piece;
    };
    struct Stick {
        graphics::OverlayPiece rest;
        graphics::OverlayPiece pressed;
        Point reach;  // from the middle, pushed all the way
    };

    std::shared_ptr<const graphics::OverlayBitmap> bitmap;
    std::shared_ptr<const graphics::OverlayBitmap> solid;
    Size size;
    float radius = 0.0F;
    std::vector<Part> lit;
    std::vector<Part> loose;  // these move when pressed, so they show only until then
    std::array<Stick, 2> sticks;
};

// `id` is the bitmap's; the solid one takes the next.
PadPicture PaintPad(const PadLook& look, std::uint64_t id);

}
