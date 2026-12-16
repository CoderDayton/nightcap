#ifndef MOCKTAIL_UPDATE_NIGHTCAP_RELEASE_H_
#define MOCKTAIL_UPDATE_NIGHTCAP_RELEASE_H_

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "update/nightcap_install_method.h"

namespace mocktail::update {

inline constexpr char kReleaseDownloadPrefix[] =
    "https://github.com/CoderDayton/nightcap/releases/download/";
inline constexpr char kSumsAsset[] = "SHA256SUMS";
inline constexpr char kSumsSignatureAsset[] = "SHA256SUMS.sig";

struct ReleaseAsset {
  std::string name;
  std::string url;
  std::uint64_t size = 0;
};

struct NightcapRelease {
  std::string version;
  std::string page;
  std::vector<ReleaseAsset> assets;

  const ReleaseAsset* Find(std::string_view name) const;
};

// Refuses drafts, prereleases, non-vX.Y.Z tags and assets off the tag's path.
std::optional<NightcapRelease> ParseLatestRelease(std::string_view body,
                                                  std::string* error = nullptr);

std::optional<int> CompareVersions(std::string_view a, std::string_view b);

std::optional<std::string> AssetNameFor(const InstallMethod& method,
                                        std::string_view version);

// `sha256sum` output: "<64 hex>  <name>" lines, hashes lowercased.
std::optional<std::map<std::string, std::string>> ParseSums(
    std::string_view text, std::string* error = nullptr);

// `signature` is the raw 64 bytes `openssl pkeyutl -sign -rawin` writes.
bool VerifyEd25519(std::string_view message, std::string_view signature,
                   std::string_view public_key_pem,
                   std::string* error = nullptr);

}  // namespace mocktail::update

#endif  // MOCKTAIL_UPDATE_NIGHTCAP_RELEASE_H_
