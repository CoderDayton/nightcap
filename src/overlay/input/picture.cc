#include "overlay/input/picture.h"

#include <algorithm>
#include <cmath>
#include <string>
#include <utility>

namespace nightcap::overlay {
namespace {

// In points, to match the frame rate's pill.
constexpr float kCap = 44.0F;
constexpr float kGap = 6.0F;
constexpr float kPitch = kCap + kGap;
constexpr float kCapRadius = 12.0F;
constexpr float kFont = 15.0F;
constexpr float kLitInset = 1.3F;
constexpr float kMouseGap = 14.0F;
constexpr float kMouseHeight = 144.0F;
constexpr float kPillPadding = 18.0F;
constexpr float kPillGap = 16.0F;
constexpr float kPillMouse = 28.0F;

// The mouse, in its own units: 144 high.
constexpr float kMouseWide = 86.0F;
constexpr float kMiddle = 43.0F;
constexpr float kButtonsEnd = 59.0F;
constexpr float kRingAt = 100.0F;
constexpr float kRing = 26.0F;
constexpr float kDot = 8.0F;

// Pixels between the keys at rest and the lit ones below them, so soft edges
// don't mix.
constexpr std::uint32_t kGutter = 2;

constexpr Color kPanel{0x12, 0x12, 0x15, 1.0F};
constexpr Color kDark{0x00, 0x00, 0x00, 1.0F};
constexpr Color kInk{0xff, 0xff, 0xff, 1.0F};

constexpr Color Faded(Color color, float opacity) {
  return {color.r, color.g, color.b, color.a * opacity};
}

// A fixed list, whatever its length.
template <typename T>
class List {
 public:
  template <std::size_t N>
  constexpr List(const T (&all)[N]) : first_(all), count_(N) {}
  constexpr const T* begin() const { return first_; }
  constexpr const T* end() const { return first_ + count_; }
  constexpr std::size_t size() const { return count_; }

 private:
  const T* first_;
  std::size_t count_;
};

struct Cap {
  Key key;
  const char* label;  // null for a letter
  float wide = 1.0F;  // in keys
};

struct Row {
  float indent;
  List<Cap> caps;
};

constexpr Cap kSteps[] = {
    {Key::kA, nullptr}, {Key::kS, nullptr}, {Key::kD, nullptr}};
constexpr Cap kForward[] = {{Key::kW, nullptr}};
constexpr Cap kJump[] = {{Key::kSpace, "Space", 3.0F}};
constexpr Row kMovementRows[] = {
    {1.0F, kForward}, {0.0F, kSteps}, {0.0F, kJump}};

constexpr Cap kActionTop[] = {
    {Key::kQ, nullptr}, {Key::kW, nullptr}, {Key::kE, nullptr}};
constexpr Cap kActionMiddle[] = {{Key::kShift, "Shift", 1.5F},
                                 {Key::kA, nullptr},
                                 {Key::kS, nullptr},
                                 {Key::kD, nullptr}};
constexpr Cap kActionBottom[] = {{Key::kCtrl, "Ctrl", 1.5F},
                                 {Key::kSpace, "Space", 3.0F}};
constexpr Row kActionRows[] = {
    {1.5F, kActionTop}, {0.0F, kActionMiddle}, {0.0F, kActionBottom}};

constexpr Cap kFullNumbers[] = {
    {Key::kOne, "1"}, {Key::kTwo, "2"}, {Key::kThree, "3"}, {Key::kFour, "4"}};
constexpr Cap kFullTop[] = {{Key::kTab, "Tab", 1.5F},
                            {Key::kQ, nullptr},
                            {Key::kW, nullptr},
                            {Key::kE, nullptr},
                            {Key::kR, nullptr}};
constexpr Cap kFullMiddle[] = {{Key::kShift, "Shift", 1.5F},
                               {Key::kA, nullptr},
                               {Key::kS, nullptr},
                               {Key::kD, nullptr},
                               {Key::kF, nullptr}};
constexpr Cap kFullBottom[] = {{Key::kCtrl, "Ctrl", 1.5F},
                               {Key::kSpace, "Space", 4.0F}};
constexpr Row kFullRows[] = {{1.5F, kFullNumbers},
                             {0.0F, kFullTop},
                             {0.0F, kFullMiddle},
                             {0.0F, kFullBottom}};

List<Row> RowsOf(KeyPreset preset) {
  switch (preset) {
    case KeyPreset::kMovement:
      return kMovementRows;
    case KeyPreset::kAction:
      return kActionRows;
    case KeyPreset::kFull:
      return kFullRows;
  }
  return kActionRows;
}

struct Box {
  Point from;
  Point to;

