#include <gtest/gtest.h>

#include <openssl/evp.h>
#include <openssl/pem.h>

#include <memory>
#include <string>

#include "update/nightcap_release.h"

namespace mocktail::update {
namespace {

struct KeyPair {
  std::string public_pem;
  std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)> key{nullptr,
                                                          EVP_PKEY_free};

  KeyPair() {
    key.reset(EVP_PKEY_Q_keygen(nullptr, nullptr, "ED25519"));
    BIO* bio = BIO_new(BIO_s_mem());
    PEM_write_bio_PUBKEY(bio, key.get());
    char* data = nullptr;
    const long size = BIO_get_mem_data(bio, &data);
    public_pem.assign(data, static_cast<std::size_t>(size));
    BIO_free(bio);
  }

  std::string Sign(const std::string& message) const {
    std::string signature(64, '\0');
    std::size_t length = signature.size();
    EVP_MD_CTX* context = EVP_MD_CTX_new();
    EVP_DigestSignInit(context, nullptr, nullptr, nullptr, key.get());
    EVP_DigestSign(context, reinterpret_cast<unsigned char*>(signature.data()),
                   &length,
                   reinterpret_cast<const unsigned char*>(message.data()),
                   message.size());
    EVP_MD_CTX_free(context);
    return signature;
  }
};

TEST(NightcapRelease, SignatureFromTheReleaseKeyVerifies) {
  const KeyPair pair;
  const std::string sums =
      std::string(64, 'a') + "  Nightcap-x86_64.AppImage\n";
  std::string error;
  EXPECT_TRUE(VerifyEd25519(sums, pair.Sign(sums), pair.public_pem, &error))
      << error;
}

// Made by `openssl pkeyutl -sign -rawin`, the command the release signs with.
TEST(NightcapRelease, OpensslCommandSignatureVerifies) {
  const std::string public_pem =
      "-----BEGIN PUBLIC KEY-----\n"
      "MCowBQYDK2VwAyEAJQUlTw34vZAtCkwe48D6RZSfofKp3gSMBaMTWb7lJGw=\n"
      "-----END PUBLIC KEY-----\n";
  const std::string hex =
      "2228d5274d8fa3a3adf08e6a64749740b50a6b008f9575a03f824e6dd6e795fa"
      "be48dfe8546dfa178f39ac0859122912a6d445618d9cff732bfc7c507dce990c";
  std::string signature;
  for (std::size_t i = 0; i < hex.size(); i += 2) {
    signature.push_back(
        static_cast<char>(std::stoi(hex.substr(i, 2), nullptr, 16)));
  }
  EXPECT_TRUE(VerifyEd25519("abc  Nightcap-Mac-x86_64.AppImage\n", signature,
                            public_pem));
  EXPECT_FALSE(VerifyEd25519("abd  Nightcap-Mac-x86_64.AppImage\n", signature,
                             public_pem));
}

TEST(NightcapRelease, TamperedSumsOrOtherKeysFail) {
  const KeyPair pair;
  const KeyPair other;
  const std::string sums =
      std::string(64, 'a') + "  Nightcap-x86_64.AppImage\n";
  const std::string signature = pair.Sign(sums);
  std::string tampered = sums;
  tampered[0] = 'b';
  EXPECT_FALSE(VerifyEd25519(tampered, signature, pair.public_pem));
  EXPECT_FALSE(VerifyEd25519(sums, signature, other.public_pem));
  EXPECT_FALSE(VerifyEd25519(sums, signature.substr(0, 63), pair.public_pem));
  EXPECT_FALSE(VerifyEd25519(sums, signature, ""));
}

TEST(NightcapRelease, SumsParseOnlyWellFormedLines) {
  const std::string a(64, 'a');
  const std::string b(64, 'B');
  std::string error;
  const auto sums =
      ParseSums(a + "  one.AppImage\n" + b + " *two.deb\n", &error);
  ASSERT_TRUE(sums) << error;
  EXPECT_EQ(sums->at("one.AppImage"), a);
  EXPECT_EQ(sums->at("two.deb"), std::string(64, 'b'));
  EXPECT_FALSE(ParseSums("abc  one.AppImage\n"));
  EXPECT_FALSE(ParseSums(a + "  ../escape\n"));
  EXPECT_FALSE(ParseSums(a + "  one\n" + a + "  one\n"));
}

TEST(NightcapRelease, LatestReleaseKeepsItsAssets) {
  const std::string body = R"({"tag_name":"v0.6.0","draft":false,"prerelease":false,
    "html_url":"https://github.com/CoderDayton/nightcap/releases/tag/v0.6.0",
    "assets":[{"name":"SHA256SUMS","size":300,
               "browser_download_url":"https://github.com/CoderDayton/nightcap/releases/download/v0.6.0/SHA256SUMS"}]})";
  std::string error;
  const auto release = ParseLatestRelease(body, &error);
  ASSERT_TRUE(release) << error;
  EXPECT_EQ(release->version, "0.6.0");
  ASSERT_NE(release->Find("SHA256SUMS"), nullptr);
  EXPECT_EQ(release->Find("SHA256SUMS")->size, 300U);
  EXPECT_EQ(release->Find("missing"), nullptr);
}

