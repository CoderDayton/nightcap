#include <algorithm>
#include <cmath>
#include <cstdio>
#include <map>
#include <unordered_map>

#include "plugins/panel.h"

namespace nightcap::plugins::panel {
namespace {

// The theme a plugin starts from; it matches Nightcap's own HUD.
constexpr Color kInk{255, 255, 255, 255};
constexpr Color kSecondary{255, 255, 255, 184};
constexpr Color kAccent{0x3f, 0xd4, 0x7d, 255};
constexpr Color kTrack{255, 255, 255, 64};
constexpr Color kPanelBackground{0x16, 0x17, 0x1b, 224};
// Drawn when the panel sets neither border nor background, so the card holds its edge over
// Roblox's own dark UI.
constexpr Color kPanelEdge{255, 255, 255, 26};
constexpr Color kTitleColor{255, 255, 255, 128};
constexpr int kPanelPadding = 12;
constexpr int kPanelRadius = 8;
constexpr int kValueSpacing = 16;
constexpr int kTitleGap = 8;
constexpr int kLabelGap = 4;
constexpr int kProgressWidth = 120;
constexpr int kProgressHeight = 6;
constexpr Font kTitleFont{Family::kDefault, Weight::kMedium, 11};
constexpr Color kControl{255, 255, 255, 36};
constexpr Color kDanger{0xff, 0x5a, 0x5f, 255};
constexpr Color kHover{255, 255, 255, 28};
constexpr Color kPress{0, 0, 0, 72};
constexpr Color kField{0, 0, 0, 96};
constexpr Color kSelected{0x3f, 0xd4, 0x7d, 72};
constexpr int kControlPadX = 12;
constexpr int kControlPadY = 6;
constexpr int kControlRadius = 6;
constexpr int kSwitchWidth = 36;
constexpr int kSwitchHeight = 20;
constexpr int kSwitchInset = 3;
constexpr int kKnob = 14;
constexpr int kSliderTrack = 6;
constexpr int kInputMinWidth = 160;
constexpr int kRowPad = 4;
constexpr int kArrowGap = 8;
constexpr int kFocusRing = 2;

// Up to two decimals, without trailing zeros.
std::string FormatNumber(double value) {
  char buffer[32];
  std::snprintf(buffer, sizeof buffer, "%.2f", value);
  std::string text = buffer;
  while (text.back() == '0') text.pop_back();
  if (text.back() == '.') text.pop_back();
  return text == "-0" ? "0" : text;
}

// Bytes in the first `characters` UTF-8 characters.
std::size_t PrefixBytes(const std::string& text, int characters) {
  std::size_t i = 0;
  for (int seen = 0; i < text.size(); ++i) {
    if ((static_cast<unsigned char>(text[i]) & 0xc0) != 0x80 && seen++ == characters) break;
  }
  return i;
}

// Coverage of a rounded box at a pixel centre, antialiased over one pixel.
float Cover(float px, float py, float x0, float y0, float x1, float y1, float r) {
  const float hx = (x1 - x0) / 2;
  const float hy = (y1 - y0) / 2;
  if (hx <= 0 || hy <= 0) return 0;
  r = std::min({r, hx, hy});
  const float qx = std::fabs(px - (x0 + hx)) - (hx - r);
  const float qy = std::fabs(py - (y0 + hy)) - (hy - r);
  const float d = std::hypot(std::max(qx, 0.0F), std::max(qy, 0.0F)) +
                  std::min(std::max(qx, qy), 0.0F) - r;
  return std::clamp(0.5F - d, 0.0F, 1.0F);
}

// Premultiplied floats while drawing; straight RGBA out, like the HUD's.
class Canvas {
 public:
  Canvas(int width, int height)
      : width_(width), height_(height),
        pixels_(static_cast<std::size_t>(width) * height * 4, 0.0F) {}

