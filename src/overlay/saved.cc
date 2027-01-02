#include "overlay/saved.h"

#include <algorithm>
#include <cmath>
#include <string_view>
#include <utility>

#include "runtime/json_file.h"

namespace nightcap::overlay {
namespace {

using json = nlohmann::json;

constexpr std::array<std::string_view, kItemCount> kItemNames = {
    "location", "stats", "keys"};
constexpr std::array<std::string_view, 3> kEdgeNames = {"near", "middle",
                                                        "far"};
constexpr float kFarthest = 20'000.0F;

std::optional<Edge> ReadEdge(const json& entry, const char* key) {
  const auto found = entry.find(key);
  if (found == entry.end() || !found->is_string()) return std::nullopt;
  const auto name = std::find(kEdgeNames.begin(), kEdgeNames.end(),
                              found->get<std::string>());
  if (name == kEdgeNames.end()) return std::nullopt;
  return static_cast<Edge>(name - kEdgeNames.begin());
}

std::optional<float> ReadNumber(const json& entry, const char* key) {
  const auto found = entry.find(key);
  if (found == entry.end() || !found->is_number()) return std::nullopt;
  const float number = found->get<float>();
  if (!std::isfinite(number) || std::abs(number) > kFarthest)
    return std::nullopt;
  return number;
}

std::optional<Spot> ReadSpot(const json& entry) {
  const std::optional<Edge> x_edge = ReadEdge(entry, "x_edge"),
                            y_edge = ReadEdge(entry, "y_edge");
  const std::optional<float> x = ReadNumber(entry, "x"),
                             y = ReadNumber(entry, "y");
  const auto base = entry.find("base");
  if (!x_edge || !y_edge || !x || !y || base == entry.end() ||
      !base->is_string())
    return std::nullopt;
  return Spot{*x_edge, *x, *y_edge, *y, base->get<std::string>()};
}

Style ReadStyle(const json& entry) {
  Style style;
  style.size = ReadNumber(entry, "size").value_or(style.size);
  style.opacity = ReadNumber(entry, "opacity").value_or(style.opacity);
  return Stepped(style);
}

}  // namespace

Style Stepped(Style style) {
  const auto step = [](float value) {
    return std::round(value * 20.0F) / 20.0F;
  };
  style.size = std::clamp(step(style.size), kSmallestSize, kLargestSize);
  style.opacity = std::clamp(step(style.opacity), 0.0F, 1.0F);
  return style;
}

std::optional<Saved> Load(const std::filesystem::path& file,
                          std::string* error) {
  using mocktail::runtime::JsonFileStatus;
  const mocktail::runtime::JsonFileReadResult read =
      mocktail::runtime::ReadJsonObjectFile(file, "overlay places");
  if (read.status == JsonFileStatus::kInvalid) {
    *error = read.error;
    return std::nullopt;
  }
  Saved saved;
  if (read.status == JsonFileStatus::kMissing) return saved;
  const json& root = read.value;
  for (std::size_t i = 0; i < kItemCount; ++i) {
    const auto entry = root.find(std::string(kItemNames[i]));
    if (entry == root.end() || !entry->is_object()) continue;
    saved.spots[i] = ReadSpot(*entry);
    saved.styles[i] = ReadStyle(*entry);
    if (const auto parts = entry->find("parts");
        parts != entry->end() && parts->is_number_unsigned()) {
      saved.parts[i] = parts->get<std::uint32_t>();
    }
  }
  return saved;
}

bool Save(const std::filesystem::path& file, const Saved& saved,
          std::string* error) {
  json root = json::object();
  for (std::size_t i = 0; i < kItemCount; ++i) {
    json entry = json::object();
    if (const std::optional<Spot>& spot = saved.spots[i]) {
      entry["x_edge"] = kEdgeNames[static_cast<std::size_t>(spot->x_edge)];
      entry["x"] = spot->x;
      entry["y_edge"] = kEdgeNames[static_cast<std::size_t>(spot->y_edge)];
      entry["y"] = spot->y;
      entry["base"] = spot->base;
    }
    if (const Style& style = saved.styles[i]; style != Style{}) {
      entry["size"] = style.size;
      entry["opacity"] = style.opacity;
    }
    if (saved.parts[i] != 0) entry["parts"] = saved.parts[i];
    if (!entry.empty()) root[std::string(kItemNames[i])] = std::move(entry);
  }
  return mocktail::runtime::WriteFileAtomically(
      file, root.dump(2) + "\n",
      {"overlay places", "overlay places file", ".overlays."}, error);
}

}  // namespace nightcap::overlay
