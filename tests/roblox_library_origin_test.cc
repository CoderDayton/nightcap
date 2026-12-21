#include "update/roblox_library_origin.h"

#include "compat/guest_abi.h"

#include <gtest/gtest.h>
#include <minizip/zip.h>
#include <unistd.h>

#include <filesystem>
#include <fstream>
#include <nlohmann/json.hpp>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace mocktail::update {
namespace {

std::string Entry(std::string_view library) {
  return std::string(compat::kGuestLibApkEntryPrefix) +
         std::string(compat::kGuestAbi) + "/" + std::string(library);
}

void WriteFile(const std::filesystem::path& path, const std::string& bytes) {
  std::ofstream(path, std::ios::binary | std::ios::trunc) << bytes;
}

bool CreateZipWith(
    const std::filesystem::path& path,
    const std::vector<std::pair<std::string, std::string>>& entries) {
  zipFile archive = zipOpen64(path.c_str(), APPEND_STATUS_CREATE);
  if (archive == nullptr) return false;
  for (const auto& [name, contents] : entries) {
    if (zipOpenNewFileInZip64(archive, name.c_str(), nullptr, nullptr, 0,
                              nullptr, 0, nullptr, Z_DEFLATED,
                              Z_DEFAULT_COMPRESSION, 1) != ZIP_OK ||
        zipWriteInFileInZip(archive, contents.data(),
                            static_cast<unsigned>(contents.size())) != ZIP_OK ||
        zipCloseFileInZip(archive) != ZIP_OK) {
      zipClose(archive, nullptr);
      return false;
    }
  }
  return zipClose(archive, nullptr) == ZIP_OK;
}

ApkSignatureResult SignedBy(std::string certificate) {
  ApkSignatureResult result;
  result.certificate_sha256.push_back(std::move(certificate));
  return result;
}

class RobloxLibraryOriginTest : public ::testing::Test {
 protected:
  void SetUp() override {
    root_ = std::filesystem::temp_directory_path() /
            ("roblox_library_origin_test_" + std::to_string(getpid()) + "_" +
             ::testing::UnitTest::GetInstance()->current_test_info()->name());
    std::filesystem::remove_all(root_);
    std::filesystem::create_directories(root_ / "sober_apk");
    WriteFile(library(), "roblox code");
    WriteFile(webrtc(), "voice code");
    ASSERT_TRUE(CreateZipWith(apk(), {
        {"AndroidManifest.xml", "manifest"},
        {Entry("libroblox.so"), "roblox code"},
        {Entry("librobloxwebrtc.so"), "voice code"},
    }));
  }
  void TearDown() override { std::filesystem::remove_all(root_); }

  std::filesystem::path library() const { return root_ / "libroblox.so"; }
  std::filesystem::path webrtc() const { return root_ / "librobloxwebrtc.so"; }
  std::filesystem::path apk() const {
    return root_ / "sober_apk" / compat::kGuestSplitApkFile;
  }
  std::string Check(std::string certificate = "roblox") const {
    return CheckRobloxLibraryOrigin(
        library(), {"roblox"},
        [certificate](const std::filesystem::path&) {
          return SignedBy(certificate);
        });
  }

  std::filesystem::path root_;
};

TEST_F(RobloxLibraryOriginTest, AcceptsLibrariesFromRobloxsApk) {
  EXPECT_EQ(Check(), "");
}

TEST_F(RobloxLibraryOriginTest, RefusesAChangedLibrary) {
  WriteFile(library(), "roblox code, patched");
  EXPECT_NE(Check().find("is not Roblox's " + Entry("libroblox.so")),
            std::string::npos);
}

TEST_F(RobloxLibraryOriginTest, RefusesAChangedVoiceLibrary) {
  WriteFile(webrtc(), "voice code, patched");
  EXPECT_NE(Check().find("librobloxwebrtc.so"), std::string::npos);
}

TEST_F(RobloxLibraryOriginTest, AcceptsAMissingVoiceLibrary) {
  std::filesystem::remove(webrtc());
  EXPECT_EQ(Check(), "");
}

TEST_F(RobloxLibraryOriginTest, RefusesAVoiceLibraryTheApkLacks) {
  std::filesystem::remove(apk());
  ASSERT_TRUE(CreateZipWith(apk(), {{Entry("libroblox.so"), "roblox code"}}));
  EXPECT_NE(Check().find("is not in the Roblox APK"), std::string::npos);
}

TEST_F(RobloxLibraryOriginTest, RefusesAnApkSomeoneElseSigned) {
  EXPECT_NE(Check("someone else").find("Roblox did not sign"),
            std::string::npos);
}

TEST_F(RobloxLibraryOriginTest, RefusesABrokenSignature) {
  const std::string problem = CheckRobloxLibraryOrigin(
      library(), {"roblox"}, [](const std::filesystem::path&) {
        ApkSignatureResult result;
        result.error = "digest mismatch";
        return result;
      });
  EXPECT_NE(problem.find("digest mismatch"), std::string::npos);
}

TEST_F(RobloxLibraryOriginTest, RefusesALibraryWithoutAnApk) {
  std::filesystem::remove(apk());
  EXPECT_NE(Check().find("no Roblox APK"), std::string::npos);
}

TEST_F(RobloxLibraryOriginTest, RefusesALinkedLibrary) {
  std::filesystem::rename(library(), root_ / "real.so");
  std::filesystem::create_symlink(root_ / "real.so", library());
  EXPECT_NE(Check(), "");
}

TEST_F(RobloxLibraryOriginTest, WatchReportsAWriteToTheLibrary) {
  RobloxLibraryWatch watch;
  std::string error;
  ASSERT_TRUE(watch.Arm(library(), &error)) << error;
  std::ofstream(library(), std::ios::binary | std::ios::app) << "patch";
  EXPECT_NE(watch.WaitForChange(), "");
}

TEST_F(RobloxLibraryOriginTest, WatchReportsAReplacedLibrary) {
  RobloxLibraryWatch watch;
  std::string error;
  ASSERT_TRUE(watch.Arm(library(), &error)) << error;
  WriteFile(root_ / "incoming", "other code");
  std::filesystem::rename(root_ / "incoming", library());
  EXPECT_EQ(watch.WaitForChange(), "libroblox.so changed");
}

TEST_F(RobloxLibraryOriginTest, WatchSkipsFilesThatAreNotCode) {
  RobloxLibraryWatch watch;
  std::string error;
  ASSERT_TRUE(watch.Arm(library(), &error)) << error;
  WriteFile(root_ / "roblox_payload.json", "{}");
  WriteFile(root_ / "sober_apk" / "notes.txt", "notes");
  WriteFile(root_ / "sober_apk" / "added.apk", "apk");
  EXPECT_EQ(watch.WaitForChange(), "added.apk changed");
}

TEST(RobloxSigningCertificatesTest, AreTheTrustManifestsCertificates) {
  std::ifstream manifest(std::string(MOCKTAIL_TEST_SOURCE_DIR) +
                         "/config/roblox_signing_certificates.json");
  const nlohmann::json parsed = nlohmann::json::parse(manifest);
  EXPECT_EQ(BuiltInRobloxSigningCertificates(),
            parsed.at("trusted_sha256").get<std::vector<std::string>>());
}

}  // namespace
}  // namespace mocktail::update