  void Blend(int x, int y, const Color& color, float coverage) {
    if (x < 0 || y < 0 || x >= width_ || y >= height_) return;
    const float alpha = color[3] / 255.0F * std::clamp(coverage, 0.0F, 1.0F);
    if (alpha <= 0) return;
    float* pixel = &pixels_[(static_cast<std::size_t>(y) * width_ + x) * 4];
    for (int i = 0; i < 3; ++i) pixel[i] = color[i] / 255.0F * alpha + pixel[i] * (1 - alpha);
    pixel[3] = alpha + pixel[3] * (1 - alpha);
  }

  template <typename Coverage>
  void Fill(float x0, float y0, float x1, float y1, const Color& color, Coverage cover) {
    const int left = std::max(0, static_cast<int>(std::floor(x0)));
    const int top = std::max(0, static_cast<int>(std::floor(y0)));
    const int right = std::min(width_, static_cast<int>(std::ceil(x1)));
    const int bottom = std::min(height_, static_cast<int>(std::ceil(y1)));
    for (int y = top; y < bottom; ++y) {
      for (int x = left; x < right; ++x) Blend(x, y, color, cover(x + 0.5F, y + 0.5F));
    }
  }

  void Box(float x0, float y0, float x1, float y1, float r, const Color& color) {
    Fill(x0, y0, x1, y1, color,
         [&](float px, float py) { return Cover(px, py, x0, y0, x1, y1, r); });
  }

  void Ring(float x0, float y0, float x1, float y1, float r, float b, const Color& color) {
    Fill(x0, y0, x1, y1, color, [&](float px, float py) {
      return Cover(px, py, x0, y0, x1, y1, r) -
             Cover(px, py, x0 + b, y0 + b, x1 - b, y1 - b, std::max(0.0F, r - b));
    });
  }

  void Mask(const AlphaMask& mask, int x, int y, const Color& color) {
    for (int row = 0; row < mask.height; ++row) {
      for (int col = 0; col < mask.width; ++col) {
        Blend(x + col, y + row, color,
              mask.alpha[static_cast<std::size_t>(row) * mask.width + col] / 255.0F);
      }
    }
  }

  // Nearest neighbour, so pixel art stays sharp.
  void Picture(const Image& image, int x, int y, int width, int height) {
    for (int row = 0; row < height; ++row) {
      const int sy = std::min(image.height - 1, row * image.height / height);
      for (int col = 0; col < width; ++col) {
        const int sx = std::min(image.width - 1, col * image.width / width);
        const std::size_t i = (static_cast<std::size_t>(sy) * image.width + sx) * 4;
        Blend(x + col, y + row,
              {image.rgba[i], image.rgba[i + 1], image.rgba[i + 2], image.rgba[i + 3]}, 1);
      }
    }
  }

  Image Finish(double opacity) const {
    Image out{width_, height_, std::vector<std::uint8_t>(pixels_.size(), 0)};
    for (std::size_t i = 0; i < pixels_.size(); i += 4) {
      const float alpha = pixels_[i + 3];
      if (alpha <= 0) continue;
      for (int c = 0; c < 3; ++c) {
        out.rgba[i + c] = static_cast<std::uint8_t>(
            std::lround(std::clamp(pixels_[i + c] / alpha, 0.0F, 1.0F) * 255));
      }
      out.rgba[i + 3] = static_cast<std::uint8_t>(std::lround(alpha * opacity * 255));
    }
    return out;
  }

