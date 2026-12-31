// Copyright 2026 CoderDayton
// SPDX-License-Identifier: GPL-3.0-or-later

#include "overlay/path.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <utility>

namespace nightcap::overlay {
namespace {

constexpr int kCurveSteps = 16;
constexpr int kRows = 8;  // lines sampled in each row of pixels

class Reader {
public:
    explicit Reader(std::string_view text) : at_(text.data()), end_(text.data() + text.size()) {}

    Path Read() {
        char command = 0;
        while (Skip()) {
            if (*at_ >= 'A' && *at_ <= 'Z') command = *at_++;
            if (!Do(command)) break;
        }
        return std::move(path_);
    }

private:
    bool Skip() {
        while (at_ != end_ && (*at_ == ' ' || *at_ == ',')) ++at_;
        return at_ != end_;
    }

    float Number() {
        float value = 0.0F;
        Skip();
        const auto [next, error] = std::from_chars(at_, end_, value);
        ok_ = ok_ && error == std::errc();
        at_ = next;
        return value;
    }

    Point Pair() {
        const float x = Number();
        return {x, Number()};
    }

    void LineTo(Point to) {
        if (path_.empty() || path_.back().closed) path_.push_back({{pen_}, false});
        path_.back().points.push_back(to);
        pen_ = to;
    }

    void CurveTo(Point out, Point in, Point to) {
        const Point from = pen_;
        for (int i = 1; i <= kCurveSteps; ++i) {
            const float t = static_cast<float>(i) / kCurveSteps, s = 1.0F - t;
            const float p = s * s * s, q = 3.0F * s * s * t, r = 3.0F * s * t * t, u = t * t * t;
            LineTo({p * from.x + q * out.x + r * in.x + u * to.x, p * from.y + q * out.y + r * in.y + u * to.y});
        }
    }

    bool Do(char command) {
        switch (command) {
        case 'M':
            pen_ = Pair();
            path_.push_back({{pen_}, false});
            break;
        case 'L': LineTo(Pair()); break;
        case 'H': LineTo({Number(), pen_.y}); break;
        case 'V': LineTo({pen_.x, Number()}); break;
        case 'C': {
            const Point out = Pair(), in = Pair();
            CurveTo(out, in, Pair());
            break;
        }
        case 'Q': {
            const Point pull = Pair(), to = Pair(), from = pen_;
            const auto toward = [&](Point end) {
                return Point{end.x + (pull.x - end.x) * 2.0F / 3.0F, end.y + (pull.y - end.y) * 2.0F / 3.0F};
            };
            CurveTo(toward(from), toward(to), to);
            break;
        }
        case 'Z':
            if (path_.empty()) return false;
            path_.back().closed = true;
            pen_ = path_.back().points.front();
            break;
        default: return false;
        }
        return ok_;
    }

