#include "plugins/panel.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <functional>
#include <set>
#include <unordered_map>

#include "plugins/manifest.h"

namespace nightcap::plugins::panel {
namespace {

using nlohmann::json;

constexpr int kMaxCoordinate = 4096;
constexpr std::size_t kMaxIdLength = 64;
constexpr std::size_t kMaxPalette = 16;

// "25%", "-12.5%": -100 to 100, no spaces or units.
bool ParsePercent(const std::string& text, float* out) {
  if (text.size() < 2 || text.back() != '%') return false;
  const std::string number = text.substr(0, text.size() - 1);
  bool digits = false;
  bool dot = false;
  for (std::size_t i = number[0] == '-' ? 1 : 0; i < number.size(); ++i) {
    if (std::isdigit(static_cast<unsigned char>(number[i]))) {
      digits = true;
    } else if (number[i] == '.' && !dot) {
      dot = true;
    } else {
      return false;
    }
  }
  if (!digits) return false;
  const float value = std::strtof(number.c_str(), nullptr);
  if (value < -100 || value > 100) return false;
  *out = value;
  return true;
}

struct Parser {
  std::string* error;
  bool interactive = false;
  std::size_t nodes = 0;
  std::size_t text_bytes = 0;
  std::set<std::string> ids;

  bool Fail(std::string message) {
    *error = "panel: " + std::move(message);
    return false;
  }

  bool Keys(const json& object, std::string_view what,
            std::initializer_list<std::string_view> allowed) {
    for (const auto& item : object.items()) {
      if (std::find(allowed.begin(), allowed.end(), item.key()) == allowed.end()) {
        return Fail(std::string(what) + " has no \"" + item.key() + "\"");
      }
    }
    return true;
  }

  bool Int(const json& object, const char* key, int min, int max, int* out,
           std::string_view what) {
    const auto found = object.find(key);
    if (found == object.end()) return true;
    // A number past INT64_MAX would read back negative.
    if (!found->is_number_integer() ||
        (found->is_number_unsigned() &&
         found->get<std::uint64_t>() > static_cast<std::uint64_t>(max)) ||
        found->get<std::int64_t>() < min ||
        found->get<std::int64_t>() > max) {
      return Fail(std::string(what) + "'s " + key + " must be a whole number from " +
                  std::to_string(min) + " to " + std::to_string(max));
    }
    *out = found->get<int>();
    return true;
  }

  bool OptInt(const json& object, const char* key, int min, int max,
              std::optional<int>* out, std::string_view what) {
    if (!object.contains(key)) return true;
    int value = 0;
    if (!Int(object, key, min, max, &value, what)) return false;
    *out = value;
    return true;
  }

  bool Text(const json& object, const char* key, std::string* out,
            std::string_view what, bool required = false) {
    const auto found = object.find(key);
    if (found == object.end()) {
      return !required || Fail(std::string(what) + " needs \"" + key + "\"");
    }
    if (!found->is_string()) return Fail(std::string(what) + "'s " + key + " must be text");
    const auto& text = found->get_ref<const std::string&>();
    if (text.find('\n') != std::string::npos || text.find('\r') != std::string::npos) {
      return Fail(std::string(what) + "'s " + key + " must be one line");
    }
    if (!IsPlainText(text)) {
      return Fail(std::string(what) + "'s " + key + " has control characters");
    }
    text_bytes += text.size();
    if (text_bytes > kMaxTextBytes) return Fail("a panel holds at most 8 KiB of text");
    *out = text;
    return true;
  }

  static std::optional<Color> ParseColor(const json& value) {
    if (!value.is_string()) return std::nullopt;
    const auto& text = value.get_ref<const std::string&>();
    if (text == "transparent") return Color{0, 0, 0, 0};
    if (text.empty() || text[0] != '#') return std::nullopt;
    std::string hex = text.substr(1);
    if (!std::all_of(hex.begin(), hex.end(),
                     [](char c) { return std::isxdigit(static_cast<unsigned char>(c)); })) {
      return std::nullopt;
    }
    if (hex.size() == 3 || hex.size() == 4) {
      std::string wide;
      for (char c : hex) wide += std::string(2, c);
      hex = wide;
    }
    if (hex.size() == 6) hex += "ff";
    if (hex.size() != 8) return std::nullopt;
    Color color{};
    for (int i = 0; i < 4; ++i) {
      color[i] = static_cast<std::uint8_t>(std::stoi(hex.substr(i * 2, 2), nullptr, 16));
    }
    return color;
  }