 private:
  int width_;
  int height_;
  std::vector<float> pixels_;
};

struct Inherited {
  Color color = kInk;
  Color secondary = kSecondary;
  Font font;
  Align align = Align::kStart;
};

struct Size {
  int width = 0;
  int height = 0;
};

bool Stretches(Kind kind) {
  return kind != Kind::kText && kind != Kind::kGrid && kind != Kind::kImage &&
         kind != Kind::kButton;
}

int Offset(Align align, int room) {
  if (room <= 0) return 0;
  return align == Align::kCenter ? room / 2 : align == Align::kEnd ? room : 0;
}

// A value row's value stands out from its label. Regular is also the unset
// weight, so it can't be chosen here.
Font ValueFont(Font font) {
  if (font.weight == Weight::kRegular) font.weight = Weight::kMedium;
  return font;
}

class Painter {
 public:
  Painter(GlyphSource& glyphs, ImageSource* images, float scale,
          std::vector<std::string>* notes, const Interaction* interaction = nullptr,
          std::vector<Hit>* hits = nullptr)
      : glyphs_(glyphs), images_(images), scale_(scale), notes_(notes),
        interaction_(interaction), hits_(hits) {}

  int Px(double logical) const { return static_cast<int>(std::lround(logical * scale_)); }

  static Inherited Inherit(const Inherited& up, const Style& style) {
    Inherited out = up;
    out.color = style.color.value_or(up.color);
    out.secondary = style.secondary.value_or(up.secondary);
    out.font.family = style.family.value_or(up.font.family);
    out.font.weight = style.weight.value_or(up.font.weight);
    out.font.size = style.size.value_or(up.font.size);
    out.align = style.align.value_or(up.align);
    return out;
  }

  const AlphaMask& Text(const std::string& text, const Font& font) {
    auto [found, fresh] = masks_.try_emplace(&text);
    if (fresh && !text.empty() && !glyphs_.Render(text, font, scale_, &found->second)) {
      found->second = {};
    }
    return found->second;
  }

  // Text made while drawing, cached by content: a pointer key could be reused.
  const AlphaMask& Label(const std::string& text, const Font& font) {
    const std::string key = text + '\x1f' + std::to_string(static_cast<int>(font.family)) +
                            '/' + std::to_string(static_cast<int>(font.weight)) + '/' +
                            std::to_string(font.size);
    auto [found, fresh] = labels_.try_emplace(key);
    if (fresh && !text.empty() && !glyphs_.Render(text, font, scale_, &found->second)) {
      found->second = {};
    }
    return found->second;
  }

  static std::string ChoiceText(const Node& node) {
    for (const ChoiceOption& option : node.options) {
      if (option.value == node.text) return option.label;
    }
    return node.text;
  }

  int ChoiceBoxWidth(const Node& node, const Font& font) {
    int widest = 0;
    for (const ChoiceOption& option : node.options) {
      widest = std::max(widest, Label(option.label, font).width);
    }
    return widest + 2 * (Label("<", font).width + Px(kArrowGap) + Px(kControlPadX));
  }

  int LabelRoom(const Node& node, const Font& font) {
    const int label = Text(node.label, font).width;
    return label > 0 ? label + Px(kValueSpacing) : 0;
  }

  bool Hovered(const Node& node) const {
    return interaction_ != nullptr && interaction_->hovered == node.id;
  }
  bool Pressed(const Node& node) const {
    return interaction_ != nullptr && interaction_->pressed == node.id;
  }
  bool Focused(const Node& node) const {
    return interaction_ != nullptr && interaction_->focused == node.id;
  }

  void States(Canvas& canvas, const Node& node, int x0, int y0, int x1, int y1, float radius) {
    if (Hovered(node)) canvas.Box(x0, y0, x1, y1, radius, kHover);
    if (Pressed(node)) canvas.Box(x0, y0, x1, y1, radius, kPress);
    if (Focused(node)) canvas.Ring(x0, y0, x1, y1, radius, Px(kFocusRing), kAccent);
  }

  void Record(const Node& node, std::string item, Rect rect, Rect control) {
    if (hits_ != nullptr) hits_->push_back({node.id, std::move(item), node.kind, rect, control});
  }