  Box In(float by) const {
    return {{from.x + by, from.y + by}, {to.x - by, to.y - by}};
  }
  Box Down(float by) const {
    return {{from.x, from.y + by}, {to.x, to.y + by}};
  }
};

struct PlacedCap {
  Key key;
  TextMask text;
  Box at;  // in whole pixels
};

struct Layout {
  std::vector<PlacedCap> caps;
  Box mouse;
  Size size;
};

std::uint32_t Whole(float pixels) {
  return static_cast<std::uint32_t>(std::lround(pixels));
}

class Painter {
 public:
  Painter(const KeysLook& look, const TextDrawer& text)
      : look_(look), text_(text) {}

  std::optional<KeysPicture> Paint(std::uint64_t id) {
    if (!(pill() ? LayPill() : LayRows())) return std::nullopt;
    const float sprite =
        std::ceil(std::max(2.0F * DotRadius(), 10.0F * unit()) + 1.0F);
    const std::uint32_t side = has_mouse() ? Whole(sprite) + 1 : 0;
    Canvas canvas(layout_.size.width + side, 2 * layout_.size.height + kGutter);
    KeysPicture out;
    out.size = layout_.size;
    out.radius = (pill() ? kCap / 2.0F : kCapRadius) * look_.scale;
    if (pill())
      canvas.Round({}, Far(), out.radius, Faded(kPanel, look_.opacity));
    for (const PlacedCap& cap : layout_.caps) PaintCap(canvas, cap, out);
    if (has_mouse()) PaintMouse(canvas, out);
    out.bitmap = canvas.Take(id);
    out.solid = PaintSolid(out.radius).Take(id + 1);
    return out;
  }

 private:
  bool pill() const { return look_.style == KeyStyle::kPill; }
  bool outline() const { return look_.style == KeyStyle::kOutline; }
  bool has_mouse() const { return look_.mouse != MouseParts::kOff; }
  // Pixels in one of the mouse's units.
  float unit() const {
    return (pill() ? kPillMouse / kMouseHeight : 1.0F) * look_.scale;
  }
  float DotRadius() const {
    return std::max(kDot * unit(), 2.0F * look_.scale);
  }
  Point Far() const {
    return {static_cast<float>(layout_.size.width),
            static_cast<float>(layout_.size.height)};
  }
  float lit() const {
    return static_cast<float>(layout_.size.height + kGutter);
  }

  std::optional<TextMask> Label(const Cap& cap) const {
    const std::string label =
        cap.label != nullptr
            ? std::string(cap.label)
            : std::string(1, look_.letters[static_cast<std::size_t>(cap.key)]);
    return text_ ? text_(label, kFont * look_.scale) : std::nullopt;
  }

  bool LayRows() {
    const float scale = look_.scale;
    const List<Row> rows = RowsOf(look_.preset);
    const float keys_high = static_cast<float>(rows.size()) * kPitch - kGap;
    float wide = 0.0F, top = 0.0F;
    for (const Row& row : rows) {
      float left = row.indent * kPitch;
      for (const Cap& cap : row.caps) {
        std::optional<TextMask> text = Label(cap);
        if (!text) return false;
        const float right = left + cap.wide * kPitch - kGap;
        layout_.caps.push_back(
            {cap.key,
             std::move(*text),
             {{std::round(left * scale), std::round(top * scale)},
              {std::round(right * scale), std::round((top + kCap) * scale)}}});
        left = right + kGap;
        wide = std::max(wide, right);
      }
      top += kPitch;
    }
    if (has_mouse()) {
      const float left = std::round((wide + kMouseGap) * scale);
      const float bottom = std::round(keys_high * scale);
      layout_.mouse = {{left, std::round(bottom - kMouseHeight * scale)},
                       {left + kMouseWide * scale, bottom}};
      wide += kMouseGap + kMouseWide;
    }
    layout_.size = {Whole(std::ceil(wide * scale)), Whole(keys_high * scale)};
    return true;
  }