  bool OptColor(const json& object, const char* key, std::optional<Color>* out,
                std::string_view what) {
    const auto found = object.find(key);
    if (found == object.end()) return true;
    *out = ParseColor(*found);
    if (!*out) {
      return Fail(std::string(what) + "'s " + key +
                  " must be \"#rrggbb\", \"#rrggbbaa\", \"#rgb\" or \"transparent\"");
    }
    return true;
  }

  bool ParseStyle(const json& in, Style* style, std::string_view what) {
    if (!in.is_object()) return Fail(std::string(what) + "'s style must be an object");
    if (!Keys(in, std::string(what) + "'s style",
              {"color", "labelColor", "background", "borderColor", "track", "font",
               "weight", "size", "align", "padding", "radius", "border", "height"})) {
      return false;
    }
    if (!OptColor(in, "color", &style->color, what) ||
        !OptColor(in, "labelColor", &style->secondary, what) ||
        !OptColor(in, "background", &style->background, what) ||
        !OptColor(in, "borderColor", &style->border_color, what) ||
        !OptColor(in, "track", &style->track, what) ||
        !OptInt(in, "size", 6, 64, &style->size, what) ||
        !OptInt(in, "padding", 0, 64, &style->padding, what) ||
        !OptInt(in, "radius", 0, 64, &style->radius, what) ||
        !OptInt(in, "border", 0, 8, &style->border, what) ||
        !OptInt(in, "height", 1, 64, &style->height, what)) {
      return false;
    }
    if (const auto font = in.find("font"); font != in.end()) {
      if (*font == "default") style->family = Family::kDefault;
      else if (*font == "mono") style->family = Family::kMono;
      else return Fail(std::string(what) + "'s font must be \"default\" or \"mono\"");
    }
    if (const auto weight = in.find("weight"); weight != in.end()) {
      if (*weight == "regular") style->weight = Weight::kRegular;
      else if (*weight == "medium") style->weight = Weight::kMedium;
      else if (*weight == "bold") style->weight = Weight::kBold;
      else return Fail(std::string(what) + "'s weight must be \"regular\", \"medium\" or \"bold\"");
    }
    if (const auto align = in.find("align"); align != in.end()) {
      if (*align == "start") style->align = Align::kStart;
      else if (*align == "center") style->align = Align::kCenter;
      else if (*align == "end") style->align = Align::kEnd;
      else return Fail(std::string(what) + "'s align must be \"start\", \"center\" or \"end\"");
    }
    return true;
  }