  Size Measure(const Node& node, const Inherited& up) {
    const Inherited own = Inherit(up, node.style);
    const int line = glyphs_.LineHeight(own.font, scale_);
    switch (node.kind) {
      case Kind::kColumn:
      case Kind::kRow: {
        Size content;
        const int gap = Px(node.gap);
        for (std::size_t i = 0; i < node.children.size(); ++i) {
          const Size child = Measure(node.children[i], own);
          const int spacing = i == 0 ? 0 : gap;
          if (node.kind == Kind::kColumn) {
            content.width = std::max(content.width, child.width);
            content.height += spacing + child.height;
          } else {
            content.width += spacing + child.width;
            content.height = std::max(content.height, child.height);
          }
        }
        const int edge = 2 * (Px(node.style.padding.value_or(0)) + Px(node.style.border.value_or(0)));
        return {content.width + edge, content.height + edge};
      }
      case Kind::kText:
        return {Text(node.text, own.font).width, line};
      case Kind::kValue: {
        const int label = Text(node.label, own.font).width;
        const int value = Text(node.text, ValueFont(own.font)).width;
        return {label + value + (label > 0 && value > 0 ? Px(kValueSpacing) : 0), line};
      }
      case Kind::kProgress:
        return {Px(kProgressWidth), (node.text.empty() ? 0 : line + Px(kLabelGap)) +
                                        Px(node.style.height.value_or(kProgressHeight))};
      case Kind::kDivider:
        return {0, Px(node.style.height.value_or(1))};
      case Kind::kGrid: {
        const int cell = Px(node.grid_cell);
        return {node.grid_width * cell, node.grid_height * cell};
      }
      case Kind::kImage: {
        const Image& image = Picture(node);
        return {Px(image.width), Px(image.height)};
      }
      case Kind::kButton:
        return {Text(node.label, own.font).width + 2 * Px(kControlPadX),
                line + 2 * Px(kControlPadY)};
      case Kind::kToggle:
        return {LabelRoom(node, own.font) + Px(kSwitchWidth), std::max(line, Px(kSwitchHeight))};
      case Kind::kSlider: {
        const int value = Label(FormatNumber(node.number), own.font).width;
        return {std::max(Px(kProgressWidth), LabelRoom(node, own.font) + value),
                line + Px(kLabelGap) + Px(kKnob)};
      }
      case Kind::kChoice:
        return {LabelRoom(node, own.font) + ChoiceBoxWidth(node, own.font),
                line + 2 * Px(kControlPadY)};
      case Kind::kInput: {
        const int label = Text(node.label, own.font).width;
        const int field =
            std::max(Px(kInputMinWidth), Text(node.text, own.font).width + 2 * Px(kControlPadX));
        return {std::max(label, field),
                (label > 0 ? line + Px(kLabelGap) : 0) + line + 2 * Px(kControlPadY)};
      }
      case Kind::kList: {
        int widest = 0;
        for (const ListItem& item : node.items) {
          const int detail = Label(item.detail, own.font).width;
          widest = std::max(widest, Label(item.text, own.font).width +
                                        (detail > 0 ? Px(kValueSpacing) + detail : 0));
        }
        return {widest + 2 * Px(kControlPadX),
                static_cast<int>(node.items.size()) * (line + 2 * Px(kRowPad))};
      }
    }
    return {};
  }

