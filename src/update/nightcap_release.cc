#include "update/nightcap_release.h"

#include <openssl/evp.h>
#include <openssl/pem.h>

#include <array>
#include <charconv>
#include <memory>
#include <nlohmann/json.hpp>

namespace mocktail::update {
namespace {

constexpr char kDownloadPrefix[] =
    "https://github.com/CoderDayton/nightcap/releases/download/";

bool Fail(std::string* error, std::string message) {
  if (error != nullptr) *error = std::move(message);
  return false;
}

std::optional<std::array<unsigned long, 3>> ParseVersion(std::string_view text) {
  std::array<unsigned long, 3> parts{};
  for (std::size_t i = 0; i < parts.size(); ++i) {
    const char* begin = text.data();
    const char* end = text.data() + text.size();
    const auto [next, failure] = std::from_chars(begin, end, parts[i]);
    if (failure != std::errc() || next == begin || next - begin > 6) {
      return std::nullopt;
    }
    text.remove_prefix(static_cast<std::size_t>(next - begin));
    if (i + 1 < parts.size()) {
      if (text.empty() || text.front() != '.') return std::nullopt;
      text.remove_prefix(1);
    }
  }
  if (!text.empty()) return std::nullopt;
  return parts;
}

// nlohmann's value() throws when the key holds another type.
bool TrueFlag(const nlohmann::json& object, const char* key) {
  const auto it = object.find(key);
  return it != object.end() && !it->is_null() &&
         !(it->is_boolean() && !it->get<bool>());
}

std::string TextOf(const nlohmann::json& object, const char* key) {
  const auto it = object.find(key);
  return it != object.end() && it->is_string() ? it->get<std::string>()
                                               : std::string();
}

bool PlainName(std::string_view name) {
  if (name.empty() || name.size() > 128 || name.front() == '.') return false;
  for (const char c : name) {
    const bool ok = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') ||
                    (c >= 'A' && c <= 'Z') || c == '.' || c == '_' ||
                    c == '-' || c == '+';
    if (!ok) return false;
  }
  return true;
}

std::optional<std::string> LowerHex64(std::string_view text) {
  if (text.size() != 64) return std::nullopt;
  std::string lower(text);
  for (char& c : lower) {
    if (c >= 'A' && c <= 'F') c = static_cast<char>(c - 'A' + 'a');
    if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) {
      return std::nullopt;
    }
  }
  return lower;
}

}  // namespace

const ReleaseAsset* NightcapRelease::Find(std::string_view name) const {
  for (const ReleaseAsset& asset : assets) {
    if (asset.name == name) return &asset;
  }
  return nullptr;
}

std::optional<NightcapRelease> ParseLatestRelease(std::string_view body,
                                                  std::string* error) {
  const nlohmann::json json =
      nlohmann::json::parse(body.begin(), body.end(), nullptr, false);
  if (!json.is_object()) {
    Fail(error, "GitHub returned no usable release");
    return std::nullopt;
  }
  if (TrueFlag(json, "draft") || TrueFlag(json, "prerelease")) {
    Fail(error, "the latest release is not final");
    return std::nullopt;
  }
  const std::string tag = TextOf(json, "tag_name");
  if (tag.size() < 2 || tag.front() != 'v' ||
      !ParseVersion(std::string_view(tag).substr(1))) {
    Fail(error, "the latest release tag " + tag + " is not vX.Y.Z");
    return std::nullopt;
  }
  NightcapRelease release;
  release.version = tag.substr(1);
  release.page = TextOf(json, "html_url");
  const auto assets = json.find("assets");
  if (assets == json.end() || !assets->is_array()) {
    Fail(error, "the latest release lists no files");
    return std::nullopt;
  }
  const std::string prefix = std::string(kDownloadPrefix) + tag + "/";
  for (const nlohmann::json& item : *assets) {
    if (!item.is_object()) {
      Fail(error, "the latest release lists a malformed file");
      return std::nullopt;
    }
    ReleaseAsset asset;
    asset.name = TextOf(item, "name");
    asset.url = TextOf(item, "browser_download_url");
    const auto size = item.find("size");
    if (!PlainName(asset.name) || asset.url != prefix + asset.name ||
        size == item.end() || !size->is_number_unsigned()) {
      Fail(error, "the latest release lists an unexpected file " + asset.name);
      return std::nullopt;
    }
    asset.size = size->get<std::uint64_t>();
    release.assets.push_back(std::move(asset));
  }
  return release;
}

