#include <algorithm>
#include <cmath>
#include <unordered_map>

#include "plugins/panel.h"

namespace nightcap::plugins::panel {
namespace {

// The theme a plugin starts from; it matches Nightcap's own HUD.
constexpr Color kInk{255, 255, 255, 255};
constexpr Color kSecondary{255, 255, 255, 184};
constexpr Color kAccent{0x3f, 0xd4, 0x7d, 255};
constexpr Color kTrack{255, 255, 255, 64};
constexpr Color kPanelBackground{0x12, 0x12, 0x15, 191};
constexpr int kPanelPadding = 10;
constexpr int kPanelRadius = 8;
constexpr int kValueSpacing = 12;
constexpr int kTitleGap = 6;
constexpr int kLabelGap = 4;
constexpr int kProgressWidth = 120;
constexpr int kProgressHeight = 6;
constexpr Font kTitleFont{Family::kDefault, Weight::kBold, 11};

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
  return kind == Kind::kColumn || kind == Kind::kRow || kind == Kind::kValue ||
         kind == Kind::kProgress || kind == Kind::kDivider;
}

int Offset(Align align, int room) {
  if (room <= 0) return 0;
  return align == Align::kCenter ? room / 2 : align == Align::kEnd ? room : 0;
}

class Painter {
 public:
  Painter(GlyphSource& glyphs, ImageSource* images, float scale,
          std::vector<std::string>* notes)
      : glyphs_(glyphs), images_(images), scale_(scale), notes_(notes) {}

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
        const int value = Text(node.text, own.font).width;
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
        const AlphaMask& value = Text(node.text, own.font);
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
  std::unordered_map<const void*, AlphaMask> masks_;
  std::unordered_map<const Node*, Image> pictures_;
};

}

Rendered RenderHudPanel(const HudPanel& panel, std::string_view title, float scale,
                        GlyphSource& glyphs, ImageSource* images) {
  Rendered out;
  Painter painter(glyphs, images, scale, &out.notes);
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
  const int width = std::min(natural_width, painter.Px(kHudMaxWidth));
  const int height = std::min(natural_height, painter.Px(kHudMaxHeight));
  out.clipped = width < natural_width || height < natural_height;
  if (width <= 0 || height <= 0) return out;

  Canvas canvas(width, height);
  const float radius = painter.Px(panel.style.radius.value_or(kPanelRadius));
  canvas.Box(0, 0, width, height, radius, panel.style.background.value_or(kPanelBackground));
  if (border > 0) {
    canvas.Ring(0, 0, width, height, radius, border,
                panel.style.border_color.value_or(kTrack));
  }
  if (panel.title_bar) canvas.Mask(title_mask, inset, inset, top.secondary);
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
