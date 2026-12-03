#ifndef NIGHTCAP_PLUGINS_LAUNCH_LAYERS_H_
#define NIGHTCAP_PLUGINS_LAUNCH_LAYERS_H_

#include <cstddef>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json.hpp>

// What enabled plugins change at launch, read before the engine starts. No
// helper runs for this: installing and enabling a plugin is the consent.
namespace nightcap::plugins {

inline constexpr std::size_t kMaxFlagLayerBytes = 256 * 1024;
inline constexpr std::size_t kMaxFlagsPerLayer = 1024;

// Letters, digits and underscores, 1 to 128 of them.
bool IsFlagName(std::string_view name);
// The text Roblox reads, as for fflags.json: booleans as True/False. Nothing
// for other types, or for text over 1 KiB or with control characters.
std::optional<std::string> FlagValueText(const nlohmann::json& value);

struct PluginFlag {
  std::string value;
  std::string plugin;
};

struct PluginFlags {
  std::map<std::string, PluginFlag> flags;
  std::vector<std::string> notes;
};

// Enabled plugins in id order, lowest first. Each gives its shipped
// flags.json, then, while it holds flags.write, plugins/flags/<id>.json. A
// layer that can't be read is skipped whole and named in `notes`.
PluginFlags ResolvePluginFlags(const std::filesystem::path& plugins_dir);

struct MergedFlags {
  nlohmann::json values;
  nlohmann::json sources;
  std::vector<std::string> notes;
};

// `fixed`: flags Nightcap needs, such as a proxy's, which nothing may change.
// `user`: the user's own. Both are objects of text values, and both win.
MergedFlags MergePluginFlags(const nlohmann::json& fixed, const nlohmann::json& user,
                             const PluginFlags& plugins);

// The flags in `after` that are new or changed since `before`.
nlohmann::json AddedFlags(const nlohmann::json& before, const nlohmann::json& after);

nlohmann::json AppliedFlags(std::string_view final_json, std::string_view sources_json);

}

#endif
