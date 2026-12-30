#include "overlay/panels.h"

#include <algorithm>
#include <cmath>

#include "overlay/fade.h"

namespace nightcap::overlay {
namespace {

constexpr Color kInk{0xff, 0xff, 0xff, 1.0F};
constexpr Color kSoftInk{0xff, 0xff, 0xff, 0.72F};
constexpr Color kFaint{0xff, 0xff, 0xff, 0.2F};
constexpr Color kWell{0xff, 0xff, 0xff, 0.07F};
constexpr Color kTouch{0xff, 0xff, 0xff, 0.1F};
constexpr Color kButton{0x00, 0x00, 0x00, 0.94F};
constexpr Color kButtonHot{0x24, 0x24, 0x28, 1.0F};
constexpr Color kPanel{0x12, 0x12, 0x15, 1.0F};

constexpr float kText = 13.0F;
constexpr float kSmallText = 12.0F;
constexpr float kKeyText = 12.5F;

constexpr float kResetHeight = 34.0F;
constexpr float kClose = 50.0F;
constexpr float kCross = 9.0F;
constexpr float kCrossStroke = 2.75F;
constexpr float kButtonPadding = 14.0F;
constexpr float kButtonGap = 12.0F;
constexpr float kHintGap = 18.0F;
constexpr float kHintLine = 19.0F;
constexpr float kKeyGap = 6.0F;
constexpr float kKeyHeight = 21.0F;
constexpr float kKeyPadding = 9.0F;

constexpr float kCardWidth = 236.0F;
constexpr float kCardHeight = 98.0F;
constexpr float kCardRadius = 12.0F;
constexpr float kCardPadding = 14.0F;
constexpr float kTitleMiddle = 21.0F;
constexpr float kSizeMiddle = 50.0F;
constexpr float kOpacityMiddle = 76.0F;
constexpr float kRowHeight = 24.0F;
constexpr float kTrackLeft = 74.0F;
constexpr float kTrackLength = 104.0F;
constexpr float kTrackThickness = 4.0F;
constexpr float kKnob = 6.0F;
constexpr float kKnobHot = 7.5F;
constexpr float kKnobHalo = 12.0F;
constexpr float kSwitchWidth = 30.0F;
constexpr float kSwitchHeight = 17.0F;
constexpr float kSwitchKnob = 6.0F;
constexpr float kSwitchReach = 4.0F;
constexpr float kChoiceRow = 30.0F;
constexpr float kOptionWidth = 76.0F;
constexpr float kOptionHeight = 24.0F;
constexpr float kOptionRadius = 7.0F;

constexpr float kGrip = 4.0F;
constexpr float kGripHot = 6.0F;

Rect Around(float left, float top, float width, float height) {
  return Rect{static_cast<std::int32_t>(std::lround(left)),
              static_cast<std::int32_t>(std::lround(top)),
              static_cast<std::uint32_t>(std::lround(width)),
              static_cast<std::uint32_t>(std::lround(height))};
}

std::uint32_t Whole(float pixels) {
  return static_cast<std::uint32_t>(std::max(1.0F, std::ceil(pixels)));
}

void Cross(Canvas& canvas, Point middle, float arm, float scale) {
  const float stroke = kCrossStroke * scale;
  canvas.Line({middle.x - arm, middle.y - arm},
              {middle.x + arm, middle.y + arm}, stroke, kInk);
  canvas.Line({middle.x - arm, middle.y + arm},
              {middle.x + arm, middle.y - arm}, stroke, kInk);
}

std::string Percent(float value) {
  return std::to_string(std::lround(value * 100.0F)) + "%";
}

}  // namespace

float SizeAt(float along) {
  return Mix(kSmallestSize, kLargestSize, std::clamp(along, 0.0F, 1.0F));
}

float AlongSize(float size) {
  return (size - kSmallestSize) / (kLargestSize - kSmallestSize);
}

Toolbar Panels::PaintToolbar(const ToolbarLook& look) {
  const float scale = look.scale, edge = std::max(1.0F, scale);
  const std::optional<TextMask> hint =
      text_(look.pulling      ? "Hold Shift to resize"
            : look.nothing_on ? "Click an overlay to turn it on"
                              : "Drag to move, scroll to resize",
            kText * scale);
  const std::optional<TextMask> more =
      text_(look.pulling      ? "from the center"
            : look.nothing_on ? "Then drag it anywhere"
                              : "Hold Shift for a grid",
            kText * scale);
  const std::optional<TextMask> reset = text_("Reset", kText * scale),
                                key = text_(look.key, kKeyText * scale);
  if (!hint || !more || !reset || !key) return {};

  const float round = std::round(kClose * scale),
              key_high = std::round(kKeyHeight * scale);
  const float key_wide =
      look.key.empty() ? 0.0F
                       : std::max(key_high, static_cast<float>(key->width) +
                                                2.0F * kKeyPadding * scale);
  const float reset_wide = std::round(static_cast<float>(reset->width) +
                                      2.0F * kButtonPadding * scale);
  const float reset_high = std::round(kResetHeight * scale),
              reset_top = std::round((round - reset_high) / 2.0F);
  const float hint_wide =
      static_cast<float>(std::max(hint->width, more->width));
  const float reset_left = hint_wide + std::round(kHintGap * scale);
  const float cross_left =
      reset_left + reset_wide + std::round(kButtonGap * scale);
  // The key's name may be wider than the X, and then reaches in under Reset.
  const float middle = cross_left + round / 2.0F,
              column_wide = std::ceil(std::max(round, key_wide));
  const float column = middle - column_wide / 2.0F;
  const float high =
      round +
      (look.key.empty() ? 0.0F : std::round(kKeyGap * scale) + key_high);
  Canvas canvas(Whole(column + column_wide), Whole(high));

  const auto pill = [&](Point from, Point to) {
    const float radius = (to.y - from.y) / 2.0F;
    canvas.Round(from, to, radius, kButton);
    canvas.Outline(from, to, radius, edge, kFaint);
  };
  const float line = kHintLine * scale / 2.0F;
  canvas.Text(*hint, hint_wide - static_cast<float>(hint->width),
              round / 2.0F - line, kSoftInk);
  canvas.Text(*more, hint_wide - static_cast<float>(more->width),
              round / 2.0F + line, kSoftInk);

  Toolbar bar;
  pill({reset_left, reset_top},
       {reset_left + reset_wide, reset_top + reset_high});
  canvas.Text(*reset, reset_left + kButtonPadding * scale, round / 2.0F, kInk);
  bar.reset = Around(reset_left, reset_top, reset_wide, reset_high);
  pill({middle - round / 2.0F, 0.0F}, {middle + round / 2.0F, round});
  bar.cross = {middle, round / 2.0F};
  Cross(canvas, bar.cross, kCross * scale, scale);
  if (!look.key.empty()) {
    pill({middle - key_wide / 2.0F, high - key_high},
         {middle + key_wide / 2.0F, high});
    canvas.Text(*key, middle - static_cast<float>(key->width) / 2.0F,
                high - key_high / 2.0F, kInk);
  }
  bar.close = Around(column, 0.0F, column_wide, high);
  bar.bitmap = canvas.Take(++ids_);
  return bar;
}

Card Panels::PaintCard(const CardLook& look) {
  const float scale = look.scale;
  const std::optional<TextMask> name = text_(look.name, kText * scale),
                                size = text_("Size", kSmallText * scale),
                                opacity = text_("Opacity", kSmallText * scale),
                                size_now = text_(Percent(look.style.size),
                                                 kSmallText * scale),
                                opacity_now = text_(Percent(look.style.opacity),
                                                    kSmallText * scale);
  if (!name || !size || !opacity || !size_now || !opacity_now) return {};
  std::size_t most = 0;
  for (const Choice& choice : look.choices)
    most = std::max(most, choice.options.size());
  const float width = std::max(
      kCardWidth,
      kTrackLeft + static_cast<float>(most) * kOptionWidth + kCardPadding);
  const float height =
      kCardHeight + static_cast<float>(look.choices.size()) * kChoiceRow;
  const float wide = std::round(width * scale),
              high = std::round(height * scale);
  const float left = kCardPadding * scale, right = wide - left;
  Canvas canvas(Whole(wide), Whole(high));
  canvas.Round({0.0F, 0.0F}, {wide, high}, kCardRadius * scale, kPanel);
  canvas.Outline({0.0F, 0.0F}, {wide, high}, kCardRadius * scale,
                 std::max(1.0F, scale), kFaint);

  Card card;
  card.track = kTrackLeft * scale;
  card.track_length = (kTrackLength + width - kCardWidth) * scale;
  canvas.Text(*name, left, kTitleMiddle * scale, kInk);

  const auto flip = [&](float middle, bool on) {
    const float round = kSwitchHeight * scale / 2.0F,
                reach = kSwitchReach * scale;
    const Point from{right - kSwitchWidth * scale, middle - round},
        to{right, middle + round};
    canvas.Round(from, to, round, on ? kInk : kFaint);
    canvas.Disc({on ? to.x - round : from.x + round, middle},
                kSwitchKnob * scale, on ? kPanel : kInk);
    return Around(from.x - reach, from.y - reach, to.x - from.x + 2.0F * reach,
                  to.y - from.y + 2.0F * reach);
  };
  // Always on: an item that is off has no card.
  card.toggle = flip(kTitleMiddle * scale, true);

  const auto slider = [&](const TextMask& label, const TextMask& now, float at,
                          float along, Point& handle) {
    const float middle = at * scale, half = kTrackThickness * scale / 2.0F;
    const float knob =
        card.track + card.track_length * std::clamp(along, 0.0F, 1.0F);
    canvas.Text(label, left, middle, kSoftInk);
    canvas.Text(now, right - static_cast<float>(now.width), middle, kInk);
    canvas.Round({card.track, middle - half},
                 {card.track + card.track_length, middle + half}, half, kFaint);
    canvas.Round({card.track, middle - half},
                 {std::max(knob, card.track + 2.0F * half), middle + half},
                 half, kSoftInk);
    handle = {knob, middle};
    canvas.Disc(handle, kKnob * scale, kInk);
    const float beyond = kKnobHot * scale;
    return Around(card.track - beyond, middle - kRowHeight * scale / 2.0F,
                  card.track_length + 2.0F * beyond, kRowHeight * scale);
  };
  card.size = slider(*size, *size_now, kSizeMiddle, AlongSize(look.style.size),
                     card.size_knob);
  card.opacity = slider(*opacity, *opacity_now, kOpacityMiddle,
                        look.style.opacity, card.opacity_knob);

  for (std::size_t row = 0; row < look.choices.size(); ++row) {
    const Choice& choice = look.choices[row];
    const float middle =
        (kOpacityMiddle + static_cast<float>(row + 1) * kChoiceRow) * scale;
    const float top = middle - kOptionHeight * scale / 2.0F,
                bottom = middle + kOptionHeight * scale / 2.0F;
    const float radius = kOptionRadius * scale, each = kOptionWidth * scale;
    if (const auto label =
            text_(std::string(choice.label), kSmallText * scale)) {
      canvas.Text(*label, left, middle, kSoftInk);
    }
    if (choice.options.empty()) {
      const bool on = choice.chosen != 0;
      card.options.push_back({flip(middle, on), row, on ? 0U : 1U, true});
      continue;
    }
    canvas.Round(
        {card.track, top},
        {card.track + static_cast<float>(choice.options.size()) * each, bottom},
        radius, kWell);
    for (std::size_t i = 0; i < choice.options.size(); ++i) {
      const float at = card.track + static_cast<float>(i) * each;
      const bool chosen = i == choice.chosen;
      if (chosen) canvas.Round({at, top}, {at + each, bottom}, radius, kFaint);
      if (const auto option =
              text_(std::string(choice.options[i]), kSmallText * scale)) {
        canvas.Text(*option,
                    at + (each - static_cast<float>(option->width)) / 2.0F,
                    middle, chosen ? kInk : kSoftInk);
      }
      card.options.push_back({Around(at, top, each, bottom - top), row, i});
    }
  }
  card.bitmap = canvas.Take(++ids_);
  return card;
}

std::shared_ptr<const graphics::OverlayBitmap> Panels::PaintGrip(float scale) {
  return PaintDot(kGrip, scale);
}

std::shared_ptr<const graphics::OverlayBitmap> Panels::PaintGlow(Button button,
                                                                 float scale) {
  const float edge = std::max(1.0F, scale);
  if (button == Button::kGrip) return PaintDot(kGripHot, scale);
  if (button == Button::kReset) {
    const std::optional<TextMask> reset = text_("Reset", kText * scale);
    if (!reset) return nullptr;
    const Point size{std::round(static_cast<float>(reset->width) +
                                2.0F * kButtonPadding * scale),
                     std::round(kResetHeight * scale)};
    Canvas canvas(Whole(size.x), Whole(size.y));
    canvas.Round({0.0F, 0.0F}, size, size.y / 2.0F, kButtonHot);
    canvas.Outline({0.0F, 0.0F}, size, size.y / 2.0F, edge, kFaint);
    canvas.Text(*reset, kButtonPadding * scale, size.y / 2.0F, kInk);
    return canvas.Take(++ids_);
  }
  if (button == Button::kClose) {
    const float wide = std::round(kClose * scale), half = wide / 2.0F;
    Canvas canvas(Whole(wide), Whole(wide));
    canvas.Round({0.0F, 0.0F}, {wide, wide}, half, kButtonHot);
    canvas.Outline({0.0F, 0.0F}, {wide, wide}, half, edge, kFaint);
    Cross(canvas, {half, half}, kCross * scale, scale);
    return canvas.Take(++ids_);
  }
  if (button == Button::kSwitch) {
    const Point size{(kSwitchWidth + 2.0F * kSwitchReach) * scale,
                     (kSwitchHeight + 2.0F * kSwitchReach) * scale};
    Canvas canvas(Whole(size.x), Whole(size.y));
    canvas.Outline({0.0F, 0.0F}, size, size.y / 2.0F, 2.0F * edge, kFaint);
    return canvas.Take(++ids_);
  }
  if (button >= Button::kFirstOption) {
    const Point size{kOptionWidth * scale, kOptionHeight * scale};
    Canvas canvas(Whole(size.x), Whole(size.y));
    canvas.Round({0.0F, 0.0F}, size, kOptionRadius * scale, kTouch);
    return canvas.Take(++ids_);
  }
  const std::uint32_t whole = 2 * Whole(kKnobHalo * scale);
  const Point center{static_cast<float>(whole) / 2.0F,
                     static_cast<float>(whole) / 2.0F};
  Canvas canvas(whole, whole);
  canvas.Disc(center, kKnobHalo * scale, kFaint);
  canvas.Disc(center, kKnobHot * scale, kInk);
  return canvas.Take(++ids_);
}

std::shared_ptr<const graphics::OverlayBitmap> Panels::PaintDot(float size,
                                                                float scale) {
  const float radius = size * scale, rim = std::max(1.0F, 1.5F * scale);
  const std::uint32_t whole = 2 * Whole(radius + rim);
  const Point center{static_cast<float>(whole) / 2.0F,
                     static_cast<float>(whole) / 2.0F};
  Canvas canvas(whole, whole);
  canvas.Disc(center, radius + rim, kButton);
  canvas.Disc(center, radius, kInk);
  return canvas.Take(++ids_);
}

}  // namespace nightcap::overlay
