// Copyright 2026 CoderDayton
// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <cmath>
#include <functional>
#include <utility>

#include "overlay/input/pad.h"

namespace nightcap::overlay {
namespace {

// The drawing's own units; it is 1000 wide.
constexpr float kWide = 1000.0F;
constexpr float kHigh = 620.0F;
constexpr float kPointsAUnit = 0.26F;
constexpr float kRestOpacity = 0.75F;  // the look's opacity that the colors below are for

constexpr Color kWhite{0xff, 0xff, 0xff, 1.0F};
constexpr Color kSolid{0x12, 0x12, 0x15, 1.0F};
constexpr Color kLine{0xee, 0xee, 0xee, 1.0F};
constexpr Color kCap{0x55, 0x55, 0x5b, 1.0F};
constexpr Color kPressedMark{0x19, 0x1a, 0x1e, 1.0F};
constexpr Color kPlate{0xff, 0xff, 0xff, 0.055F};
constexpr Color kPanelFill{0xff, 0xff, 0xff, 0.07F};
constexpr Color kGuide{0xff, 0xff, 0xff, 0.5F};
constexpr Color kHomeFill{0xff, 0xff, 0xff, 0.16F};
constexpr float kShadowBlur = 2.5F;
constexpr float kShadow = 0.94F;
constexpr float kLineWidth = 5.0F;
constexpr float kGrown = 1.08F;      // a pressed face button
constexpr float kMarkReach = 11.0F;  // from a mark's middle to its sides

struct Colors {
    Color shell;
    Color edge;
    Color soft;
    Color well;
};
constexpr Colors kSolidColors{{15, 16, 19, 0.76F}, {255, 255, 255, 0.15F}, {255, 255, 255, 0.29F}, {14, 14, 16, 0.60F}};
constexpr Colors kOutlineColors{
    {12, 13, 17, 0.115F}, {255, 255, 255, 0.72F}, {255, 255, 255, 0.34F}, {8, 9, 12, 0.315F}};
constexpr Colors kControlsColors{
    {15, 16, 19, 0.76F}, {255, 255, 255, 0.15F}, {100, 104, 109, 0.88F}, {20, 20, 23, 0.74F}};

struct FaceArt {
    PadKey key;
    Point way;
    Color color;
    const char* mark;  // nothing for a circle
};

struct Art {
    const char* shell;
    const char* bridge;
    const char* trigger;
    const char* hinge;  // the triggers show only above this
    const char* bumper;
    std::array<Point, 2> sticks;
    Point well;
    Point cap;
    Point face_at;
    Point face_apart;
    Point face;
    float mark_scale;
    float mark_width;
    std::array<FaceArt, 4> faces;
    Point arrows;
    const char* cross;  // under all four arrows
    const char* arrow;
};

constexpr Art kXbox{
    .shell =
        "M500 166 C423 166 394 169 347 145 C300 120 267 105 217 111 Q119 117 81 214 C49 295 14 429 22 499 C28 563 "
        "64 598 122 598 C182 598 252 548 304 517 C333 499 352 496 379 496 L621 496 C648 496 667 499 696 517 C748 "
        "548 818 598 878 598 C936 598 972 563 978 499 C986 429 951 295 919 214 Q881 117 783 111 C733 105 700 120 "
        "653 145 C606 169 577 166 500 166Z",
    .bridge =
        "M307 78 C355 91 368 119 448 119 H552 C632 119 645 91 693 78 L686 119 Q668 128 650 139 C606 162 577 159 "
        "500 159 C423 159 394 162 350 139 Q332 128 314 119Z",
    .trigger = "M174 105 L189 36 Q192 17 215 17 H241 Q260 17 262 36 L267 101Z",
    .hinge = "M116 122 C143 83 194 63 241 67 Q274 68 300 79 V0 H100 V180Z",
    .bumper =
        "M109 143 L114 129 Q116 122 121 115 C149 81 196 64 241 67 Q270 68 295 77 Q300 79 301 85 L306 111 Q307 "
        "116 302 114 C242 92 170 98 115 148 Q106 157 109 143Z",
    .sticks = {{{224, 271}, {635, 411}}},
    .well = {72, 64},
    .cap = {48, 42},
    .face_at = {749, 278},
    .face_apart = {63, 62},
    .face = {29, 28.5F},
    .mark_scale = 1.08F,
    .mark_width = 6.5F,
    .faces =
        {{{PadKey::kSouth, {0, 1}, {0x7c, 0xd0, 0x4b}, "M-11 13L-1 -13H1L11 13M-8 5H8"},
          {PadKey::kEast, {1, 0}, {0xeb, 0x57, 0x50}, "M-9 0H2C13 0 13 -13 2 -13H-9V13H3C15 13 15 0 2 0"},
          {PadKey::kWest, {-1, 0}, {0x6d, 0xaa, 0xe7}, "M-10 -13L10 13M-10 13L10 -13"},
          {PadKey::kNorth, {0, -1}, {0xeb, 0xc2, 0x47}, "M-11 -13L0 2L11 -13M0 2V13"}}},
    .arrows = {365, 401},
    .cross =
        "M-26 -66 Q-26 -76 -16 -76 H16 Q26 -76 26 -66 V-26 H66 Q76 -26 76 -16 V16 Q76 26 66 26 H26 V66 Q26 76 16 "
        "76 H-16 Q-26 76 -26 66 V26 H-66 Q-76 26 -76 16 V-16 Q-76 -26 -66 -26 H-26Z",
    .arrow = "M-26 -66 Q-26 -76 -16 -76 H16 Q26 -76 26 -66 V-26 L0 0 L-26 -26Z"};

constexpr Art kPlayStation{
    .shell =
        "M500 143 L335 143 C287 143 272 126 218 127 C148 127 109 159 83 228 C58 296 20 451 24 509 C27 561 55 590 "
        "100 590 C169 590 192 523 213 474 Q225 447 249 465 C274 482 296 505 360 505 Q399 505 429 489 Q444 481 470 "
        "481 H530 Q556 481 571 489 Q601 505 640 505 C704 505 726 482 751 465 Q775 447 787 474 C808 523 831 590 900 "
        "590 C945 590 973 561 976 509 C980 451 942 296 917 228 C891 159 852 127 782 127 C728 126 713 143 665 143Z",
    .bridge = "M307 87 Q326 96 348 96 H652 Q674 96 693 87 L686 134 Q676 136 665 136 H335 Q324 136 314 134Z",
    .trigger = "M174 110 L189 36 Q192 17 215 17 H241 Q260 17 262 36 L267 108Z",
    .hinge = "M116 131 C143 92 194 72 241 76 Q274 77 300 88 V0 H100 V180Z",
    .bumper =
        "M109 153 L114 138 Q116 131 121 124 C149 90 196 73 241 76 Q270 77 295 86 Q300 88 301 94 L306 127 Q307 "
        "132 302 130 C239 111 168 113 115 159 Q106 167 109 153Z",
    .sticks = {{{360, 411}, {640, 411}}},
    .well = {74, 66},
    .cap = {50, 44},
    .face_at = {803, 305},
    .face_apart = {61, 60},
    .face = {28, 28},
    .mark_scale = 1.14F,
    .mark_width = 6.0F,
    .faces =
        {{{PadKey::kSouth, {0, 1}, {0x88, 0xaf, 0xf6}, "M-11.5 -11.5L11.5 11.5M-11.5 11.5L11.5 -11.5"},
          {PadKey::kEast, {1, 0}, {0xf3, 0x69, 0x62}, nullptr},
          {PadKey::kWest, {-1, 0}, {0xec, 0x90, 0xc5}, "M-11 -11H11V11H-11Z"},
          {PadKey::kNorth, {0, -1}, {0x69, 0xde, 0xc6}, "M0 -15.5L13.5 7.8H-13.5Z"}}},
    .arrows = {210, 281},
    .cross = nullptr,
    .arrow = "M-26 -66 Q-26 -76 -16 -76 H16 Q26 -76 26 -66 V-34 L0 -8 L-26 -34Z"};

constexpr Matrix kMirrored{-1.0F, 0.0F, 0.0F, 1.0F, kWide, 0.0F};

struct Box {
    Point from;
    Point to;
};

Box Around(const Path& path) {
    Box all{path.front().points.front(), path.front().points.front()};
    for (const Contour& contour : path) {
        for (const Point& p : contour.points) {
            all.from = {std::min(all.from.x, p.x), std::min(all.from.y, p.y)};
            all.to = {std::max(all.to.x, p.x), std::max(all.to.y, p.y)};
        }
    }
    return all;
}

class Painter {
public:
    explicit Painter(const PadLook& look)
        : look_(look),
          art_(look.kind == PadKind::kXbox ? kXbox : kPlayStation),
          colors_(outline() ? kOutlineColors
                  : bare()  ? kControlsColors
                            : kSolidColors),
          size_{Whole(std::ceil(kWide * unit())), Whole(std::ceil(kHigh * unit()))} {
        const float fade = look.opacity / kRestOpacity;
        for (Color* color : {&colors_.shell, &line_}) color->a = std::min(color->a * fade, 1.0F);
        if (bare()) {
            for (Color* color : {&colors_.soft, &colors_.well}) color->a = std::min(color->a * fade, 1.0F);
        }
    }