  bool ParseNode(const json& in, int depth, Node* node) {
    if (depth > kMaxDepth) return Fail("panels nest at most 8 levels deep");
    if (++nodes > kMaxNodes) return Fail("a panel has at most 256 nodes");
    if (!in.is_object() || !in.contains("type") || !in["type"].is_string()) {
      return Fail("each node is an object with a \"type\"");
    }
    const std::string type = in["type"];
    static const std::map<std::string, Kind> kinds = {
        {"column", Kind::kColumn}, {"row", Kind::kRow},           {"text", Kind::kText},
        {"value", Kind::kValue},   {"progress", Kind::kProgress}, {"divider", Kind::kDivider},
        {"grid", Kind::kGrid},     {"image", Kind::kImage},       {"button", Kind::kButton},
        {"toggle", Kind::kToggle}, {"slider", Kind::kSlider},     {"choice", Kind::kChoice},
        {"input", Kind::kInput},   {"list", Kind::kList}};
    const auto kind = kinds.find(type);
    if (kind == kinds.end()) return Fail("there is no node type \"" + type + "\"");
    node->kind = kind->second;
    const bool takes_input = node->kind >= Kind::kButton;
    if (takes_input && !interactive) {
      return Fail(type + " needs an interactive panel; HUD panels take no input");
    }
    switch (node->kind) {
      case Kind::kColumn:
      case Kind::kRow:
        if (!Keys(in, type, {"type", "id", "style", "children", "gap"})) return false;
        break;
      case Kind::kText:
        if (!Keys(in, type, {"type", "id", "style", "text"})) return false;
        break;
      case Kind::kValue:
        if (!Keys(in, type, {"type", "id", "style", "label", "value"})) return false;
        break;
      case Kind::kProgress:
        if (!Keys(in, type, {"type", "id", "style", "label", "value"})) return false;
        break;
      case Kind::kDivider:
        if (!Keys(in, type, {"type", "id", "style"})) return false;
        break;
      case Kind::kGrid:
        if (!Keys(in, type, {"type", "id", "style", "width", "height", "cell", "cells", "palette"})) {
          return false;
        }
        break;
      case Kind::kImage:
        if (!Keys(in, type, {"type", "id", "style", "file"})) return false;
        break;
      case Kind::kButton:
        if (!Keys(in, type, {"type", "id", "style", "label", "variant"})) return false;
        break;
      case Kind::kToggle:
        if (!Keys(in, type, {"type", "id", "style", "label", "value"})) return false;
        break;
      case Kind::kSlider:
        if (!Keys(in, type, {"type", "id", "style", "label", "min", "max", "step", "value"})) {
          return false;
        }
        break;
      case Kind::kChoice:
        if (!Keys(in, type, {"type", "id", "style", "label", "options", "value"})) return false;
        break;
      case Kind::kInput:
        if (!Keys(in, type, {"type", "id", "style", "label", "value", "maxLength"})) {
          return false;
        }
        break;
      case Kind::kList:
        if (!Keys(in, type, {"type", "id", "style", "items", "selectable", "value"})) {
          return false;
        }
        break;
    }
    if (takes_input && !in.contains("id")) {
      return Fail(type + " needs an id: it names the node in panel.action");
    }
    if (in.contains("id")) {
      if (!in["id"].is_string() || in["id"].get_ref<const std::string&>().empty() ||
          in["id"].get_ref<const std::string&>().size() > kMaxIdLength) {
        return Fail(type + "'s id must be text of 1 to 64 characters");
      }
      node->id = in["id"];
      if (!ids.insert(node->id).second) return Fail("two nodes have the id \"" + node->id + "\"");
    }
    if (in.contains("style") && !ParseStyle(in["style"], &node->style, type)) return false;

    switch (node->kind) {
      case Kind::kColumn:
      case Kind::kRow: {
        if (const auto gap = in.find("gap"); gap != in.end() && gap->is_string()) {
          if (*gap == "s") node->gap = 4;
          else if (*gap == "m") node->gap = 8;
          else if (*gap == "l") node->gap = 12;
          else return Fail(type + "'s gap must be a number or \"s\", \"m\" or \"l\"");
        } else if (!Int(in, "gap", 0, 64, &node->gap, type)) {
          return false;
        }
        const auto children = in.find("children");
        if (children == in.end()) break;
        if (!children->is_array()) return Fail(type + "'s children must be a list");
        for (const json& child : *children) {
          node->children.emplace_back();
          if (!ParseNode(child, depth + 1, &node->children.back())) return false;
        }
        break;
      }
      case Kind::kText:
        if (!Text(in, "text", &node->text, type, true)) return false;
        break;
      case Kind::kValue:
        if (!Text(in, "label", &node->label, type) || !Text(in, "value", &node->text, type)) {
          return false;
        }
        break;
      case Kind::kProgress: {
        if (!Text(in, "label", &node->text, type)) return false;
        const auto value = in.find("value");
        if (value == in.end() || !value->is_number() || value->get<double>() < 0 ||
            value->get<double>() > 1) {
          return Fail("progress's value must be a number from 0 to 1");
        }
        node->progress = value->get<double>();
        break;
      }
      case Kind::kDivider:
        break;
      case Kind::kGrid: {
        node->grid_width = 0;
        node->grid_height = 0;
        if (!in.contains("width") || !in.contains("height")) {
          return Fail("grid needs a width and a height");
        }
        if (!Int(in, "width", 1, kMaxGridSide, &node->grid_width, type) ||
            !Int(in, "height", 1, kMaxGridSide, &node->grid_height, type) ||
            !Int(in, "cell", 1, 32, &node->grid_cell, type)) {
          return false;
        }
        const auto cells = in.find("cells");
        const std::size_t count =
            static_cast<std::size_t>(node->grid_width) * node->grid_height;
        if (cells == in.end() || !cells->is_string() ||
            cells->get_ref<const std::string&>().size() != count) {
          return Fail("grid's cells must be text of " + std::to_string(count) +
                      " cells, one character each");
        }
        node->cells = *cells;
        node->palette = {{'a', {0x3f, 0xd4, 0x7d, 255}}, {'b', {0xf5, 0xc5, 0x42, 255}},
                         {'c', {0xff, 0x5a, 0x5f, 255}}, {'d', {0x5a, 0xa9, 0xff, 255}},
                         {'e', {255, 255, 255, 255}}};
        if (const auto palette = in.find("palette"); palette != in.end()) {
          if (!palette->is_object() || palette->size() > kMaxPalette) {
            return Fail("grid's palette maps up to 16 characters to colours");
          }
          for (const auto& [key, value] : palette->items()) {
            const auto color = ParseColor(value);
            if (key.size() != 1 || key[0] == '.' || key[0] <= ' ' || !color) {
              return Fail("grid's palette maps one character (not \".\") to a colour");
            }
            node->palette[key[0]] = *color;
          }
        }
        break;
      }
      case Kind::kImage:
        if (!Text(in, "file", &node->file, type, true)) return false;
        if (node->file.empty()) return Fail("image needs a file");
        break;
      case Kind::kButton:
        if (!Text(in, "label", &node->label, type, true)) return false;
        if (const auto variant = in.find("variant"); variant != in.end()) {
          if (*variant == "normal") node->variant = Variant::kNormal;
          else if (*variant == "primary") node->variant = Variant::kPrimary;
          else if (*variant == "danger") node->variant = Variant::kDanger;
          else return Fail("button's variant must be \"normal\", \"primary\" or \"danger\"");
        }
        break;
      case Kind::kToggle:
        if (!Text(in, "label", &node->label, type)) return false;
        if (const auto value = in.find("value"); value != in.end()) {
          if (!value->is_boolean()) return Fail("toggle's value must be true or false");
          node->on = *value;
        }
        break;
      case Kind::kSlider:
        if (!Text(in, "label", &node->label, type) || !ParseSlider(in, node)) return false;
        break;
      case Kind::kChoice:
        if (!Text(in, "label", &node->label, type) || !ParseChoice(in, node)) return false;
        break;
      case Kind::kInput:
        if (!Text(in, "label", &node->label, type) ||
            !Int(in, "maxLength", 1, kMaxInputLength, &node->max_length, type) ||
            !Text(in, "value", &node->text, type)) {
          return false;
        }
        if (Characters(node->text) > static_cast<std::size_t>(node->max_length)) {
          return Fail("input's value is longer than its maxLength");
        }
        break;
      case Kind::kList:
        if (!ParseList(in, node)) return false;
        break;
    }
    return true;
  }