  bool LayPill() {
    const float scale = look_.scale, high = std::round(kCap * scale);
    float left = std::round(kPillPadding * scale);
    for (const Row& row : RowsOf(look_.preset)) {
      for (const Cap& cap : row.caps) {
        std::optional<TextMask> text = Label(cap);
        if (!text) return false;
        const float right = left + static_cast<float>(text->width);
        layout_.caps.push_back(
            {cap.key, std::move(*text), {{left, 0.0F}, {right, high}}});
        left = right + std::round(kPillGap * scale);
      }
    }
    if (has_mouse()) {
      const float tall = kPillMouse * scale, top = (high - tall) / 2.0F;
      layout_.mouse = {{left, top}, {left + kMouseWide * unit(), top + tall}};
      left = layout_.mouse.to.x;
    } else {
      left -= std::round(kPillGap * scale);
    }
    layout_.size = {Whole(std::ceil(left + kPillPadding * scale)), Whole(high)};
    return true;
  }

  void Write(Canvas& canvas, const PlacedCap& cap, const Box& at,
             Color color) const {
    const float middle_x = (at.from.x + at.to.x) / 2.0F,
                middle_y = (at.from.y + at.to.y) / 2.0F;
    const float left = middle_x - static_cast<float>(cap.text.width) / 2.0F;
    if (outline() && color.r == kInk.r) {
      const float away = std::max(1.0F, look_.scale);
      for (const Point by :
           {Point{away, 0}, Point{-away, 0}, Point{0, away}, Point{0, -away}}) {
        canvas.Text(cap.text, left + by.x, middle_y + by.y, Faded(kDark, 0.3F));
      }
    }
    canvas.Text(cap.text, left, middle_y, color);
  }

  // White, with a dark edge to stay readable over a bright sky.
  void Trace(Canvas& canvas, const Box& at, float radius,
             float thickness) const {
    const float edge = look_.scale;
    canvas.Round(at.from, at.to, radius, Faded(kDark, 0.2F * look_.opacity));
    canvas.Outline(at.from, at.to, radius, thickness + 2.0F * edge,
                   Faded(kDark, 0.3F));
    const Box line = at.In(edge);
    canvas.Outline(line.from, line.to, radius - edge, thickness,
                   Faded(kInk, LineOpacity()));
  }

  float LineOpacity() const {
    return std::min(1.0F, 0.25F + 0.8F * look_.opacity);
  }

  static graphics::OverlayPiece Piece(const Box& from, const Box& to) {
    return {static_cast<std::int32_t>(from.from.x),
            static_cast<std::int32_t>(from.from.y),
            Whole(from.to.x - from.from.x),
            Whole(from.to.y - from.from.y),
            static_cast<std::int32_t>(to.from.x),
            static_cast<std::int32_t>(to.from.y)};
  }

  void PaintCap(Canvas& canvas, const PlacedCap& cap, KeysPicture& out) const {
    const float scale = look_.scale, radius = kCapRadius * scale;
    const Box& at = cap.at;
    const Box lit_at = at.Down(lit());
    if (pill()) {
      Write(canvas, cap, at, Faded(kInk, 0.34F));
      Write(canvas, cap, lit_at, kInk);
    } else {
      if (outline()) {
        Trace(canvas, at, radius, 2.0F * scale);
      } else {
        canvas.Round(at.from, at.to, radius, Faded(kPanel, look_.opacity));
      }
      Write(canvas, cap, at, kInk);
      const Box face = lit_at.In(outline() ? 0.0F : kLitInset * scale);
      canvas.Round(face.from, face.to, radius, kInk);
      Write(canvas, cap, lit_at, kPanel);
    }
    out.lit.push_back({cap.key, Piece(lit_at, at)});
  }

  Box Mouse(float left, float top, float right, float bottom) const {
    const Point at = layout_.mouse.from;
    const float u = unit();
    return {{at.x + left * u, at.y + top * u},
            {at.x + right * u, at.y + bottom * u}};
  }