    PadPicture Paint(std::uint64_t id) {
        PadPicture out;
        out.size = size_;
        out.radius = 24.0F * look_.scale;
        Canvas rest(size_.width, size_.height), solid(size_.width, size_.height);
        PaintShell(rest, solid);
        PaintShoulders(solid);
        PaintMiddle(rest, solid);
        PaintArrows(rest, solid);
        PaintFaces(rest, solid);
        PaintSticks(rest, solid, out);

        // Each part that changes has a place of its own in the bitmap, in rows under the controller.
        constexpr std::uint32_t kGutter = 1;
        std::uint32_t x = 0, y = size_.height + kGutter, high = 0;
        for (Sprite& sprite : sprites_) {
            graphics::OverlayPiece& piece = sprite.piece;
            if (x != 0 && x + piece.width > size_.width) x = 0, y += std::exchange(high, 0) + kGutter;
            piece.from_x = static_cast<std::int32_t>(x);
            piece.from_y = static_cast<std::int32_t>(y);
            x += piece.width + kGutter;
            high = std::max(high, piece.height);
        }
        Canvas canvas(size_.width, y + high);
        canvas.Copy(rest, 0, 0);
        for (const Sprite& sprite : sprites_) {
            const graphics::OverlayPiece& piece = sprite.piece;
            Canvas part(piece.width, piece.height);
            sprite.draw(part, Move(static_cast<float>(-piece.x), static_cast<float>(-piece.y)) * units());
            canvas.Copy(part, static_cast<std::uint32_t>(piece.from_x), static_cast<std::uint32_t>(piece.from_y));
            sprite.keep(out, piece);
        }
        out.bitmap = canvas.Take(id);
        out.solid = solid.Take(id + 1);
        return out;
    }

private:
    using Draw = std::function<void(Canvas&, const Matrix& units)>;
    struct Sprite {
        graphics::OverlayPiece piece;
        Draw draw;
        std::function<void(PadPicture&, const graphics::OverlayPiece&)> keep;
    };