  void Draw(const Node& node, const Inherited& up, Canvas& canvas, int x, int y, int width,
            int height) {
    const Inherited own = Inherit(up, node.style);
    const int line = glyphs_.LineHeight(own.font, scale_);
    switch (node.kind) {
      case Kind::kColumn:
      case Kind::kRow: {
        const int border = Px(node.style.border.value_or(0));
        const float radius = Px(node.style.radius.value_or(0));
        if (node.style.background) {
          canvas.Box(x, y, x + width, y + height, radius, *node.style.background);
        }
        if (border > 0) {
          canvas.Ring(x, y, x + width, y + height, radius, border,
                      node.style.border_color.value_or(kTrack));
        }
        const int inset = Px(node.style.padding.value_or(0)) + border;
        const int inner_width = width - 2 * inset;
        const int inner_height = height - 2 * inset;
        const int gap = Px(node.gap);
        std::vector<Size> sizes;
        int total = 0;
        for (const Node& child : node.children) {
          sizes.push_back(Measure(child, own));
          total += sizes.back().width;
        }
        total += gap * static_cast<int>(std::max<std::size_t>(1, node.children.size()) - 1);
        int cursor = node.kind == Kind::kColumn ? y + inset
                                                : x + inset + Offset(own.align, inner_width - total);
        for (std::size_t i = 0; i < node.children.size(); ++i) {
          const Node& child = node.children[i];
          const Size size = sizes[i];
          if (node.kind == Kind::kColumn) {
            const bool stretch = Stretches(child.kind);
            const int child_width = stretch ? inner_width : size.width;
            const Align align = Inherit(own, child.style).align;
            Draw(child, own, canvas,
                 x + inset + (stretch ? 0 : Offset(align, inner_width - size.width)), cursor,
                 child_width, size.height);
            cursor += size.height + gap;
          } else {
            Draw(child, own, canvas, cursor, y + inset + Offset(Align::kCenter, inner_height - size.height),
                 size.width, size.height);
            cursor += size.width + gap;
          }
        }
        return;
      }
      case Kind::kText: {
        const AlphaMask& mask = Text(node.text, own.font);
        canvas.Mask(mask, x + Offset(own.align, width - mask.width),
                    y + Offset(Align::kCenter, height - mask.height), own.color);
        return;
      }
      case Kind::kValue: {
        const AlphaMask& label = Text(node.label, own.font);
        const AlphaMask& value = Text(node.text, ValueFont(own.font));
        canvas.Mask(label, x, y + Offset(Align::kCenter, height - label.height), own.secondary);
        canvas.Mask(value, x + width - value.width,
                    y + Offset(Align::kCenter, height - value.height), own.color);
        return;
      }
      case Kind::kProgress: {
        int bar_y = y;
        if (!node.text.empty()) {
          canvas.Mask(Text(node.text, own.font), x, y, own.color);
          bar_y += line + Px(kLabelGap);
        }
        const int bar = Px(node.style.height.value_or(kProgressHeight));
        const float radius = node.style.radius ? Px(*node.style.radius) : bar / 2.0F;
        canvas.Box(x, bar_y, x + width, bar_y + bar, radius, node.style.track.value_or(kTrack));
        const float filled = static_cast<float>(width * node.progress);
        if (filled > 0) {
          canvas.Box(x, bar_y, x + filled, bar_y + bar, radius,
                     node.style.color.value_or(kAccent));
        }
        return;
      }
      case Kind::kDivider:
        canvas.Box(x, y, x + width, y + height, 0, node.style.color.value_or(kTrack));
        return;
      case Kind::kGrid: {
        const int cell = Px(node.grid_cell);
        for (int row = 0; row < node.grid_height; ++row) {
          for (int col = 0; col < node.grid_width; ++col) {
            const auto color =
                node.palette.find(node.cells[static_cast<std::size_t>(row) * node.grid_width + col]);
            if (color == node.palette.end()) continue;
            canvas.Box(x + col * cell, y + row * cell, x + (col + 1) * cell,
                       y + (row + 1) * cell, 0, color->second);
          }
        }
        return;
      }
      case Kind::kImage: {
        const Image& image = Picture(node);
        if (image.width > 0) canvas.Picture(image, x, y, width, height);
        return;
      }
      case Kind::kButton: {
        const float radius = Px(node.style.radius.value_or(kControlRadius));
        const Color fill = node.style.background.value_or(
            node.variant == Variant::kPrimary  ? kAccent
            : node.variant == Variant::kDanger ? kDanger
                                               : kControl);
        canvas.Box(x, y, x + width, y + height, radius, fill);
        const AlphaMask& label = Text(node.label, own.font);
        canvas.Mask(label, x + Offset(Align::kCenter, width - label.width),
                    y + Offset(Align::kCenter, height - label.height), own.color);
        States(canvas, node, x, y, x + width, y + height, radius);
        Record(node, "", {x, y, width, height}, {x, y, width, height});
        return;
      }
      case Kind::kToggle: {
        const AlphaMask& label = Text(node.label, own.font);
        canvas.Mask(label, x, y + Offset(Align::kCenter, height - label.height), own.color);
        const int sw = Px(kSwitchWidth);
        const int sh = Px(kSwitchHeight);
        const int sx = x + width - sw;
        const int sy = y + Offset(Align::kCenter, height - sh);
        canvas.Box(sx, sy, sx + sw, sy + sh, sh / 2.0F,
                   node.on ? node.style.color.value_or(kAccent)
                           : node.style.track.value_or(kTrack));
        const int inset = Px(kSwitchInset);
        const int knob = sh - 2 * inset;
        const int kx = node.on ? sx + sw - inset - knob : sx + inset;
        canvas.Box(kx, sy + inset, kx + knob, sy + inset + knob, knob / 2.0F, kInk);
        States(canvas, node, sx, sy, sx + sw, sy + sh, sh / 2.0F);
        Record(node, "", {x, y, width, height}, {sx, sy, sw, sh});
        return;
      }
      case Kind::kSlider: {
        const AlphaMask& label = Text(node.label, own.font);
        const AlphaMask& value = Label(FormatNumber(node.number), own.font);
        canvas.Mask(label, x, y, own.secondary);
        canvas.Mask(value, x + width - value.width, y, own.color);
        const int knob = Px(kKnob);
        const int top = y + line + Px(kLabelGap);
        const int left = x + knob / 2;
        const int right = x + width - knob / 2;
        const int bar = Px(kSliderTrack);
        const int bar_y = top + (knob - bar) / 2;
        canvas.Box(left, bar_y, right, bar_y + bar, bar / 2.0F,
                   node.style.track.value_or(kTrack));
        const double share = (node.number - node.minimum) / (node.maximum - node.minimum);
        const float at = left + static_cast<float>(share) * (right - left);
        if (at > left) {
          canvas.Box(left, bar_y, at, bar_y + bar, bar / 2.0F, node.style.color.value_or(kAccent));
        }
        canvas.Box(at - knob / 2.0F, top, at + knob / 2.0F, top + knob, knob / 2.0F, kInk);
        // A halo around the knob: a ring inside it would vanish on its white.
        const int halo = knob / 2 + Px(3);
        States(canvas, node, static_cast<int>(at) - halo, top + knob / 2 - halo,
               static_cast<int>(at) + halo, top + knob / 2 + halo, halo);
        Record(node, "", {x, y, width, height}, {left, top, right - left, knob});
        return;
      }
      case Kind::kChoice: {
        const AlphaMask& label = Text(node.label, own.font);
        canvas.Mask(label, x, y + Offset(Align::kCenter, height - label.height), own.color);
        const int box_width = std::min(width, ChoiceBoxWidth(node, own.font));
        const int bx = x + width - box_width;
        const float radius = Px(node.style.radius.value_or(kControlRadius));
        canvas.Box(bx, y, bx + box_width, y + height, radius,
                   node.style.background.value_or(kControl));
        const AlphaMask& back = Label("<", own.font);
        const AlphaMask& next = Label(">", own.font);
        const AlphaMask& shown = Label(ChoiceText(node), own.font);
        const int text_y = y + Offset(Align::kCenter, height - shown.height);
        canvas.Mask(back, bx + Px(kControlPadX), text_y, own.secondary);
        canvas.Mask(next, bx + box_width - Px(kControlPadX) - next.width, text_y, own.secondary);
        canvas.Mask(shown, bx + Offset(Align::kCenter, box_width - shown.width), text_y,
                    own.color);
        States(canvas, node, bx, y, bx + box_width, y + height, radius);
        Record(node, "", {x, y, width, height}, {bx, y, box_width, height});
        return;
      }
      case Kind::kInput: {
        const AlphaMask& label = Text(node.label, own.font);
        int box_y = y;
        if (label.width > 0) {
          canvas.Mask(label, x, y, own.secondary);
          box_y += line + Px(kLabelGap);
        }
        const int box_height = y + height - box_y;
        const float radius = Px(node.style.radius.value_or(kControlRadius));
        canvas.Box(x, box_y, x + width, box_y + box_height, radius,
                   node.style.background.value_or(kField));
        if (!Focused(node)) {
          canvas.Ring(x, box_y, x + width, box_y + box_height, radius, std::max(1, Px(1)),
                      node.style.border_color.value_or(kTrack));
        }
        const AlphaMask& text = Text(node.text, own.font);
        const int text_x = x + Px(kControlPadX);
        const int text_y = box_y + Offset(Align::kCenter, box_height - line);
        canvas.Mask(text, text_x, text_y, own.color);
        if (Focused(node) && interaction_->caret >= 0) {
          AlphaMask before;
          const std::string prefix =
              node.text.substr(0, PrefixBytes(node.text, interaction_->caret));
          if (!prefix.empty()) glyphs_.Render(prefix, own.font, scale_, &before);
          const int cx = text_x + before.width;
          canvas.Box(cx, text_y, cx + std::max(1, Px(1)), text_y + line, 0, own.color);
        }
        States(canvas, node, x, box_y, x + width, box_y + box_height, radius);
        Record(node, "", {x, y, width, height}, {x, box_y, width, box_height});
        return;
      }
      case Kind::kList: {
        const int row = line + 2 * Px(kRowPad);
        for (std::size_t i = 0; i < node.items.size(); ++i) {
          const ListItem& item = node.items[i];
          const int ry = y + static_cast<int>(i) * row;
          const float radius = Px(4);
          if (node.selectable && node.text == item.id) {
            canvas.Box(x, ry, x + width, ry + row, radius, node.style.background.value_or(kSelected));
          }
          if (interaction_ != nullptr && interaction_->hovered == node.id &&
              interaction_->hovered_item == item.id) {
            canvas.Box(x, ry, x + width, ry + row, radius, kHover);
          }
          const AlphaMask& text = Label(item.text, own.font);
          const AlphaMask& detail = Label(item.detail, own.font);
          canvas.Mask(text, x + Px(kControlPadX), ry + Px(kRowPad), own.color);
          canvas.Mask(detail, x + width - Px(kControlPadX) - detail.width, ry + Px(kRowPad),
                      own.secondary);
          Record(node, item.id, {x, ry, width, row}, {x, ry, width, row});
        }
        if (Focused(node)) {
          canvas.Ring(x, y, x + width, y + height, Px(4), Px(kFocusRing), kAccent);
        }
        return;
      }
    }
  }