std::optional<int> CompareVersions(std::string_view a, std::string_view b) {
  const auto left = ParseVersion(a);
  const auto right = ParseVersion(b);
  if (!left || !right) return std::nullopt;
  return *left < *right ? -1 : (*left > *right ? 1 : 0);
}

std::optional<std::string> AssetNameFor(const InstallMethod& method,
                                        std::string_view version) {
  const std::string v(version);
  switch (method.kind) {
    case InstallKind::kAppImage:
      return "Nightcap-x86_64.AppImage";
    case InstallKind::kDeb:
      return "nightcap_" + v + "_amd64.deb";
    case InstallKind::kRpm:
      if (method.distro_version.empty() || !PlainName(method.distro_version)) {
        return std::nullopt;
      }
      return "nightcap-" + v + "-1.fc" + method.distro_version + ".x86_64.rpm";
    case InstallKind::kArch:
    case InstallKind::kFlatpak:
    case InstallKind::kNix:
    case InstallKind::kSource:
      return std::nullopt;
  }
  return std::nullopt;
}

std::optional<std::map<std::string, std::string>> ParseSums(
    std::string_view text, std::string* error) {
  std::map<std::string, std::string> sums;
  while (!text.empty()) {
    const std::size_t end = text.find('\n');
    const std::string_view line = text.substr(0, end);
    text.remove_prefix(end == std::string_view::npos ? text.size() : end + 1);
    if (line.empty()) continue;
    const auto hash = line.size() >= 67 ? LowerHex64(line.substr(0, 64))
                                        : std::nullopt;
    if (!hash || line[64] != ' ' || (line[65] != ' ' && line[65] != '*')) {
      Fail(error, "SHA256SUMS has a malformed line");
      return std::nullopt;
    }
    const std::string name(line.substr(66));
    if (!PlainName(name)) {
      Fail(error, "SHA256SUMS names an unexpected file " + name);
      return std::nullopt;
    }
    if (!sums.emplace(name, *hash).second) {
      Fail(error, "SHA256SUMS lists " + name + " twice");
      return std::nullopt;
    }
  }
  return sums;
}

bool VerifyEd25519(std::string_view message, std::string_view signature,
                   std::string_view public_key_pem, std::string* error) {
  if (signature.size() != 64) {
    return Fail(error, "the release signature is not 64 bytes");
  }
  std::unique_ptr<BIO, decltype(&BIO_free)> bio(
      BIO_new_mem_buf(public_key_pem.data(),
                      static_cast<int>(public_key_pem.size())),
      BIO_free);
  std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)> key(
      bio ? PEM_read_bio_PUBKEY(bio.get(), nullptr, nullptr, nullptr)
          : nullptr,
      EVP_PKEY_free);
  if (!key || EVP_PKEY_get_id(key.get()) != EVP_PKEY_ED25519) {
    return Fail(error, "the release key is not an Ed25519 key");
  }
  std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> context(
      EVP_MD_CTX_new(), EVP_MD_CTX_free);
  if (!context || EVP_DigestVerifyInit(context.get(), nullptr, nullptr,
                                       nullptr, key.get()) != 1) {
    return Fail(error, "cannot check the release signature");
  }
  const int verified = EVP_DigestVerify(
      context.get(), reinterpret_cast<const unsigned char*>(signature.data()),
      signature.size(), reinterpret_cast<const unsigned char*>(message.data()),
      message.size());
  if (verified != 1) return Fail(error, "the release signature does not match");
  return true;
}

}  // namespace mocktail::update