    static std::uint32_t Whole(float pixels) { return static_cast<std::uint32_t>(std::lround(pixels)); }
    bool outline() const { return look_.style == KeyStyle::kOutline; }
    bool bare() const { return look_.style == KeyStyle::kPill; }
    float unit() const { return kPointsAUnit * look_.scale; }
    Matrix units() const { return Scale(unit(), unit()); }
    float Shadow() const { return kShadowBlur * unit(); }
    float OnPixel(float at) const { return std::round(at * unit()) / unit(); }

    void Add(const Path& shape, float room, Draw draw, decltype(Sprite::keep) keep) {
        const Box at = Around(Moved(shape, units()));
        const float edge = room * unit() + 1.0F;
        graphics::OverlayPiece piece;
        const float left = std::max(std::floor(at.from.x - edge), 0.0F);
        const float top = std::max(std::floor(at.from.y - edge), 0.0F);
        const float right = std::min(std::ceil(at.to.x + edge), static_cast<float>(size_.width));
        const float bottom = std::min(std::ceil(at.to.y + edge), static_cast<float>(size_.height));
        piece.x = static_cast<std::int32_t>(left);
        piece.y = static_cast<std::int32_t>(top);
        piece.width = static_cast<std::uint32_t>(right - left);
        piece.height = static_cast<std::uint32_t>(bottom - top);
        sprites_.push_back({piece, std::move(draw), std::move(keep)});
    }
    void AddLit(PadKey key, const Path& shape, float room, Draw draw) {
        Add(shape, room, std::move(draw),
            [key](PadPicture& out, const graphics::OverlayPiece& piece) { out.lit.push_back({key, piece}); });
    }