  bool Number(const json& object, const char* key, double* out, std::string_view what,
              bool required) {
    const auto found = object.find(key);
    if (found == object.end()) {
      return !required || Fail(std::string(what) + " needs \"" + key + "\"");
    }
    if (!found->is_number() || !std::isfinite(found->get<double>())) {
      return Fail(std::string(what) + "'s " + key + " must be a number");
    }
    *out = found->get<double>();
    return true;
  }

  bool ParseSlider(const json& in, Node* node) {
    if (!Number(in, "min", &node->minimum, "slider", true) ||
        !Number(in, "max", &node->maximum, "slider", true) ||
        !Number(in, "step", &node->step, "slider", false) ||
        !Number(in, "value", &node->number, "slider", true)) {
      return false;
    }
    if (!(node->minimum < node->maximum)) return Fail("slider needs its min below max");
    if (in.contains("step")) {
      if (!(node->step > 0)) return Fail("slider's step must be above 0");
      if ((node->maximum - node->minimum) / node->step > kMaxSliderSteps) {
        return Fail("a slider has at most 10000 steps from min to max");
      }
    }
    if (node->number < node->minimum || node->number > node->maximum) {
      return Fail("slider's value must be from min to max");
    }
    return true;
  }

  bool ParseChoice(const json& in, Node* node) {
    const auto options = in.find("options");
    if (options == in.end() || !options->is_array() || options->empty() ||
        options->size() > kMaxChoiceOptions) {
      return Fail("choice needs 1 to 32 options, each {value, label}");
    }
    std::set<std::string> values;
    for (const json& option : *options) {
      if (!option.is_object()) return Fail("choice's options are each {value, label}");
      if (!Keys(option, "a choice option", {"value", "label"})) return false;
      ChoiceOption parsed;
      if (!Text(option, "value", &parsed.value, "a choice option", true) ||
          !Text(option, "label", &parsed.label, "a choice option", true)) {
        return false;
      }
      if (!values.insert(parsed.value).second) {
        return Fail("choice lists the value \"" + parsed.value + "\" twice");
      }
      node->options.push_back(std::move(parsed));
    }
    if (!Text(in, "value", &node->text, "choice", true)) return false;
    if (values.count(node->text) == 0) return Fail("choice's value must be one of its options");
    return true;
  }

