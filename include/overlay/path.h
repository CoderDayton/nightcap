// Copyright 2026 CoderDayton
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <cstdint>
#include <string_view>
#include <vector>

#include "overlay/spot.h"

namespace nightcap::overlay {

struct Matrix {
    float a = 1.0F, b = 0.0F, c = 0.0F, d = 1.0F, x = 0.0F, y = 0.0F;

    Point operator()(Point p) const { return {a * p.x + c * p.y + x, b * p.x + d * p.y + y}; }
    // `inner` first, as nested SVG groups go.
    Matrix operator*(const Matrix& inner) const;
};

constexpr Matrix Move(float x, float y) { return {1.0F, 0.0F, 0.0F, 1.0F, x, y}; }
constexpr Matrix Scale(float x, float y) { return {x, 0.0F, 0.0F, y, 0.0F, 0.0F}; }

struct Contour {
    std::vector<Point> points;
    bool closed = false;
};
using Path = std::vector<Contour>;

// An SVG path's `d`, with only the absolute commands M L H V C Q Z.
Path ReadPath(std::string_view d);
Path Ellipse(float radius_x, float radius_y);
Path Slab(float width, float height, float radius);
Path Moved(Path path, const Matrix& by);
// The shape of a line along it: round where it turns, flat where it ends.
Path Stroked(const Path& path, float width);

struct Coverage {
    std::uint32_t left = 0, top = 0, width = 0, height = 0;
    std::vector<float> amount;

    float At(std::uint32_t x, std::uint32_t y) const {
        if (x < left || y < top || x - left >= width || y - top >= height) return 0.0F;
        return amount[std::size_t{y - top} * width + (x - left)];
    }
};
Coverage Cover(const Path& path, std::uint32_t width, std::uint32_t height);

}