 private:
  const Image& Picture(const Node& node) {
    auto [found, fresh] = pictures_.try_emplace(&node);
    if (fresh) {
      std::string error;
      if (images_ == nullptr || !images_->Load(node.file, &found->second, &error) ||
          found->second.width <= 0 || found->second.height <= 0 ||
          found->second.width > kMaxImageSide || found->second.height > kMaxImageSide ||
          found->second.rgba.size() !=
              static_cast<std::size_t>(found->second.width) * found->second.height * 4) {
        notes_->push_back("image " + node.file + " is not shown: " +
                          (error.empty() ? "it must be a PNG of at most 256x256" : error));
        found->second = {};
      }
    }
    return found->second;
  }

  GlyphSource& glyphs_;
  ImageSource* images_;
  float scale_;
  std::vector<std::string>* notes_;
  const Interaction* interaction_;
  std::vector<Hit>* hits_;
  std::unordered_map<const void*, AlphaMask> masks_;
  std::map<std::string, AlphaMask> labels_;
  std::unordered_map<const Node*, Image> pictures_;
};

}

Rendered RenderHudPanel(const HudPanel& panel, std::string_view title, float scale,
                        GlyphSource& glyphs, ImageSource* images,
                        const Interaction* interaction) {
  Rendered out;
  Painter painter(glyphs, images, scale, &out.notes, interaction, &out.hits);
  const Inherited top = Painter::Inherit(Inherited{}, panel.style);
  const Size body = painter.Measure(panel.root, top);

  AlphaMask title_mask;
  int title_block = 0;
  if (panel.title_bar) {
    if (!title.empty()) glyphs.Render(title, kTitleFont, scale, &title_mask);
    title_block = glyphs.LineHeight(kTitleFont, scale) + painter.Px(kTitleGap);
  }
  const int border = painter.Px(panel.style.border.value_or(0));
  const int inset = painter.Px(panel.style.padding.value_or(kPanelPadding)) + border;
  const int inner_width = std::max(body.width, title_mask.width);
  const int natural_width = inner_width + 2 * inset;
  const int natural_height = body.height + title_block + 2 * inset;
  const int width = std::min(
      natural_width, painter.Px(panel.interactive ? kInteractiveMaxWidth : kHudMaxWidth));
  const int height = std::min(
      natural_height, painter.Px(panel.interactive ? kInteractiveMaxHeight : kHudMaxHeight));
  out.clipped = width < natural_width || height < natural_height;
  if (width <= 0 || height <= 0) return out;

  Canvas canvas(width, height);
  const float radius = painter.Px(panel.style.radius.value_or(kPanelRadius));
  canvas.Box(0, 0, width, height, radius, panel.style.background.value_or(kPanelBackground));
  if (border > 0) {
    canvas.Ring(0, 0, width, height, radius, border,
                panel.style.border_color.value_or(kTrack));
  } else if (!panel.style.border && !panel.style.background) {
    canvas.Ring(0, 0, width, height, radius, std::max(1, painter.Px(1)), kPanelEdge);
  }
  if (panel.title_bar) {
    canvas.Mask(title_mask, inset, inset, panel.style.secondary ? top.secondary : kTitleColor);
  }
  painter.Draw(panel.root, top, canvas, inset, inset + title_block, inner_width, body.height);
  out.image = canvas.Finish(panel.opacity);
  return out;
}

Rect Place(const Placement& placement, int width, int height, int screen_width,
           int screen_height, float scale) {
  const int margin = static_cast<int>(std::lround(12 * scale));
  const auto along = [&](int room, int position) {
    return position == 0 ? margin : position == 1 ? room / 2 : room - margin;
  };
  int column = 0;
  int row = 0;
  switch (placement.anchor) {
    case Anchor::kTopLeft: column = 0; row = 0; break;
    case Anchor::kTop: column = 1; row = 0; break;
    case Anchor::kTopRight: column = 2; row = 0; break;
    case Anchor::kLeft: column = 0; row = 1; break;
    case Anchor::kCenter: column = 1; row = 1; break;
    case Anchor::kRight: column = 2; row = 1; break;
    case Anchor::kBottomLeft: column = 0; row = 2; break;
    case Anchor::kBottom: column = 1; row = 2; break;
    case Anchor::kBottomRight: column = 2; row = 2; break;
  }
  const auto offset = [&](int pixels, const std::optional<float>& percent, int screen) {
    return static_cast<int>(std::lround(percent ? *percent / 100.0F * screen : pixels * scale));
  };
  int x = along(screen_width - width, column) +
          offset(placement.x, placement.x_percent, screen_width);
  int y = along(screen_height - height, row) +
          offset(placement.y, placement.y_percent, screen_height);
  x = std::clamp(x, 0, std::max(0, screen_width - width));
  y = std::clamp(y, 0, std::max(0, screen_height - height));
  return {x, y, width, height};
}

}