  bool ParseList(const json& in, Node* node) {
    const auto items = in.find("items");
    if (items == in.end() || !items->is_array() || items->size() > kMaxListItems) {
      return Fail("list needs items: at most 64 items, each {id, text, detail}");
    }
    std::set<std::string> ids_seen;
    for (const json& item : *items) {
      if (!item.is_object()) return Fail("list's items are each {id, text, detail}");
      if (!Keys(item, "a list item", {"id", "text", "detail"})) return false;
      ListItem parsed;
      if (!Text(item, "id", &parsed.id, "a list item", true) ||
          !Text(item, "text", &parsed.text, "a list item", true) ||
          !Text(item, "detail", &parsed.detail, "a list item")) {
        return false;
      }
      if (parsed.id.empty() || parsed.id.size() > kMaxIdLength) {
        return Fail("a list item's id must be text of 1 to 64 characters");
      }
      if (!ids_seen.insert(parsed.id).second) {
        return Fail("list has the item id \"" + parsed.id + "\" twice");
      }
      node->items.push_back(std::move(parsed));
    }
    if (const auto selectable = in.find("selectable"); selectable != in.end()) {
      if (!selectable->is_boolean()) return Fail("list's selectable must be true or false");
      node->selectable = *selectable;
    }
    if (in.contains("value")) {
      if (!node->selectable) return Fail("list's value needs selectable: true");
      if (!Text(in, "value", &node->text, "list")) return false;
      if (!node->text.empty() && ids_seen.count(node->text) == 0) {
        return Fail("list's value must be one of its items' ids");
      }
    }
    return true;
  }