    static void Fill(Canvas& canvas, const Matrix& to, const Path& shape, Color color, const Path* inside = nullptr) {
        canvas.Paint(Moved(shape, to), color, inside);
    }
    static void Stroke(Canvas& canvas, const Matrix& to, const Path& shape, float width, Color color,
                       const Path* inside = nullptr) {
        canvas.Paint(Stroked(Moved(shape, to), width * std::abs(to.d)), color, inside);
    }

    void PaintShell(Canvas& rest, Canvas& solid) const {
        if (bare()) return;
        Shadowed(rest, [&](Canvas& on) {
            for (const char* path : {art_.shell, art_.bridge}) {
                const Path shape = ReadPath(path);
                Fill(on, units(), shape, colors_.shell);
                if (outline()) Stroke(on, units(), shape, kLineWidth, line_);
                Fill(solid, units(), shape, kSolid);
            }
        });
    }

    // Their shadows and places change when pressed, so none of them is in the picture at rest.
    void PaintShoulders(Canvas& solid) {
        const auto add = [this](PadKey key, const Path& shape, const Matrix& pressed, auto draw) {
            const float room = kLineWidth + 3.0F * kShadowBlur;
            AddLit(key, Moved(shape, pressed), room, [this, draw, pressed](Canvas& canvas, const Matrix& to) {
                Shadowed(canvas, [&](Canvas& on) { draw(on, to * pressed, kWhite, kLine); });
            });
            Add(
                shape, room,
                [this, draw](Canvas& canvas, const Matrix& to) {
                    Shadowed(canvas, [&](Canvas& on) { draw(on, to, colors_.shell, line_); });
                },
                [key](PadPicture& out, const graphics::OverlayPiece& piece) { out.loose.push_back({key, piece}); });
        };
        for (const bool right : {false, true}) {
            const Matrix side = right ? kMirrored : Matrix{};
            const Path trigger = Moved(ReadPath(art_.trigger), side), bumper = Moved(ReadPath(art_.bumper), side);
            const Path hinge = Moved(ReadPath(art_.hinge), side * Move(0.0F, -7.0F));
            const auto draw_trigger = [this, trigger, hinge](Canvas& canvas, const Matrix& to, Color fill, Color line) {
                const Path inside = Moved(hinge, to);
                Fill(canvas, to, trigger, fill, &inside);
                if (outline()) Stroke(canvas, to, trigger, kLineWidth, line, &inside);
            };
            const auto draw_bumper = [this, bumper](Canvas& canvas, const Matrix& to, Color fill, Color line) {
                Fill(canvas, to, bumper, fill);
                if (outline()) Stroke(canvas, to, bumper, kLineWidth, line);
            };
            Fill(solid, units(), trigger, kSolid);
            Fill(solid, units(), bumper, kSolid);
            add(right ? PadKey::kRightTrigger : PadKey::kLeftTrigger, trigger, Matrix{}, draw_trigger);
            add(right ? PadKey::kRightBumper : PadKey::kLeftBumper, bumper, Move(0.0F, 3.0F), draw_bumper);
        }
    }