    const char* at_;
    const char* end_;
    Path path_;
    Point pen_;
    bool ok_ = true;
};

std::vector<Point> Circle(Point center, float radius_x, float radius_y, int sides) {
    std::vector<Point> points;
    points.reserve(static_cast<std::size_t>(sides));
    for (int i = 0; i < sides; ++i) {
        const float angle = 2.0F * 3.14159265F * static_cast<float>(i) / static_cast<float>(sides);
        points.push_back({center.x + radius_x * std::cos(angle), center.y + radius_y * std::sin(angle)});
    }
    return points;
}

}

Matrix Matrix::operator*(const Matrix& inner) const {
    const Point origin = (*this)({inner.x, inner.y});
    return {
        a * inner.a + c * inner.b,
        b * inner.a + d * inner.b,
        a * inner.c + c * inner.d,
        b * inner.c + d * inner.d,
        origin.x,
        origin.y};
}

Path ReadPath(std::string_view d) { return Reader(d).Read(); }

Path Ellipse(float radius_x, float radius_y) { return {{Circle({}, radius_x, radius_y, 72), true}}; }

Path Slab(float width, float height, float radius) {
    constexpr std::size_t kQuarter = 16;
    const std::vector<Point> circle = Circle({}, radius, radius, 4 * kQuarter);
    const float x = width / 2.0F - radius, y = height / 2.0F - radius;
    const Point corners[] = {{x, y}, {-x, y}, {-x, -y}, {x, -y}};
    Contour slab{{}, true};
    for (std::size_t quarter = 0; quarter < 4; ++quarter) {
        for (std::size_t i = 0; i <= kQuarter; ++i) {
            const Point p = circle[(quarter * kQuarter + i) % circle.size()];
            slab.points.push_back({corners[quarter].x + p.x, corners[quarter].y + p.y});
        }
    }
    return {slab};
}

Path Moved(Path path, const Matrix& by) {
    for (Contour& contour : path) {
        for (Point& point : contour.points) point = by(point);
    }
    return path;
}

Path Stroked(const Path& path, float width) {
    const float half = width / 2.0F;
    Path out;
    for (const Contour& contour : path) {
        const std::vector<Point>& points = contour.points;
        const std::size_t count = points.size(), lines = contour.closed ? count : count - 1;
        for (std::size_t i = 0; i < lines; ++i) {
            const Point from = points[i], to = points[(i + 1) % count];
            const float length = std::hypot(to.x - from.x, to.y - from.y);
            if (length <= 0.0F) continue;
            const float x = (to.y - from.y) / length * half, y = (from.x - to.x) / length * half;
            // Wound the way Circle() is, so that overlaps add up instead of cancelling out.
            out.push_back(
                {{{from.x + x, from.y + y}, {to.x + x, to.y + y}, {to.x - x, to.y - y}, {from.x - x, from.y - y}},
                 true});
        }
        for (std::size_t i = contour.closed ? 0 : 1; i < (contour.closed ? count : count - 1); ++i) {
            out.push_back({Circle(points[i], half, half, 16), true});
        }
    }
    return out;
}

Coverage Cover(const Path& path, std::uint32_t width, std::uint32_t height) {
    bool any = false;
    Point from, to;
    for (const Contour& contour : path) {
        for (const Point& p : contour.points) {
            from = any ? Point{std::min(from.x, p.x), std::min(from.y, p.y)} : p;
            to = any ? Point{std::max(to.x, p.x), std::max(to.y, p.y)} : p;
            any = true;
        }
    }
    const auto within = [](float at, std::uint32_t size) {
        return static_cast<std::uint32_t>(std::clamp(at, 0.0F, static_cast<float>(size)));
    };
    Coverage out;
    out.left = within(std::floor(from.x), width);
    out.top = within(std::floor(from.y), height);
    out.width = within(std::ceil(to.x), width) - out.left;
    out.height = within(std::ceil(to.y), height) - out.top;
    out.amount.assign(std::size_t{out.width} * out.height, 0.0F);
    if (out.amount.empty()) return out;

    std::vector<std::vector<std::pair<float, int>>> crossings(std::size_t{out.height} * kRows);
    const auto row_of = [&](float y) { return (y - static_cast<float>(out.top)) * kRows - 0.5F; };
    for (const Contour& contour : path) {
        const std::size_t count = contour.points.size();
        for (std::size_t i = 0; i < count; ++i) {
            Point upper = contour.points[i], lower = contour.points[(i + 1) % count];
            if (upper.y == lower.y) continue;
            const int way = upper.y < lower.y ? 1 : -1;
            if (way < 0) std::swap(upper, lower);
            const float slope = (lower.x - upper.x) / (lower.y - upper.y);
            const int first = std::max(static_cast<int>(std::ceil(row_of(upper.y))), 0);
            const int end = std::min(static_cast<int>(std::ceil(row_of(lower.y))), static_cast<int>(crossings.size()));
            for (int row = first; row < end; ++row) {
                const float y = static_cast<float>(out.top) + (static_cast<float>(row) + 0.5F) / kRows;
                const float x = upper.x + (y - upper.y) * slope - static_cast<float>(out.left);
                crossings[static_cast<std::size_t>(row)].emplace_back(x, way);
            }
        }
    }
    const float far = static_cast<float>(out.width);
    for (std::size_t row = 0; row < crossings.size(); ++row) {
        std::sort(crossings[row].begin(), crossings[row].end());
        float* line = &out.amount[row / kRows * out.width];
        int winding = 0;
        float start = 0.0F;
        for (const auto& [x, way] : crossings[row]) {
            const int before = std::exchange(winding, winding + way);
            if (before == 0) start = x;
            if (winding != 0) continue;
            const float left = std::clamp(start, 0.0F, far), right = std::clamp(x, 0.0F, far);
            for (auto pixel = static_cast<std::uint32_t>(left); pixel < out.width; ++pixel) {
                const float at = static_cast<float>(pixel);
                if (at >= right) break;
                line[pixel] += (std::min(right, at + 1.0F) - std::max(left, at)) / kRows;
            }
        }
    }
    return out;
}

}