  void PaintMouse(Canvas& canvas, KeysPicture& out) const {
    const float u = unit(), radius = kMouseWide / 2.0F * u;
    const Box body = layout_.mouse;
    if (outline()) {
      Trace(canvas, body, radius, 2.0F * u);
    } else {
      canvas.Round(body.from, body.to, radius,
                   pill() ? Faded(kInk, 0.16F) : Faded(kPanel, look_.opacity));
    }

    const float half = std::max(1.0F, (pill() ? 3.0F : 2.0F) * u) / 2.0F / u;
    const Color cut =
        pill() ? kPanel : Faded(kInk, outline() ? LineOpacity() : 0.2F);
    const float edge = outline() ? 3.0F : 0.0F;
    const Box down =
        Mouse(kMiddle - half, edge, kMiddle + half, kButtonsEnd - half);
    const Box across =
        Mouse(edge, kButtonsEnd - half, kMouseWide - edge, kButtonsEnd + half);
    canvas.Round(down.from, down.to, 0.0F, cut);
    canvas.Round(across.from, across.to, 0.0F, cut);
    const Box wheel = Mouse(38.0F, 18.0F, 48.0F, 42.0F);
    canvas.Round(wheel.from, wheel.to, 5.0F * u,
                 Faded(kInk, outline() ? 0.5F : 0.3F));

    // Both buttons lit, with the split between them and the wheel's slot cut
    // out.
    const Box lit_body = body.Down(lit());
    canvas.Round(lit_body.from, lit_body.to, radius, kInk);
    const auto carve = [&](const Box& at, float corner) {
      const Box below = at.Down(lit());
      canvas.Carve(below.from, below.to, corner);
    };
    carve(Mouse(-2.0F, kButtonsEnd - half, kMouseWide + 2.0F,
                kMouseHeight + 2.0F),
          0.0F);
    carve(Mouse(kMiddle - half, -1.0F / u, kMiddle + half, kButtonsEnd), 0.0F);
    carve(Mouse(35.0F, 15.0F, 51.0F, 45.0F), 8.0F * u);
    const float middle = std::round(body.from.x + kMiddle * u),
                top = std::floor(body.from.y);
    const float bottom = std::ceil(body.from.y + kButtonsEnd * u);
    const Box left{{std::floor(body.from.x), top}, {middle, bottom}};
    const Box right{{middle, top},
                    {std::min(std::ceil(body.to.x), Far().x), bottom}};
    out.lit.push_back({Key::kLeftButton, Piece(left.Down(lit()), left)});
    out.lit.push_back({Key::kRightButton, Piece(right.Down(lit()), right)});

    const float side = Far().x + 1.0F;
    const Box spot{{std::floor(wheel.from.x), std::floor(wheel.from.y)},
                   {std::ceil(wheel.to.x), std::ceil(wheel.to.y)}};
    const Point by{side - spot.from.x, -spot.from.y};
    const Box sprite{{side, 0.0F},
                     {side + spot.to.x - spot.from.x, spot.to.y - spot.from.y}};
    canvas.Round({wheel.from.x + by.x, wheel.from.y + by.y},
                 {wheel.to.x + by.x, wheel.to.y + by.y}, 5.0F * u, kInk);
    out.lit.push_back({Key::kMiddleButton, Piece(sprite, spot)});

    if (look_.mouse != MouseParts::kMovement) return;
    const Point center{body.from.x + kMiddle * u, body.from.y + kRingAt * u};
    if (!pill()) {
      const float ring = kRing * u;
      canvas.Outline({center.x - ring, center.y - ring},
                     {center.x + ring, center.y + ring}, ring, 2.0F * u,
                     Faded(kInk, outline() ? 0.35F : 0.16F));
    }
    const float dot = DotRadius(), wide = std::ceil(2.0F * dot);
    const float high = lit() + 1.0F;
    canvas.Disc({side + wide / 2.0F, high + wide / 2.0F}, dot, kInk);
    const Point rest{std::round(center.x - wide / 2.0F),
                     std::round(center.y - wide / 2.0F)};
    out.dot = Piece({{side, high}, {side + wide, high + wide}},
                    {rest, {rest.x + wide, rest.y + wide}});
    out.reach = (kRing - kDot) * u;
  }

  Canvas PaintSolid(float radius) const {
    Canvas canvas(layout_.size.width, layout_.size.height);
    if (pill()) {
      canvas.Round({}, Far(), radius, kPanel);
      return canvas;
    }
    for (const PlacedCap& cap : layout_.caps)
      canvas.Round(cap.at.from, cap.at.to, radius, kPanel);
    if (has_mouse()) {
      canvas.Round(layout_.mouse.from, layout_.mouse.to,
                   kMouseWide / 2.0F * unit(), kPanel);
    }
    return canvas;
  }

  const KeysLook& look_;
  const TextDrawer& text_;
  Layout layout_;
};

}  // namespace

std::optional<KeysPicture> PaintKeys(const KeysLook& look,
                                     const TextDrawer& text, std::uint64_t id) {
  return Painter(look, text).Paint(id);
}

}  // namespace nightcap::overlay
