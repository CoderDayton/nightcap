#include "update/roblox_update_offer.h"

#include <cstdlib>
#include <nlohmann/json.hpp>
#include <optional>

#include "compat/guest_abi.h"
#include "update/compatibility_catalog.h"
#include "update/state_file.h"

namespace mocktail::update {
namespace {

struct Version {
  std::string name;
  std::uint64_t code = 0;
};

const nlohmann::json& Field(const nlohmann::json& object, const char* key) {
  static const nlohmann::json kNull;
  if (!object.is_object()) return kNull;
  const auto found = object.find(key);
  return found == object.end() ? kNull : *found;
}

Version ReadVersion(const nlohmann::json& object) {
  const nlohmann::json& name = Field(object, "version_name");
  const nlohmann::json& code = Field(object, "version_code");
  if (!name.is_string() || !code.is_number_unsigned()) return {};
  return {name.get<std::string>(), code.get<std::uint64_t>()};
}

std::uint64_t ArchiveBytes(const std::filesystem::path& catalog,
                           std::uint64_t version_code) {
  std::string error;
  const nlohmann::json document = ReadCompatibilityCatalog(catalog, &error);
  if (document.is_null()) return 0;
  for (const nlohmann::json& entry : document["profiles"]) {
    const nlohmann::json& abi = Field(entry, "abi");
    const bool guest_abi = abi.is_null()
                               ? std::string_view("x86_64") == compat::kGuestAbi
                               : abi.is_string() &&
                                     abi.get_ref<const std::string&>() ==
                                         compat::kGuestAbi;
    if (ReadVersion(entry).code != version_code || !guest_abi) continue;
    const nlohmann::json& archives = Field(entry, "archives");
    if (!archives.is_array()) return 0;
    std::uint64_t total = 0;
    for (const nlohmann::json& archive : archives) {
      const nlohmann::json& size = Field(archive, "size");
      if (!size.is_number_unsigned()) return 0;
      total += size.get<std::uint64_t>();
    }
    return total;
  }
  return 0;
}

}  // namespace

std::filesystem::path RobloxCatalogPath(const std::filesystem::path& executable,
                                        const std::filesystem::path& fallback) {
  for (const char* name :
       {"MOCKTAIL_UPDATE_COMPATIBILITY_PATH", "MOCKTAIL_COMPATIBILITY_MANIFEST"}) {
    if (const char* value = std::getenv(name); value != nullptr && value[0] != '\0') {
      return value;
    }
  }
  const std::filesystem::path directory = executable.parent_path();
  const std::filesystem::path parent = directory.parent_path();
  const bool private_binary =
      directory.filename() == "mocktail" &&
      (parent.filename() == "lib" || parent.filename() == "lib64" ||
       parent.filename() == "libexec");
  const std::filesystem::path prefix = private_binary ? parent.parent_path() : parent;
  for (const auto& metadata : {prefix / "share/mocktail/metadata", prefix / "metadata"}) {
    const std::filesystem::path candidate = metadata / "roblox_compatibility.json";
    std::error_code error;
    if (std::filesystem::is_regular_file(candidate, error)) return candidate;
  }
  return fallback;
}

RobloxUpdateOffer ReadRobloxUpdateOffer(const std::filesystem::path& data_root,
                                        const std::filesystem::path& catalog,
                                        std::string_view runtime_build_id,
                                        std::string_view checked_name,
                                        std::uint64_t checked_code) {
  RobloxUpdateOffer offer;
  const Version installed = ReadVersion(ReadStateFile(data_root / "current.json"));
  offer.installed_name = installed.name;
  offer.installed_code = installed.code;
  const CompatibilityCatalogResult supported = LoadCompatibilityCatalog(catalog);
  const std::optional<SupportedPayloadProfile> pinned =
      supported ? PreferredSupportedProfile(supported.profiles) : std::nullopt;
  if (installed.code == 0) {
    if (pinned) offer.download_bytes = ArchiveBytes(catalog, pinned->version_code);
    return offer;
  }
  const nlohmann::json state = ReadStateFile(data_root / "update.json");
  Version newest;
  for (const Version& known :
       {ReadVersion(Field(state, "latest_seen")),
        ReadVersion(Field(state, "latest_downloaded")),
        Version{std::string(checked_name), checked_code},
        pinned ? Version{pinned->version_name, pinned->version_code} : Version{}}) {
    if (known.code > newest.code) newest = known;
  }
  if (newest.code <= installed.code) return offer;
  const nlohmann::json& rejected = Field(state, "latest_rejected");
  const nlohmann::json& rejected_runtime = Field(rejected, "runtime_build_id");
  if (!runtime_build_id.empty() && rejected_runtime.is_string() &&
      rejected_runtime.get_ref<const std::string&>() == runtime_build_id &&
      ReadVersion(rejected).code >= newest.code) {
    return offer;
  }
  offer.newer_name = newest.name;
  offer.newer_code = newest.code;
  return offer;
}

}  // namespace mocktail::update
