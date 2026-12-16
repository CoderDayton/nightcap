#include "update/compatibility_catalog.h"

#define JSON_NOEXCEPTION 1
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cerrno>
#include <nlohmann/json.hpp>
#include <string>
#include <string_view>

#include "compat/guest_abi.h"

namespace mocktail::update {
namespace {

constexpr std::size_t kMaximumManifestBytes = 4U * 1024U * 1024U;

bool LowerBuildId(std::string_view value) {
  if (value.size() != 40) {
    return false;
  }
  return std::all_of(value.begin(), value.end(), [](unsigned char character) {
    return std::isdigit(character) || (character >= 'a' && character <= 'f');
  });
}

bool ReadManifest(const std::filesystem::path& path, std::string* contents,
                  std::string* error) {
  const int descriptor = open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
  if (descriptor < 0) {
    *error = "compatibility manifest is unavailable: " + path.string();
    return false;
  }
  struct stat metadata = {};
  if (fstat(descriptor, &metadata) != 0 || !S_ISREG(metadata.st_mode) ||
      metadata.st_size < 0 ||
      static_cast<std::uintmax_t>(metadata.st_size) > kMaximumManifestBytes) {
    close(descriptor);
    *error = "compatibility manifest is not a bounded regular file";
    return false;
  }
  contents->clear();
  std::array<char, 16U * 1024U> buffer{};
  while (true) {
    const ssize_t bytes = read(descriptor, buffer.data(), buffer.size());
    if (bytes == 0) break;
    if (bytes < 0) {
      if (errno == EINTR) continue;
      close(descriptor);
      *error = "cannot read compatibility manifest";
      return false;
    }
    contents->append(buffer.data(), static_cast<std::size_t>(bytes));
  }
  close(descriptor);
  return true;
}

}  // namespace

nlohmann::json ReadCompatibilityCatalog(const std::filesystem::path& path,
                                        std::string* error) {
  std::string contents;
  if (!ReadManifest(path, &contents, error)) return nullptr;
  nlohmann::json document =
      nlohmann::json::parse(contents, nullptr, false, true);
  if (document.is_discarded() || !document.is_object() ||
      !document.contains("schema_version") ||
      !document["schema_version"].is_number_integer() ||
      document["schema_version"] != 1 || !document.contains("profiles") ||
      !document["profiles"].is_array()) {
    *error = "compatibility manifest has an unsupported schema";
    return nullptr;
  }
  return document;
}

CompatibilityCatalogResult LoadCompatibilityCatalog(
    const std::filesystem::path& path) {
  CompatibilityCatalogResult result;
  const nlohmann::json document = ReadCompatibilityCatalog(path, &result.error);
  if (document.is_null()) return result;
  for (const nlohmann::json& profile : document["profiles"]) {
    if (!profile.is_object()) continue;
    if ((profile.contains("status") && !profile["status"].is_string()) ||
        (profile.contains("default_allowed") &&
         !profile["default_allowed"].is_boolean()) ||
        (profile.contains("allow_legacy_binary_patches") &&
         !profile["allow_legacy_binary_patches"].is_boolean())) {
      result.error = "compatibility profile flags have invalid types";
      return result;
    }
    if (profile.value("status", "") != "supported" ||
        !profile.value("default_allowed", false) ||
        profile.value("allow_legacy_binary_patches", true)) {
      continue;
    }
    const auto declared_abi = profile.find("abi");
    if (declared_abi != profile.end() && !declared_abi->is_string()) {
      result.error = "supported compatibility profile is incomplete";
      return result;
    }
    const std::string_view profile_abi =
        declared_abi == profile.end()
            ? std::string_view("x86_64")
            : std::string_view(declared_abi->get_ref<const std::string&>());
    if (profile_abi != compat::kGuestAbi) continue;
    if (!profile.contains("version_name") ||
        !profile["version_name"].is_string() ||
        !profile.contains("version_code") ||
        !profile["version_code"].is_number_unsigned() ||
        !profile.contains("elf_build_id") ||
        !profile["elf_build_id"].is_string()) {
      result.error = "supported compatibility profile is incomplete";
      return result;
    }
    SupportedPayloadProfile supported;
    supported.version_name = profile["version_name"].get<std::string>();
    supported.version_code = profile["version_code"].get<std::uint64_t>();
    supported.elf_build_id = profile["elf_build_id"].get<std::string>();
    std::transform(supported.elf_build_id.begin(), supported.elf_build_id.end(),
                   supported.elf_build_id.begin(), [](unsigned char value) {
                     return static_cast<char>(std::tolower(value));
                   });
    if (supported.version_name.empty() || supported.version_code == 0 ||
        !LowerBuildId(supported.elf_build_id)) {
      result.error = "supported compatibility profile has invalid identity";
      return result;
    }
    result.profiles.push_back(std::move(supported));
  }
  if (result.profiles.empty()) {
    result.error = "compatibility manifest has no default-supported payload";
  }
  return result;
}

std::optional<SupportedPayloadProfile> PreferredSupportedProfile(
    const std::vector<SupportedPayloadProfile>& profiles) {
  if (profiles.empty()) return std::nullopt;
  return *std::max_element(profiles.begin(), profiles.end(),
                           [](const auto& left, const auto& right) {
                             return left.version_code < right.version_code;
                           });
}

std::optional<SupportedPayloadProfile> FindSupportedProfile(
    const std::vector<SupportedPayloadProfile>& profiles,
    std::string_view version_name, std::uint64_t version_code) {
  const auto found =
      std::find_if(profiles.begin(), profiles.end(), [&](const auto& profile) {
        return profile.version_name == version_name &&
               (version_code == 0 || profile.version_code == version_code);
      });
  return found == profiles.end()
             ? std::nullopt
             : std::optional<SupportedPayloadProfile>(*found);
}

std::vector<CatalogReference> LoadCatalogReferences(
    const std::filesystem::path& catalog, std::string* error) {
  std::vector<CatalogReference> references;
  error->clear();
  const nlohmann::json document = ReadCompatibilityCatalog(catalog, error);
  if (document.is_null()) return references;
  for (const auto& entry : document["profiles"]) {
    if (!entry.is_object() || !entry.contains("host_abi_reference") ||
        entry.value("abi", std::string("x86_64")) != compat::kGuestAbi) {
      continue;
    }
    const auto& reference = entry["host_abi_reference"];
    if (!reference.is_object() || !entry.contains("host_abi_profile") ||
        !entry["host_abi_profile"].is_object() ||
        !entry.contains("version_name") || !entry["version_name"].is_string() ||
        !entry.contains("elf_build_id") || !entry["elf_build_id"].is_string() ||
        !LowerBuildId(entry["elf_build_id"].get<std::string>()) ||
        !entry.contains("version_code") ||
        !entry["version_code"].is_number_unsigned()) {
      *error += (error->empty() ? "" : "; ") +
                std::string("invalid host_abi_reference for ") +
                entry.value("version_name", "?") + " (" +
                (entry.contains("version_code") ? entry["version_code"].dump()
                                                : "?") +
                ")";
      continue;
    }
    CatalogReference parsed;
    parsed.profile.version_name = entry["version_name"].get<std::string>();
    parsed.profile.version_code = entry["version_code"].get<std::uint64_t>();
    parsed.profile.elf_build_id = entry["elf_build_id"].get<std::string>();
    parsed.payload_id = std::to_string(parsed.profile.version_code) + "-" +
                        parsed.profile.elf_build_id;
    nlohmann::json sidecar = reference;
    sidecar["schema_version"] = 1;
    sidecar["elf_build_id"] = parsed.profile.elf_build_id;
    sidecar["payload_id"] = parsed.payload_id;
    sidecar["payload_path"] = "payloads/" + parsed.payload_id;
    sidecar["profile"] = entry["host_abi_profile"];
    parsed.sidecar = sidecar.dump(2) + "\n";
    references.push_back(std::move(parsed));
  }
  return references;
}

}  // namespace mocktail::update