    void PaintPlate(Canvas& rest, const Matrix& at, float radius_x, float radius_y) const {
        Shadowed(rest, [&](Canvas& on) { Fill(on, units() * at, Ellipse(radius_x, radius_y), kPlate); });
    }

    template <typename Drawing>
    void Shadowed(Canvas& canvas, Drawing drawing) const {
        if (!outline()) {
            drawing(canvas);
            return;
        }
        Canvas layer(canvas.width(), canvas.height());
        drawing(layer);
        canvas.Stack(layer, Shadow(), kShadow);
    }

    // A button of one color, with a line of its own around some.
    void Button(Canvas& rest, Canvas& solid, PadKey key, Point at, const Path& centered, Color fill, float line = 0.0F,
                bool shown = true) {
        const Path shape = Moved(centered, Move(at.x, at.y));
        if (shown) {
            Fill(rest, units(), shape, fill);
            if (line > 0.0F) Stroke(rest, units(), shape, line, colors_.soft);
            if (bare()) Fill(solid, units(), shape, kSolid);
        }
        AddLit(key, shape, line, [this, shape, line, shown](Canvas& canvas, const Matrix& to) {
            Fill(canvas, to, shape, kWhite);
            if (line <= 0.0F) return;
            // The line's outer half is already there at rest.
            const Path inside = Moved(shape, to);
            Stroke(canvas, to, shape, line, colors_.soft, shown ? &inside : nullptr);
        });
    }

    void PaintMiddle(Canvas& rest, Canvas& solid) {
        if (look_.kind == PadKind::kXbox) {
            Button(rest, solid, PadKey::kHome, {500, 228}, Slab(66, 62, 31), bare() ? colors_.soft : kGuide);
            Button(rest, solid, PadKey::kView, {416, 273}, Slab(44, 41, 20.5F), colors_.soft);
            Button(rest, solid, PadKey::kMenu, {584, 273}, Slab(44, 41, 20.5F), colors_.soft);
            return;
        }
        Button(rest, solid, PadKey::kTouchpad, {500, 232}, Slab(312, 142, 17), kPanelFill, 3.5F, !bare());
        Button(rest, solid, PadKey::kView, {309, 193}, Slab(30, 48, 15), colors_.soft);
        Button(rest, solid, PadKey::kMenu, {691, 193}, Slab(30, 48, 15), colors_.soft);
        Button(rest, solid, PadKey::kHome, {500, 401}, Slab(42, 40, 20), bare() ? colors_.soft : kHomeFill, 5.0F);
    }

    void PaintArrows(Canvas& rest, Canvas& solid) {
        const Matrix place = Move(art_.arrows.x, art_.arrows.y) * Scale(1.0F, 0.92F);
        if (art_.cross != nullptr) {
            const Path cross = Moved(ReadPath(art_.cross), place);
            Fill(rest, units(), cross, colors_.soft);
            if (bare()) Fill(solid, units(), cross, kSolid);
        } else if (!bare()) {
            PaintPlate(rest, place, 110, 110);
        }
        constexpr PadKey kKeys[] = {PadKey::kUp, PadKey::kRight, PadKey::kDown, PadKey::kLeft};
        Matrix turn;
        for (const PadKey key : kKeys) {
            const Path arrow = Moved(ReadPath(art_.arrow), place * turn);
            if (art_.cross == nullptr) {
                Fill(rest, units(), arrow, colors_.soft);
                if (bare()) Fill(solid, units(), arrow, kSolid);
            }
            AddLit(key, arrow, 0.0F, [arrow](Canvas& canvas, const Matrix& to) { Fill(canvas, to, arrow, kWhite); });
            turn = Matrix{0.0F, 1.0F, -1.0F, 0.0F, 0.0F, 0.0F} * turn;
        }
    }

