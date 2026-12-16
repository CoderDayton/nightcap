#include "plugins/launch_layers.h"

#include <algorithm>
#include <cctype>
#include <cstdint>

#include "plugins/capability.h"
#include "plugins/core/files.h"
#include "plugins/manifest.h"
#include "plugins/state_store.h"

namespace nightcap::plugins {
namespace {

constexpr std::size_t kMaxFlagName = 128;
constexpr std::size_t kMaxFlagValue = 1024;

using Layer = std::map<std::string, std::string>;

// Nothing when the file is missing. On a bad file, `error` says why.
std::optional<Layer> ReadLayer(const std::filesystem::path& path, std::string* error) {
  const files::ReadResult read = files::ReadRegularFile(path, kMaxFlagLayerBytes);
  if (read.status == files::ReadStatus::kMissing) return Layer{};
  if (read.status != files::ReadStatus::kOk) {
    *error = read.error;
    return std::nullopt;
  }
  const auto parsed = nlohmann::json::parse(read.contents, nullptr, false);
  if (!parsed.is_object()) {
    *error = "must be one JSON object of flag names and values";
    return std::nullopt;
  }
  if (parsed.size() > kMaxFlagsPerLayer) {
    *error = "has over " + std::to_string(kMaxFlagsPerLayer) + " flags";
    return std::nullopt;
  }
  Layer layer;
  for (const auto& [name, value] : parsed.items()) {
    if (!IsFlagName(name)) {
      *error = "\"" + name + "\" is not a flag name";
      return std::nullopt;
    }
    auto text = FlagValueText(value);
    if (!text) {
      *error = name + " must be text, true or false, or a whole number";
      return std::nullopt;
    }
    layer.emplace(name, std::move(*text));
  }
  return layer;
}

}

bool IsFlagName(std::string_view name) {
  return !name.empty() && name.size() <= kMaxFlagName &&
         std::all_of(name.begin(), name.end(), [](char c) {
           return std::isalnum(static_cast<unsigned char>(c)) || c == '_';
         });
}

std::optional<std::string> FlagValueText(const nlohmann::json& value) {
  if (value.is_boolean()) return value.get<bool>() ? "True" : "False";
  if (value.is_number_unsigned()) return std::to_string(value.get<std::uint64_t>());
  if (value.is_number_integer()) return std::to_string(value.get<std::int64_t>());
  if (!value.is_string()) return std::nullopt;
  const auto& text = value.get_ref<const std::string&>();
  if (text.size() > kMaxFlagValue || !IsPlainText(text)) return std::nullopt;
  return text;
}

PluginFlags ResolvePluginFlags(const std::filesystem::path& plugins_dir) {
  PluginFlags result;
  const LoadedState state = LoadState(plugins_dir / "state.json");
  if (state.status == StateStatus::kUnreadable) {
    result.notes.push_back("state.json is unreadable, so no plugin flags apply: " +
                           state.error);
    return result;
  }
  // PluginStates is ordered by id: later plugins sit higher.
  for (const auto& [id, plugin] : state.plugins) {
    if (!plugin.enabled) continue;
    // As the host: a linked plugin folder doesn't run, so its flags don't apply.
    std::error_code type_error;
    if (std::filesystem::is_symlink(plugins_dir / id, type_error)) {
      result.notes.push_back(id + ": its flags don't apply: its folder is a link");
      continue;
    }
    const ManifestResult manifest = LoadManifest(plugins_dir / id);
    if (!manifest.manifest) {
      result.notes.push_back(id + ": its flags don't apply: " + manifest.error);
      continue;
    }
    Layer own;
    const auto add = [&](const std::filesystem::path& path, const std::string& label) {
      std::string error;
      auto layer = ReadLayer(path, &error);
      if (!layer) {
        result.notes.push_back(id + ": " + label + " is skipped: " + error);
        return;
      }
      for (auto& [name, value] : *layer) own[name] = std::move(value);
    };
    add(plugins_dir / id / "flags.json", "flags.json");
    // Must match FindPlugins in host.cc, or a stale grant outlives the manifest.
    const auto& asked = manifest.manifest->capabilities;
    if (plugin.granted.count(Capability::kFlagsWrite) != 0 &&
        std::find(asked.begin(), asked.end(), Capability::kFlagsWrite) != asked.end()) {
      add(plugins_dir / "flags" / (id + ".json"), "flags/" + id + ".json");
    }
    for (auto& [name, value] : own) {
      const auto found = result.flags.find(name);
      if (found != result.flags.end() && found->second.value != value) {
        result.notes.push_back(name + ": " + found->second.plugin + " sets " +
                               found->second.value + ", " + id + " sets " + value +
                               "; " + id + "'s applies");
      }
      result.flags[name] = {std::move(value), id};
    }
  }
  return result;
}

MergedFlags MergePluginFlags(const nlohmann::json& fixed, const nlohmann::json& user,
                             const PluginFlags& plugins) {
  MergedFlags merged;
  merged.notes = plugins.notes;
  merged.values = nlohmann::json::object();
  merged.sources = nlohmann::json::object();
  for (const auto& [layer, source] : {std::pair{&user, "user"}, std::pair{&fixed, "nightcap"}}) {
    if (!layer->is_object()) continue;
    for (const auto& item : layer->items()) {
      merged.values[item.key()] = item.value();
      merged.sources[item.key()] = source;
    }
  }
  for (const auto& [name, flag] : plugins.flags) {
    const auto source = merged.sources.find(name);
    if (source != merged.sources.end()) {
      merged.notes.push_back(*source == "user"
                                 ? "your " + name + " replaces " + flag.plugin + "'s " +
                                       flag.value
                                 : "Nightcap keeps " + name + "; " + flag.plugin +
                                       "'s value doesn't apply");
      continue;
    }
    merged.values[name] = flag.value;
    merged.sources[name] = "plugin:" + flag.plugin;
  }
  return merged;
}

nlohmann::json AddedFlags(const nlohmann::json& before, const nlohmann::json& after) {
  nlohmann::json added = nlohmann::json::object();
  if (!after.is_object()) return added;
  for (const auto& [name, value] : after.items()) {
    const auto old = before.is_object() ? before.find(name) : before.end();
    if (!before.is_object() || old == before.end() || *old != value) added[name] = value;
  }
  return added;
}

nlohmann::json AppliedFlags(std::string_view final_json, std::string_view sources_json) {
  nlohmann::json applied = nlohmann::json::object();
  const auto values = nlohmann::json::parse(final_json, nullptr, false, true);
  if (!values.is_object()) return applied;
  auto sources = nlohmann::json::parse(sources_json, nullptr, false);
  if (!sources.is_object()) sources = nlohmann::json::object();
  for (const auto& [name, value] : values.items()) {
    const auto source = sources.find(name);
    applied[name] = {{"value", value},
                     {"source", source != sources.end() && source->is_string()
                                    ? *source
                                    : nlohmann::json("nightcap")}};
  }
  return applied;
}

}