  std::optional<HudPanel> Panel(const json& params) {
    if (!params.is_object()) {
      Fail("give an object with a body");
      return std::nullopt;
    }
    // An interactive panel's place and title come from the manifest.
    if (interactive ? !Keys(params, "an interactive panel", {"opacity", "style", "body"})
                    : !Keys(params, "a HUD panel",
                            {"id", "anchor", "x", "y", "opacity", "titleBar", "style",
                             "body"})) {
      return std::nullopt;
    }
    HudPanel panel;
    panel.interactive = interactive;
    if (const auto anchor = params.find("anchor"); anchor != params.end()) {
      static const std::map<std::string, Anchor> anchors = {
          {"top-left", Anchor::kTopLeft},       {"top", Anchor::kTop},
          {"top-right", Anchor::kTopRight},     {"left", Anchor::kLeft},
          {"center", Anchor::kCenter},          {"right", Anchor::kRight},
          {"bottom-left", Anchor::kBottomLeft}, {"bottom", Anchor::kBottom},
          {"bottom-right", Anchor::kBottomRight}};
      const auto found = anchor->is_string() ? anchors.find(*anchor) : anchors.end();
      if (found == anchors.end()) {
        Fail("anchor must be top-left, top, top-right, left, center, right, "
             "bottom-left, bottom or bottom-right");
        return std::nullopt;
      }
      panel.placement.anchor = found->second;
    }
    const auto offset = [&](const char* key, int* pixels, std::optional<float>* percent) {
      const auto found = params.find(key);
      if (found == params.end() || !found->is_string()) {
        return Int(params, key, -kMaxCoordinate, kMaxCoordinate, pixels, "the panel");
      }
      float value = 0;
      if (!ParsePercent(found->get_ref<const std::string&>(), &value)) {
        Fail(std::string("the panel's ") + key +
             " must be pixels, such as 40, or a share of the screen from -100% to 100%, "
             "such as \"25%\"");
        return false;
      }
      *percent = value;
      return true;
    };
    if (!offset("x", &panel.placement.x, &panel.placement.x_percent) ||
        !offset("y", &panel.placement.y, &panel.placement.y_percent)) {
      return std::nullopt;
    }
    if (const auto opacity = params.find("opacity"); opacity != params.end()) {
      if (!opacity->is_number() || *opacity < 0 || *opacity > 1) {
        Fail("opacity must be a number from 0 to 1");
        return std::nullopt;
      }
      panel.opacity = *opacity;
    }
    if (const auto title = params.find("titleBar"); title != params.end()) {
      if (!title->is_boolean()) {
        Fail("titleBar must be true or false");
        return std::nullopt;
      }
      panel.title_bar = *title;
    }
    if (params.contains("style") && !ParseStyle(params["style"], &panel.style, "the panel")) {
      return std::nullopt;
    }
    const auto body = params.find("body");
    if (body == params.end()) {
      Fail("a panel needs a body");
      return std::nullopt;
    }
    if (!ParseNode(*body, 1, &panel.root)) return std::nullopt;
    panel.source = params;
    panel.source.erase("id");
    return panel;
  }
};

json* FindById(json& node, const std::string& id) {
  if (!node.is_object()) return nullptr;
  if (node.value("id", json()) == id) return &node;
  if (const auto children = node.find("children");
      children != node.end() && children->is_array()) {
    for (json& child : *children) {
      if (json* found = FindById(child, id)) return found;
    }
  }
  return nullptr;
}

}

std::optional<HudPanel> ParseHudPanel(const json& params, std::string* error) {
  Parser parser;
  parser.error = error;
  return parser.Panel(params);
}

std::optional<HudPanel> ParseInteractivePanel(const json& params, std::string* error) {
  Parser parser;
  parser.error = error;
  parser.interactive = true;
  return parser.Panel(params);
}

bool UpdateHudPanel(HudPanel* panel, const json& params, std::string* error) {
  if (!params.is_object()) {
    *error = "panel: give an object";
    return false;
  }
  json next = panel->source;
  for (const auto& [key, value] : params.items()) {
    if (key == "id") continue;
    if (key == "nodes") {
      if (!value.is_object()) {
        *error = "panel: nodes maps node ids to their changes";
        return false;
      }
      for (const auto& [id, change] : value.items()) {
        json* target = next.contains("body") ? FindById(next["body"], id) : nullptr;
        if (target == nullptr) {
          *error = "panel: there is no node with the id \"" + id + "\"";
          return false;
        }
        if (!change.is_object()) {
          *error = "panel: the change to \"" + id + "\" must be an object";
          return false;
        }
        for (const auto& [prop, prop_value] : change.items()) {
          if (prop_value.is_null()) target->erase(prop);
          else (*target)[prop] = prop_value;
        }
      }
      continue;
    }
    if (key != "body" && key != "anchor" && key != "x" && key != "y" && key != "opacity" &&
        key != "titleBar" && key != "style") {
      *error = "panel: an update has no \"" + key + "\"";
      return false;
    }
    next[key] = value;
  }
  auto parsed = panel->interactive ? ParseInteractivePanel(next, error)
                                   : ParseHudPanel(next, error);
  if (!parsed) return false;
  *panel = std::move(*parsed);
  return true;
}

}
