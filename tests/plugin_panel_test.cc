#include "plugins/panel.h"

#include <gtest/gtest.h>

#include <string>

namespace nightcap::plugins::panel {
namespace {

using nlohmann::json;

// Each character is a solid 6x10 block at scale 1; every line is 10 tall.
// Bold doubles the width, so weight is visible in the pixels.
class BlockGlyphs : public GlyphSource {
 public:
  int LineHeight(const Font& font, float scale) override {
    return static_cast<int>(font.size * 10 / 14 * scale);
  }
  bool Render(std::string_view text, const Font& font, float scale,
              AlphaMask* out) override {
    last_font = font;
    const int per = (font.weight == Weight::kBold ? 12 : 6) * font.size / 14;
    out->width = static_cast<int>(text.size() * per * scale);
    out->height = LineHeight(font, scale);
    out->alpha.assign(static_cast<std::size_t>(out->width) * out->height, 255);
    return true;
  }
  Font last_font;
};

class SquareImages : public ImageSource {
 public:
  bool Load(std::string_view file, Image* out, std::string* error) override {
    if (file != "icon.png") {
      *error = "no file";
      return false;
    }
    out->width = 4;
    out->height = 4;
    out->rgba.assign(4 * 4 * 4, 0);
    for (std::size_t i = 0; i < out->rgba.size(); i += 4) {
      out->rgba[i] = 255;
      out->rgba[i + 3] = 255;
    }
    return true;
  }
};

Color At(const Image& image, int x, int y) {
  const std::size_t i = (static_cast<std::size_t>(y) * image.width + x) * 4;
  return {image.rgba[i], image.rgba[i + 1], image.rgba[i + 2], image.rgba[i + 3]};
}

HudPanel Parse(const json& params) {
  std::string error;
  auto panel = ParseHudPanel(params, &error);
  EXPECT_TRUE(panel.has_value()) << error;
  return panel.value_or(HudPanel{});
}

std::string Refusal(const json& params) {
  std::string error;
  EXPECT_FALSE(ParseHudPanel(params, &error).has_value()) << params.dump();
  return error;
}

HudPanel ParseInteractive(const json& params) {
  std::string error;
  auto panel = ParseInteractivePanel(params, &error);
  EXPECT_TRUE(panel.has_value()) << error;
  return panel.value_or(HudPanel{});
}

std::string InteractiveRefusal(const json& body) {
  std::string error;
  EXPECT_FALSE(ParseInteractivePanel({{"body", body}}, &error).has_value()) << body.dump();
  return error;
}

// A plain look: no title bar, opaque black box, no padding or rounding.
json Plain(json body, json style = json::object()) {
  json base = {{"background", "#000000"}, {"padding", 0}, {"radius", 0}};
  base.update(style);
  return {{"titleBar", false}, {"style", base}, {"body", std::move(body)}};
}

TEST(PluginPanelTest, ReadsEveryHudNodeAndItsLook) {
  const HudPanel panel = Parse({
      {"anchor", "bottom-left"}, {"x", 12}, {"y", -40}, {"opacity", 0.5},
      {"style", {{"background", "transparent"}, {"radius", 12}, {"border", 2},
                 {"borderColor", "#ff000080"}}},
      {"body", {{"type", "column"}, {"gap", 4}, {"children", json::array({
          {{"type", "text"}, {"id", "t"}, {"text", "Hi"},
           {"style", {{"color", "#3fd47d"}, {"size", 20}, {"weight", "bold"},
                      {"font", "mono"}, {"align", "center"}}}},
          {{"type", "value"}, {"label", "Ping"}, {"value", "42 ms"},
           {"style", {{"labelColor", "#fff8"}}}},
          {{"type", "progress"}, {"value", 0.25}, {"label", "Load"},
           {"style", {{"color", "#f5c542"}, {"track", "#333"}, {"height", 8}}}},
          {{"type", "divider"}},
          {{"type", "row"}, {"children", json::array({
              {{"type", "grid"}, {"width", 2}, {"height", 1}, {"cells", "ab"},
               {"palette", {{"a", "#fff"}, {"b", "#000"}}}},
              {{"type", "image"}, {"file", "icon.png"}}})}}})}}}});
  EXPECT_EQ(panel.placement.anchor, Anchor::kBottomLeft);
  EXPECT_EQ(panel.placement.x, 12);
  EXPECT_EQ(panel.placement.y, -40);
  EXPECT_DOUBLE_EQ(panel.opacity, 0.5);
  EXPECT_TRUE(panel.title_bar);
  EXPECT_EQ(panel.style.background, (Color{0, 0, 0, 0}));
  EXPECT_EQ(panel.style.border_color, (Color{255, 0, 0, 128}));
  const Node& text = panel.root.children[0];
  EXPECT_EQ(text.style.color, (Color{0x3f, 0xd4, 0x7d, 255}));
  EXPECT_EQ(text.style.size, 20);
  EXPECT_EQ(text.style.weight, Weight::kBold);
  EXPECT_EQ(text.style.family, Family::kMono);
  EXPECT_EQ(text.style.align, Align::kCenter);
  EXPECT_EQ(panel.root.children[1].style.secondary, (Color{255, 255, 255, 0x88}));
  EXPECT_EQ(panel.root.children[2].style.track, (Color{0x33, 0x33, 0x33, 255}));
  EXPECT_EQ(panel.root.children[4].children[0].palette.at('a'), (Color{255, 255, 255, 255}));
}

TEST(PluginPanelTest, RefusesWhatItCantDraw) {
  const json text = {{"type", "text"}, {"text", "x"}};
  EXPECT_NE(Refusal({{"body", {{"type", "button"}, {"id", "b"}, {"label", "Go"}}}})
                .find("button needs an interactive panel"),
            std::string::npos);
  EXPECT_NE(Refusal({{"body", {{"type", "blink"}}}}).find("\"blink\""), std::string::npos);
  EXPECT_NE(Refusal({{"body", {{"type", "text"}, {"text", "x"}, {"colour", "red"}}}})
                .find("text has no \"colour\""),
            std::string::npos);
  EXPECT_NE(Refusal({{"anchor", "middle"}, {"body", text}}).find("anchor"), std::string::npos);
  EXPECT_NE(Refusal({{"body", {{"type", "text"}, {"text", "x"},
                               {"style", {{"color", "red"}}}}}})
                .find("#rrggbb"),
            std::string::npos);
  EXPECT_NE(Refusal({{"body", {{"type", "text"}, {"text", "x"},
                               {"style", {{"size", 200}}}}}})
                .find("size"),
            std::string::npos);
  EXPECT_NE(Refusal({{"body", {{"type", "text"}, {"text", "a\nb"}}}}).find("one line"),
            std::string::npos);
  EXPECT_NE(Refusal({{"body", {{"type", "grid"}, {"width", 33}, {"height", 1},
                               {"cells", std::string(33, '.')}}}})
                .find("32"),
            std::string::npos);
  EXPECT_NE(Refusal({{"body", {{"type", "grid"}, {"width", 2}, {"height", 1},
                               {"cells", "a"}}}})
                .find("2 cells"),
            std::string::npos);
  EXPECT_NE(Refusal({{"body", {{"type", "progress"}, {"value", 2}}}}).find("0 to 1"),
            std::string::npos);
  EXPECT_NE(Refusal({{"opacity", 1.5}, {"body", text}}).find("opacity"), std::string::npos);
  EXPECT_NE(Refusal({{"body", text}, {"extra", 1}}).find("\"extra\""), std::string::npos);
  EXPECT_NE(Refusal({{"x", 18446744073709551615ULL}, {"body", text}}).find("x must"),
            std::string::npos);
}

TEST(PluginPanelTest, KeepsEveryCap) {
  json deep = {{"type", "text"}, {"text", "x"}};
  for (int i = 0; i < kMaxDepth; ++i) {
    deep = {{"type", "column"}, {"children", json::array({deep})}};
  }
  EXPECT_NE(Refusal({{"body", deep}}).find("8 levels"), std::string::npos);

  json many = {{"type", "column"}, {"children", json::array()}};
  for (std::size_t i = 0; i < kMaxNodes; ++i) many["children"].push_back({{"type", "divider"}});
  EXPECT_NE(Refusal({{"body", many}}).find("256 nodes"), std::string::npos);

  json wordy = {{"type", "column"}, {"children", json::array()}};
  for (int i = 0; i < 33; ++i) {
    wordy["children"].push_back({{"type", "text"}, {"text", std::string(250, 'w')}});
  }
  EXPECT_NE(Refusal({{"body", wordy}}).find("8 KiB"), std::string::npos);
}

TEST(PluginPanelTest, PaintsTheLookThePluginAsked) {
  BlockGlyphs glyphs;
  const HudPanel panel = Parse(Plain(
      {{"type", "column"}, {"children", json::array({
          {{"type", "text"}, {"text", "ab"}, {"style", {{"color", "#ff0000"}}}},
          {{"type", "text"}, {"text", "c"}, {"style", {{"align", "end"}}}}})}},
      {{"color", "#00ff00"}}));
  const Rendered out = RenderHudPanel(panel, "Plugin", 1, glyphs, nullptr);
  // Column: 12 wide (the widest line), two lines of 10 with the default 8 gap.
  ASSERT_EQ(out.image.width, 12);
  ASSERT_EQ(out.image.height, 28);
  EXPECT_EQ(At(out.image, 0, 0), (Color{255, 0, 0, 255}));     // own colour
  EXPECT_EQ(At(out.image, 11, 27), (Color{0, 255, 0, 255}));   // inherited, end-aligned
  EXPECT_EQ(At(out.image, 0, 27), (Color{0, 0, 0, 255}));      // panel background
  EXPECT_EQ(At(out.image, 0, 14), (Color{0, 0, 0, 255}));      // the gap
  EXPECT_FALSE(out.clipped);
}

TEST(PluginPanelTest, ValueSpreadsAndProgressFillsItsShare) {
  BlockGlyphs glyphs;
  const HudPanel panel = Parse(Plain(
      {{"type", "column"}, {"gap", 0}, {"children", json::array({
          {{"type", "text"}, {"text", std::string(20, 'w')}},
          {{"type", "value"}, {"label", "a"}, {"value", "b"},
           {"style", {{"color", "#0000ff"}, {"labelColor", "#ff0000"}}}},
          {{"type", "progress"}, {"value", 0.5},
           {"style", {{"color", "#00ff00"}, {"track", "#ffffff"}, {"height", 4},
                      {"radius", 0}}}}})}}));
  const Rendered out = RenderHudPanel(panel, "", 1, glyphs, nullptr);
  ASSERT_EQ(out.image.width, 120);
  ASSERT_EQ(out.image.height, 24);
  EXPECT_EQ(At(out.image, 0, 15), (Color{255, 0, 0, 255}));    // label at the start
  EXPECT_EQ(At(out.image, 119, 15), (Color{0, 0, 255, 255}));  // value at the end
  EXPECT_EQ(At(out.image, 60, 15), (Color{0, 0, 0, 255}));     // nothing between
  EXPECT_EQ(At(out.image, 10, 22), (Color{0, 255, 0, 255}));   // filled half
  EXPECT_EQ(At(out.image, 110, 22), (Color{255, 255, 255, 255}));  // track
}

TEST(PluginPanelTest, BoxesGridsAndImagesKeepTheirPixels) {
  BlockGlyphs glyphs;
  SquareImages images;
  const HudPanel panel = Parse(Plain(
      {{"type", "row"}, {"gap", 2}, {"style", {{"background", "#0000ff"}, {"padding", 3}}},
       {"children", json::array({
           {{"type", "grid"}, {"width", 2}, {"height", 1}, {"cells", "a."},
            {"palette", {{"a", "#ffffff"}}}, {"cell", 4}},
           {{"type", "image"}, {"file", "icon.png"}}})}}));
  const Rendered out = RenderHudPanel(panel, "", 1, glyphs, &images);
  // 3 + grid 8 + gap 2 + image 4 + 3.
  ASSERT_EQ(out.image.width, 20);
  ASSERT_EQ(out.image.height, 10);
  EXPECT_EQ(At(out.image, 1, 1), (Color{0, 0, 255, 255}));
  EXPECT_EQ(At(out.image, 4, 4), (Color{255, 255, 255, 255}));
  EXPECT_EQ(At(out.image, 8, 4), (Color{0, 0, 255, 255}));    // '.' shows what's under
  EXPECT_EQ(At(out.image, 14, 4), (Color{255, 0, 0, 255}));
}

TEST(PluginPanelTest, TheTitleBarIsOnUnlessTurnedOff) {
  BlockGlyphs glyphs;
  json params = Plain({{"type", "text"}, {"text", "x"}});
  params.erase("titleBar");
  const Rendered with = RenderHudPanel(Parse(params), "Name", 1, glyphs, nullptr);
  params["titleBar"] = false;
  const Rendered without = RenderHudPanel(Parse(params), "Name", 1, glyphs, nullptr);
  EXPECT_GT(with.image.height, without.image.height);
  EXPECT_GE(with.image.width, 4 * (6 * 11 / 14));
}

TEST(PluginPanelTest, LabelColorAlsoColorsTheTitle) {
  BlockGlyphs glyphs;
  json params = Plain({{"type", "text"}, {"text", "x"}}, {{"labelColor", "#ff0000"}});
  params["titleBar"] = true;
  const Rendered out = RenderHudPanel(Parse(params), "Name", 1, glyphs, nullptr);
  EXPECT_EQ(At(out.image, 1, 1), (Color{255, 0, 0, 255}));
}

TEST(PluginPanelTest, ScaleOpacityAndClipping) {
  BlockGlyphs glyphs;
  json params = Plain({{"type", "text"}, {"text", "ab"}});
  const Rendered one = RenderHudPanel(Parse(params), "", 1, glyphs, nullptr);
  const Rendered two = RenderHudPanel(Parse(params), "", 2, glyphs, nullptr);
  EXPECT_EQ(two.image.width, one.image.width * 2);
  EXPECT_EQ(two.image.height, one.image.height * 2);

  params["opacity"] = 0.5;
  const Rendered half = RenderHudPanel(Parse(params), "", 1, glyphs, nullptr);
  EXPECT_EQ(At(half.image, 0, 0)[3], 128);

  const Rendered wide = RenderHudPanel(
      Parse(Plain({{"type", "text"}, {"text", std::string(100, 'w')}})), "", 2, glyphs,
      nullptr);
  EXPECT_TRUE(wide.clipped);
  EXPECT_EQ(wide.image.width, kHudMaxWidth * 2);
}

const Hit* FindHit(const Rendered& out, const std::string& id, const std::string& item = "") {
  for (const Hit& hit : out.hits) {
    if (hit.id == id && hit.item == item) return &hit;
  }
  return nullptr;
}

bool Inside(const Rect& inner, const Rect& outer) {
  return inner.x >= outer.x && inner.y >= outer.y &&
         inner.x + inner.width <= outer.x + outer.width &&
         inner.y + inner.height <= outer.y + outer.height;
}

json Controls() {
  return {{"style", {{"background", "#000000"}}},
          {"body", {{"type", "column"}, {"children", json::array({
              {{"type", "button"}, {"id", "go"}, {"label", "Go"}},
              {{"type", "toggle"}, {"id", "hud"}, {"label", "HUD"}, {"value", true}},
              {{"type", "slider"}, {"id", "vol"}, {"label", "Vol"}, {"min", 0}, {"max", 10},
               {"value", 10}},
              {{"type", "choice"}, {"id", "mode"}, {"value", "a"},
               {"options", json::array({{{"value", "a"}, {"label", "Alpha"}},
                                        {{"value", "b"}, {"label", "Beta"}}})}},
              {{"type", "input"}, {"id", "name"}, {"label", "Name"}, {"value", "abc"}},
              {{"type", "list"}, {"id", "servers"}, {"selectable", true}, {"value", "s2"},
               {"items", json::array({{{"id", "s1"}, {"text", "One"}},
                                      {{"id", "s2"}, {"text", "Two"}, {"detail", "2"}}})}}})}}}};
}

TEST(PluginPanelTest, InteractiveNodesSayWhereTheyAre) {
  BlockGlyphs glyphs;
  const Rendered out = RenderHudPanel(ParseInteractive(Controls()), "Tools", 1, glyphs, nullptr);
  const Rect whole{0, 0, out.image.width, out.image.height};
  int last_bottom = 0;
  for (const auto& [id, item] : std::vector<std::pair<std::string, std::string>>{
           {"go", ""}, {"hud", ""}, {"vol", ""}, {"mode", ""}, {"name", ""},
           {"servers", "s1"}, {"servers", "s2"}}) {
    const Hit* hit = FindHit(out, id, item);
    ASSERT_NE(hit, nullptr) << id << " " << item;
    EXPECT_GT(hit->rect.width, 0) << id;
    EXPECT_GT(hit->rect.height, 0) << id;
    EXPECT_TRUE(Inside(hit->rect, whole)) << id;
    EXPECT_TRUE(Inside(hit->control, hit->rect)) << id;
    EXPECT_GE(hit->rect.y, last_bottom) << id << " overlaps the node above";
    last_bottom = hit->rect.y + hit->rect.height;
  }
  EXPECT_EQ(FindHit(out, "go")->kind, Kind::kButton);
  EXPECT_EQ(FindHit(out, "servers", "s2")->kind, Kind::kList);
  // HUD panels have nothing to hit.
  EXPECT_TRUE(RenderHudPanel(Parse(Plain({{"type", "text"}, {"text", "x"}})), "", 1, glyphs,
                             nullptr)
                  .hits.empty());
}

TEST(PluginPanelTest, ControlsShowTheirValues) {
  BlockGlyphs glyphs;
  json params = Controls();
  const Rendered on = RenderHudPanel(ParseInteractive(params), "", 1, glyphs, nullptr);
  params["body"]["children"][1]["value"] = false;
  params["body"]["children"][2]["value"] = 0;
  params["body"]["children"][5]["value"] = "s1";
  const Rendered off = RenderHudPanel(ParseInteractive(params), "", 1, glyphs, nullptr);

  // The switch's track is the accent when on.
  const Rect toggle = FindHit(on, "hud")->control;
  const Color on_track = At(on.image, toggle.x + 2, toggle.y + toggle.height / 2);
  const Color off_track = At(off.image, toggle.x + 2, toggle.y + toggle.height / 2);
  EXPECT_NE(on_track, off_track);
  // A full slider is filled to its end; an empty one isn't.
  const Rect track = FindHit(on, "vol")->control;
  const Color full = At(on.image, track.x + track.width - track.width / 4,
                        track.y + track.height / 2);
  const Color empty = At(off.image, track.x + track.width - track.width / 4,
                         track.y + track.height / 2);
  EXPECT_NE(full, empty);
  // The selected list item is highlighted.
  const Rect second = FindHit(on, "servers", "s2")->rect;
  EXPECT_NE(At(on.image, second.x + 1, second.y + 1), At(off.image, second.x + 1, second.y + 1));
}

TEST(PluginPanelTest, HoverPressAndFocusShow) {
  BlockGlyphs glyphs;
  const HudPanel panel = ParseInteractive(Controls());
  const Rendered plain = RenderHudPanel(panel, "", 1, glyphs, nullptr);
  const Rect button = FindHit(plain, "go")->rect;
  // Inside the padding, left of the label: the button's own fill.
  const auto fill = [&](const Rendered& out) {
    return At(out.image, button.x + 5, button.y + button.height / 2);
  };
  const Color rest = fill(plain);

  Interaction hover;
  hover.hovered = "go";
  Interaction press;
  press.hovered = "go";
  press.pressed = "go";
  Interaction focus;
  focus.focused = "go";
  const Color hovered = fill(RenderHudPanel(panel, "", 1, glyphs, nullptr, &hover));
  const Color pressed = fill(RenderHudPanel(panel, "", 1, glyphs, nullptr, &press));
  EXPECT_NE(hovered, rest);
  EXPECT_NE(pressed, hovered);
  const Rendered focused = RenderHudPanel(panel, "", 1, glyphs, nullptr, &focus);
  EXPECT_NE(At(focused.image, button.x, button.y + button.height / 2),
            At(plain.image, button.x, button.y + button.height / 2));
}

TEST(PluginPanelTest, TheFocusedInputShowsItsCaret) {
  BlockGlyphs glyphs;
  const HudPanel panel = ParseInteractive(Controls());
  Interaction at_end;
  at_end.focused = "name";
  at_end.caret = 3;
  Interaction at_start = at_end;
  at_start.caret = 0;
  const Rendered end = RenderHudPanel(panel, "", 1, glyphs, nullptr, &at_end);
  const Rendered start = RenderHudPanel(panel, "", 1, glyphs, nullptr, &at_start);
  const Rect box = FindHit(end, "name")->control;
  // "abc" is 18 wide in block glyphs; the caret sits after it, or before it.
  int differs = 0;
  for (int x = box.x; x < box.x + box.width; ++x) {
    if (At(end.image, x, box.y + box.height / 2) != At(start.image, x, box.y + box.height / 2)) {
      ++differs;
    }
  }
  EXPECT_GT(differs, 0);
}

TEST(PluginPanelTest, InteractivePanelsGetTheLargerCap) {
  BlockGlyphs glyphs;
  const json wide = {{"type", "text"}, {"text", std::string(80, 'w')}};
  const Rendered out = RenderHudPanel(ParseInteractive({{"body", wide}}), "", 1, glyphs, nullptr);
  EXPECT_FALSE(out.clipped);
  EXPECT_GT(out.image.width, kHudMaxWidth);
  const json wider = {{"type", "text"}, {"text", std::string(200, 'w')}};
  const Rendered capped =
      RenderHudPanel(ParseInteractive({{"body", wider}}), "", 1, glyphs, nullptr);
  EXPECT_TRUE(capped.clipped);
  EXPECT_EQ(capped.image.width, kInteractiveMaxWidth);
}

TEST(PluginPanelTest, ReadsEveryInteractiveNode) {
  const HudPanel panel = ParseInteractive({
      {"opacity", 0.9}, {"style", {{"background", "#101010"}}},
      {"body", {{"type", "column"}, {"children", json::array({
          {{"type", "text"}, {"text", "Tools"}},
          {{"type", "button"}, {"id", "go"}, {"label", "Rejoin"}, {"variant", "danger"}},
          {{"type", "toggle"}, {"id", "hud"}, {"label", "Show HUD"}, {"value", true}},
          {{"type", "slider"}, {"id", "vol"}, {"label", "Volume"}, {"min", 0}, {"max", 10},
           {"step", 0.5}, {"value", 2.5}},
          {{"type", "choice"}, {"id", "mode"}, {"label", "Mode"}, {"value", "b"},
           {"options", json::array({{{"value", "a"}, {"label", "Alpha"}},
                                    {{"value", "b"}, {"label", "Beta"}}})}},
          {{"type", "input"}, {"id", "name"}, {"label", "Name"}, {"value", "hé"},
           {"maxLength", 2}},
          {{"type", "list"}, {"id", "servers"}, {"selectable", true}, {"value", "s2"},
           {"items", json::array({{{"id", "s1"}, {"text", "Frankfurt"}, {"detail", "40 ms"}},
                                  {{"id", "s2"}, {"text", "London"}}})}}})}}}});
  EXPECT_TRUE(panel.interactive);
  EXPECT_DOUBLE_EQ(panel.opacity, 0.9);
  const auto& nodes = panel.root.children;
  EXPECT_EQ(nodes[1].kind, Kind::kButton);
  EXPECT_EQ(nodes[1].id, "go");
  EXPECT_EQ(nodes[1].label, "Rejoin");
  EXPECT_EQ(nodes[1].variant, Variant::kDanger);
  EXPECT_EQ(nodes[2].kind, Kind::kToggle);
  EXPECT_TRUE(nodes[2].on);
  EXPECT_EQ(nodes[3].kind, Kind::kSlider);
  EXPECT_DOUBLE_EQ(nodes[3].minimum, 0);
  EXPECT_DOUBLE_EQ(nodes[3].maximum, 10);
  EXPECT_DOUBLE_EQ(nodes[3].step, 0.5);
  EXPECT_DOUBLE_EQ(nodes[3].number, 2.5);
  EXPECT_EQ(nodes[4].kind, Kind::kChoice);
  ASSERT_EQ(nodes[4].options.size(), 2U);
  EXPECT_EQ(nodes[4].options[1].label, "Beta");
  EXPECT_EQ(nodes[4].text, "b");
  EXPECT_EQ(nodes[5].kind, Kind::kInput);
  EXPECT_EQ(nodes[5].text, "hé");
  EXPECT_EQ(nodes[5].max_length, 2);
  EXPECT_EQ(nodes[6].kind, Kind::kList);
  EXPECT_TRUE(nodes[6].selectable);
  ASSERT_EQ(nodes[6].items.size(), 2U);
  EXPECT_EQ(nodes[6].items[0].detail, "40 ms");
  EXPECT_EQ(nodes[6].text, "s2");

  const HudPanel defaults = ParseInteractive({{"body", {{"type", "column"}, {"children", json::array({
      {{"type", "button"}, {"id", "b"}, {"label", "Go"}},
      {{"type", "slider"}, {"id", "s"}, {"min", -1}, {"max", 1}, {"value", 0}},
      {{"type", "input"}, {"id", "i"}}})}}}});
  EXPECT_EQ(defaults.root.children[0].variant, Variant::kNormal);
  EXPECT_DOUBLE_EQ(defaults.root.children[1].step, 0);
  EXPECT_EQ(defaults.root.children[2].text, "");
  EXPECT_EQ(defaults.root.children[2].max_length, kMaxInputLength);
}

TEST(PluginPanelTest, RefusesBadInteractiveNodes) {
  const auto refused = [](const json& body, const std::string& mentions) {
    const std::string error = InteractiveRefusal(body);
    EXPECT_NE(error.find(mentions), std::string::npos) << "error: " << error;
  };
  refused({{"type", "button"}, {"label", "Go"}}, "needs an id");
  refused({{"type", "button"}, {"id", "b"}}, "\"label\"");
  refused({{"type", "button"}, {"id", "b"}, {"label", "Go"}, {"variant", "red"}},
          "variant");
  refused({{"type", "button"}, {"id", "b"}, {"label", "Go"}, {"style", "primary"}},
          "style must be an object");
  refused({{"type", "toggle"}, {"id", "t"}, {"value", "yes"}}, "true or false");
  refused({{"type", "slider"}, {"id", "s"}, {"min", 1}, {"max", 1}, {"value", 1}},
          "min below max");
  refused({{"type", "slider"}, {"id", "s"}, {"max", 1}, {"value", 1}}, "min");
  refused({{"type", "slider"}, {"id", "s"}, {"min", 0}, {"max", 1}, {"value", 2}},
          "from min to max");
  refused({{"type", "slider"}, {"id", "s"}, {"min", 0}, {"max", 1}, {"step", 0},
           {"value", 0}},
          "step");
  refused({{"type", "slider"}, {"id", "s"}, {"min", 0}, {"max", 1e9}, {"step", 1},
           {"value", 0}},
          "10000 steps");
  refused({{"type", "choice"}, {"id", "c"}, {"value", "z"},
           {"options", json::array({{{"value", "a"}, {"label", "A"}}})}},
          "one of its options");
  refused({{"type", "choice"}, {"id", "c"}, {"value", "a"}, {"options", json::array()}},
          "1 to 32 options");
  refused({{"type", "choice"}, {"id", "c"}, {"value", "a"},
           {"options", json::array({{{"value", "a"}, {"label", "A"}},
                                    {{"value", "a"}, {"label", "B"}}})}},
          "twice");
  refused({{"type", "input"}, {"id", "i"}, {"maxLength", 300}}, "maxLength");
  refused({{"type", "input"}, {"id", "i"}, {"maxLength", 2}, {"value", "abc"}},
          "longer than its maxLength");
  refused({{"type", "input"}, {"id", "i"}, {"password", true}}, "\"password\"");
  json many = json::array();
  for (std::size_t i = 0; i <= kMaxListItems; ++i) {
    many.push_back({{"id", "i" + std::to_string(i)}, {"text", "x"}});
  }
  refused({{"type", "list"}, {"id", "l"}, {"items", many}}, "64 items");
  refused({{"type", "list"}, {"id", "l"},
           {"items", json::array({{{"id", "a"}, {"text", "x"}}, {{"id", "a"}, {"text", "y"}}})}},
          "twice");
  refused({{"type", "list"}, {"id", "l"}, {"value", "a"},
           {"items", json::array({{{"id", "a"}, {"text", "x"}}})}},
          "selectable");
  refused({{"type", "list"}, {"id", "l"}, {"selectable", true}, {"value", "z"},
           {"items", json::array({{{"id", "a"}, {"text", "x"}}})}},
          "one of its items");

  std::string error;
  const json text = {{"type", "text"}, {"text", "x"}};
  for (const char* key : {"anchor", "x", "y", "titleBar"}) {
    EXPECT_FALSE(ParseInteractivePanel({{key, 1}, {"body", text}}, &error).has_value());
    EXPECT_NE(error.find(std::string("\"") + key + "\""), std::string::npos) << error;
  }
}

TEST(PluginPanelTest, InteractiveUpdatesKeepTheInteractiveRules) {
  HudPanel panel = ParseInteractive({{"body", {{"type", "column"}, {"children", json::array({
      {{"type", "slider"}, {"id", "vol"}, {"min", 0}, {"max", 10}, {"value", 1}}})}}}});
  std::string error;
  ASSERT_TRUE(UpdateHudPanel(&panel, {{"nodes", {{"vol", {{"value", 7}}}}}}, &error)) << error;
  EXPECT_TRUE(panel.interactive);
  EXPECT_DOUBLE_EQ(panel.root.children[0].number, 7);
  EXPECT_FALSE(UpdateHudPanel(&panel, {{"nodes", {{"vol", {{"value", 11}}}}}}, &error));
  EXPECT_DOUBLE_EQ(panel.root.children[0].number, 7);
  EXPECT_FALSE(UpdateHudPanel(&panel, {{"anchor", "center"}}, &error));
  EXPECT_NE(error.find("\"anchor\""), std::string::npos) << error;
}

TEST(PluginPanelTest, UpdatesPatchByIdMoveOrReplace) {
  HudPanel panel = Parse({{"body", {{"type", "column"}, {"children", json::array({
      {{"type", "text"}, {"id", "fps"}, {"text", "60"}}})}}}});
  std::string error;
  ASSERT_TRUE(UpdateHudPanel(&panel, {{"nodes", {{"fps", {{"text", "144"}}}}}}, &error))
      << error;
  EXPECT_EQ(panel.root.children[0].text, "144");
  ASSERT_TRUE(UpdateHudPanel(&panel, {{"anchor", "center"}, {"x", 5}}, &error)) << error;
  EXPECT_EQ(panel.placement.anchor, Anchor::kCenter);
  EXPECT_EQ(panel.placement.x, 5);
  EXPECT_FALSE(UpdateHudPanel(&panel, {{"nodes", {{"fps", {{"text", "a\nb"}}}}}}, &error));
  EXPECT_EQ(panel.root.children[0].text, "144");
  EXPECT_FALSE(UpdateHudPanel(&panel, {{"nodes", {{"nope", {{"text", "1"}}}}}}, &error));
  EXPECT_NE(error.find("\"nope\""), std::string::npos);
  ASSERT_TRUE(UpdateHudPanel(&panel, {{"body", {{"type", "divider"}}}}, &error)) << error;
  EXPECT_EQ(panel.root.kind, Kind::kDivider);
}

TEST(PluginPanelTest, PlacementFollowsTheAnchorAndStaysOnScreen) {
  const Placement top_right{Anchor::kTopRight, 0, 0, {}, {}};
  const Rect a = Place(top_right, 100, 50, 1000, 800, 1);
  EXPECT_EQ(a.x + a.width, 1000 - 12);
  EXPECT_EQ(a.y, 12);
  const Rect centre = Place({Anchor::kCenter, 10, -20, {}, {}}, 100, 50, 1000, 800, 2);
  EXPECT_EQ(centre.x, 450 + 20);
  EXPECT_EQ(centre.y, 375 - 40);
  const Rect pushed = Place({Anchor::kBottomRight, 5000, 5000, {}, {}}, 100, 50, 1000, 800, 1);
  EXPECT_EQ(pushed.x, 900);
  EXPECT_EQ(pushed.y, 750);
  const Rect pulled = Place({Anchor::kTopLeft, -5000, -5000, {}, {}}, 100, 50, 1000, 800, 1);
  EXPECT_EQ(pulled.x, 0);
  EXPECT_EQ(pulled.y, 0);
}

TEST(PluginPanelTest, PercentOffsetsAreShareOfTheScreen) {
  const json body = {{"type", "divider"}};
  HudPanel panel = Parse({{"anchor", "top-left"}, {"x", "25%"}, {"y", "12.5%"}, {"body", body}});
  // Scale 2 doubles the 12 px margin but not a share of the screen.
  Rect at = Place(panel.placement, 100, 50, 1000, 800, 2);
  EXPECT_EQ(at.x, 24 + 250);
  EXPECT_EQ(at.y, 24 + 100);
  panel = Parse({{"anchor", "right"}, {"x", "-10%"}, {"body", body}});
  at = Place(panel.placement, 100, 50, 1000, 800, 1);
  EXPECT_EQ(at.x, 1000 - 100 - 12 - 100);
  EXPECT_EQ(at.y, 375);
  panel = Parse({{"anchor", "top-left"}, {"x", "100%"}, {"body", body}});
  EXPECT_EQ(Place(panel.placement, 100, 50, 1000, 800, 1).x, 900) << "kept on screen";

  std::string error;
  ASSERT_TRUE(UpdateHudPanel(&panel, {{"x", 40}}, &error)) << error;
  EXPECT_EQ(Place(panel.placement, 100, 50, 1000, 800, 1).x, 12 + 40) << "pixels again";

  for (const char* bad : {"150%", "-101%", "%", "10 %", "ten%", "5px"}) {
    EXPECT_NE(Refusal({{"x", bad}, {"body", body}}).find("\"25%\""), std::string::npos) << bad;
  }
}

}
}