    void PaintFaces(Canvas& rest, Canvas& solid) {
        const Matrix place = Move(art_.face_at.x, art_.face_at.y);
        if (look_.kind == PadKind::kPlayStation && !bare()) PaintPlate(rest, place, 110, 102);
        const Path key = Ellipse(art_.face.x, art_.face.y);
        // Whole pixels, from the middle of a button to the line's outer edge: a small mark blurs otherwise.
        const float thick = std::max(std::round(art_.mark_width * unit() + 0.3F), 1.0F), line = thick / unit();
        const float reach = std::round(kMarkReach * art_.mark_scale * unit() + thick / 2.0F) - thick / 2.0F;
        const float size = reach / (kMarkReach * unit());
        for (const FaceArt& face : art_.faces) {
            const Matrix at = place * Move(OnPixel(art_.face_at.x + face.way.x * art_.face_apart.x) - art_.face_at.x,
                                           OnPixel(art_.face_at.y + face.way.y * art_.face_apart.y) - art_.face_at.y);
            const Path mark = Moved(face.mark != nullptr ? ReadPath(face.mark) : Ellipse(12, 12), Scale(size, size));
            const auto draw = [key, mark, line](Canvas& canvas, const Matrix& to, float grown, Color fill, Color edge,
                                                Color ink) {
                Fill(canvas, to * Scale(grown, grown), key, fill);
                Stroke(canvas, to * Scale(grown, grown), key, 4.0F, edge);
                Stroke(canvas, to, mark, line, ink);
            };
            draw(rest, units() * at, 1.0F, colors_.well, colors_.edge, face.color);
            if (bare()) Fill(solid, units() * at, key, kSolid);
            // Only the button grows, so its mark stays sharp.
            AddLit(face.key, Moved(key, at * Scale(kGrown, kGrown)), 4.0F,
                   [draw, at](Canvas& canvas, const Matrix& to) {
                       draw(canvas, to * at, kGrown, kWhite, kWhite, kPressedMark);
                   });
        }
    }

    void PaintSticks(Canvas& rest, Canvas& solid, PadPicture& out) {
        const Path well = Ellipse(art_.well.x, art_.well.y), cap = Ellipse(art_.cap.x, art_.cap.y);
        for (std::size_t i = 0; i < art_.sticks.size(); ++i) {
            const Matrix at = Move(art_.sticks[i].x, art_.sticks[i].y), middle = at * Move(0.0F, 8.0F);
            Fill(rest, units() * at, well, colors_.well);
            Stroke(rest, units() * at, well, 4.0F, colors_.edge);
            if (bare()) Fill(solid, units() * at, well, kSolid);
            for (const bool pressed : {false, true}) {
                const Matrix place = pressed ? middle * Scale(0.96F, 0.96F) : middle;
                Add(
                    Moved(cap, place), kLineWidth,
                    [cap, place, pressed](Canvas& canvas, const Matrix& to) {
                        Fill(canvas, to * place, cap, pressed ? kWhite : kCap);
                        Stroke(canvas, to * place, cap, kLineWidth, kWhite);
                    },
                    [i, pressed](PadPicture& picture, const graphics::OverlayPiece& piece) {
                        (pressed ? picture.sticks[i].pressed : picture.sticks[i].rest) = piece;
                    });
            }
            out.sticks[i].reach = {39.0F * unit(), 32.0F * unit()};
        }
    }

    const PadLook& look_;
    const Art& art_;
    Colors colors_;
    Color line_ = kLine;
    Size size_;
    std::vector<Sprite> sprites_;
};

}

PadPicture PaintPad(const PadLook& look, std::uint64_t id) { return Painter(look).Paint(id); }

}
