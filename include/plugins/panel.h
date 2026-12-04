#ifndef NIGHTCAP_PLUGINS_PANEL_H_
#define NIGHTCAP_PLUGINS_PANEL_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json.hpp>

// Standard library and nlohmann/json only: Nightcap Mac shares it.
namespace nightcap::plugins::panel {

inline constexpr std::size_t kMaxNodes = 256;
inline constexpr int kMaxDepth = 8;
inline constexpr std::size_t kMaxTextBytes = 8 * 1024;
// Logical pixels, frame included.
inline constexpr int kHudMaxWidth = 360;
inline constexpr int kHudMaxHeight = 200;
inline constexpr int kMaxGridSide = 32;
inline constexpr int kMaxImageSide = 256;
inline constexpr int kInteractiveMaxWidth = 720;
inline constexpr int kInteractiveMaxHeight = 540;
// Characters, not bytes.
inline constexpr int kMaxInputLength = 256;
inline constexpr std::size_t kMaxChoiceOptions = 32;
inline constexpr std::size_t kMaxListItems = 64;
inline constexpr int kMaxSliderSteps = 10000;

using Color = std::array<std::uint8_t, 4>;

enum class Anchor {
  kTopLeft, kTop, kTopRight, kLeft, kCenter, kRight, kBottomLeft, kBottom, kBottomRight
};

struct Placement {
  Anchor anchor = Anchor::kTopRight;
  int x = 0;  // logical pixels
  int y = 0;
  // Set for "N%": a share of the screen's width or height, used instead.
  std::optional<float> x_percent;
  std::optional<float> y_percent;
};

enum class Kind {
  kColumn, kRow, kText, kValue, kProgress, kDivider, kGrid, kImage,
  // Interactive panels only.
  kButton, kToggle, kSlider, kChoice, kInput, kList
};
enum class Variant { kNormal, kPrimary, kDanger };
enum class Family { kDefault, kMono };
enum class Weight { kRegular, kMedium, kBold };
enum class Align { kStart, kCenter, kEnd };

struct Font {
  Family family = Family::kDefault;
  Weight weight = Weight::kMedium;
  int size = 14;
};

// Every node's look. Unset values come from the parent, then the theme.
struct Style {
  std::optional<Color> color;
  std::optional<Color> secondary;
  std::optional<Color> background;
  std::optional<Color> border_color;
  std::optional<Color> track;
  std::optional<Family> family;
  std::optional<Weight> weight;
  std::optional<int> size;
  std::optional<Align> align;
  std::optional<int> padding;
  std::optional<int> radius;
  std::optional<int> border;
  std::optional<int> height;
};

struct ChoiceOption {
  std::string value;
  std::string label;
};

struct ListItem {
  std::string id;
  std::string text;
  std::string detail;
};

struct Node {
  Kind kind = Kind::kColumn;
  std::string id;
  std::vector<Node> children;
  int gap = 8;
  Style style;
  // Also a choice's value, an input's value and a list's selected item id.
  std::string text;
  std::string label;
  double progress = 0;
  int grid_width = 0;
  int grid_height = 0;
  int grid_cell = 8;
  std::string cells;
  std::map<char, Color> palette;
  std::string file;
  Variant variant = Variant::kNormal;
  bool on = false;
  double minimum = 0;
  double maximum = 1;
  // 0: any value from minimum to maximum.
  double step = 0;
  double number = 0;
  std::vector<ChoiceOption> options;
  int max_length = kMaxInputLength;
  std::vector<ListItem> items;
  bool selectable = false;
};

struct HudPanel {
  Placement placement;
  Style style;
  bool title_bar = true;
  double opacity = 1;
  nlohmann::json source;
  Node root;
  // Opened only by the user, with its hotkey; placed by the manifest's dock.
  bool interactive = false;
};

std::optional<HudPanel> ParseHudPanel(const nlohmann::json& params, std::string* error);
std::optional<HudPanel> ParseInteractivePanel(const nlohmann::json& params,
                                              std::string* error);

// Either kind of panel, under its own rules. The result is checked whole; on a
// refusal `panel` is unchanged.
bool UpdateHudPanel(HudPanel* panel, const nlohmann::json& params, std::string* error);

struct Image {
  int width = 0;
  int height = 0;
  std::vector<std::uint8_t> rgba;
};

struct AlphaMask {
  int width = 0;
  int height = 0;
  std::vector<std::uint8_t> alpha;
};

class GlyphSource {
 public:
  virtual ~GlyphSource() = default;
  virtual int LineHeight(const Font& font, float scale) = 0;
  virtual bool Render(std::string_view text, const Font& font, float scale,
                      AlphaMask* out) = 0;
};

class ImageSource {
 public:
  virtual ~ImageSource() = default;
  virtual bool Load(std::string_view file, Image* out, std::string* error) = 0;
};

struct Rect {
  int x = 0;
  int y = 0;
  int width = 0;
  int height = 0;
};

struct Interaction {
  std::string hovered;
  std::string hovered_item;
  std::string pressed;
  std::string focused;
  // In the focused input, in characters; -1 hides it.
  int caret = -1;
};

// Device pixels from the panel's top-left. A list has one per item.
struct Hit {
  std::string id;
  std::string item;
  Kind kind = Kind::kButton;
  Rect rect;
  // The part that takes the pointer: a slider's track (the knob's centre
  // travels its width), a toggle's switch, a choice's or input's box.
  Rect control;
};

struct Rendered {
  Image image;
  bool clipped = false;
  std::vector<std::string> notes;
  std::vector<Hit> hits;
};

Rendered RenderHudPanel(const HudPanel& panel, std::string_view title, float scale,
                        GlyphSource& glyphs, ImageSource* images,
                        const Interaction* interaction = nullptr);

// Device pixels. A panel that fits the screen stays fully on it.
Rect Place(const Placement& placement, int width, int height, int screen_width,
           int screen_height, float scale);

}

#endif