TEST(NightcapRelease, LatestReleaseRefusesDraftsOddTagsAndForeignUrls) {
  EXPECT_FALSE(ParseLatestRelease(
      R"({"tag_name":"v0.6.0","draft":true,"assets":[]})"));
  EXPECT_FALSE(ParseLatestRelease(
      R"({"tag_name":"v0.6.0","prerelease":true,"assets":[]})"));
  EXPECT_FALSE(ParseLatestRelease(R"({"tag_name":"nightly","assets":[]})"));
  EXPECT_FALSE(ParseLatestRelease(
      R"({"tag_name":"v0.6.0","assets":[{"name":"../x","size":1,
    "browser_download_url":"https://github.com/x"}]})"));
  EXPECT_FALSE(ParseLatestRelease(
      R"({"tag_name":"v0.6.0","assets":[{"name":"SHA256SUMS","size":1,
    "browser_download_url":"https://example.com/v0.6.0/SHA256SUMS"}]})"));
  EXPECT_FALSE(ParseLatestRelease("not json"));
}

TEST(NightcapRelease, VersionsCompareNumerically) {
  EXPECT_EQ(CompareVersions("0.10.0", "0.9.9"), 1);
  EXPECT_EQ(CompareVersions("1.0.0", "1.0.0"), 0);
  EXPECT_EQ(CompareVersions("0.1.0", "0.1.1"), -1);
  EXPECT_FALSE(CompareVersions("0.1", "0.1.0").has_value());
  EXPECT_FALSE(CompareVersions("unknown", "0.1.0").has_value());
}

TEST(NightcapRelease, EachInstallPicksItsAsset) {
  InstallMethod method;
  method.kind = InstallKind::kAppImage;
  EXPECT_EQ(AssetNameFor(method, "0.6.0"), "Nightcap-x86_64.AppImage");
  method.kind = InstallKind::kDeb;
  EXPECT_EQ(AssetNameFor(method, "0.6.0"), "nightcap_0.6.0_amd64.deb");
  method.kind = InstallKind::kRpm;
  method.distro_version = "45";
  EXPECT_EQ(AssetNameFor(method, "0.6.0"),
            "nightcap-0.6.0-1.fc45.x86_64.rpm");
  method.distro_version = "";
  EXPECT_FALSE(AssetNameFor(method, "0.6.0"));
  for (const InstallKind kind : {InstallKind::kArch, InstallKind::kFlatpak,
                                 InstallKind::kNix, InstallKind::kSource}) {
    method.kind = kind;
    EXPECT_FALSE(AssetNameFor(method, "0.6.0"));
  }
}

}  // namespace
}  // namespace mocktail::update
