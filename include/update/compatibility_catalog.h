#ifndef MOCKTAIL_UPDATE_COMPATIBILITY_CATALOG_H_
#define MOCKTAIL_UPDATE_COMPATIBILITY_CATALOG_H_

#include <cstdint>
#include <filesystem>
#include <nlohmann/json_fwd.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace mocktail::update {

struct SupportedPayloadProfile {
  std::string version_name;
  std::uint64_t version_code = 0;
  std::string elf_build_id;
};

struct CompatibilityCatalogResult {
  std::vector<SupportedPayloadProfile> profiles;
  std::string error;

  explicit operator bool() const { return error.empty(); }
};

// The whole catalog document. Every reader goes through this, so the size
// bound and schema check are the same everywhere. Null on failure, with
// `error` set.
nlohmann::json ReadCompatibilityCatalog(const std::filesystem::path& path,
                                        std::string* error);

CompatibilityCatalogResult LoadCompatibilityCatalog(
    const std::filesystem::path& path);

std::optional<SupportedPayloadProfile> PreferredSupportedProfile(
    const std::vector<SupportedPayloadProfile>& profiles);

std::optional<SupportedPayloadProfile> FindSupportedProfile(
    const std::vector<SupportedPayloadProfile>& profiles,
    std::string_view version_name, std::uint64_t version_code = 0);

struct CatalogReference {
  SupportedPayloadProfile profile;
  std::string payload_id;
  // JSON text of the HostAbi sidecar the deriver reads.
  std::string sidecar;
};

// Every entry for this guest ABI that carries a derivation reference. A
// malformed one is skipped and named in `error`.
std::vector<CatalogReference> LoadCatalogReferences(
    const std::filesystem::path& catalog, std::string* error);

}  // namespace mocktail::update

#endif  // MOCKTAIL_UPDATE_COMPATIBILITY_CATALOG_H_
