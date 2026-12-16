#include <gtest/gtest.h>

#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/sha.h>
#include <stdlib.h>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

#include "update/nightcap_self_update.h"

namespace mocktail::update {
namespace {

namespace fs = std::filesystem;

constexpr char kDownload[] =
    "https://github.com/CoderDayton/nightcap/releases/download/";

std::string Sha256Hex(const std::string& bytes) {
  unsigned char digest[SHA256_DIGEST_LENGTH];
  SHA256(reinterpret_cast<const unsigned char*>(bytes.data()), bytes.size(),
         digest);
  std::string hex;
  constexpr char kDigits[] = "0123456789abcdef";
  for (const unsigned char byte : digest) {
    hex.push_back(kDigits[byte >> 4]);
    hex.push_back(kDigits[byte & 15]);
  }
  return hex;
}

std::string ReadAll(const fs::path& path) {
  std::ifstream input(path, std::ios::binary);
  std::ostringstream out;
  out << input.rdbuf();
  return out.str();
}

void WriteAll(const fs::path& path, const std::string& bytes) {
  std::ofstream(path, std::ios::binary) << bytes;
}

struct ReleaseKey {
  std::string public_pem;
  std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)> key{nullptr,
                                                          EVP_PKEY_free};
  ReleaseKey() {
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

// GitHub as the updater sees it: one release, its files, and a call count.
struct FakeGithub {
  std::string version = "0.6.0";
  std::map<std::string, std::string> files;
  int api_calls = 0;
  std::vector<std::string> downloads;

  std::string LatestJson() const {
    std::string assets;
    for (const auto& [name, bytes] : files) {
      if (!assets.empty()) assets += ",";
      assets += R"({"name":")" + name + R"(","size":)" +
                std::to_string(bytes.size()) +
                R"(,"browser_download_url":")" + kDownload + "v" + version +
                "/" + name + R"("})";
    }
    return R"({"tag_name":"v)" + version +
           R"(","html_url":"https://github.com/CoderDayton/nightcap/releases/tag/v)" +
           version + R"(","assets":[)" + assets + "]}";
  }

  void Publish(const ReleaseKey& key, const std::string& asset,
               const std::string& bytes) {
    files[asset] = bytes;
    const std::string sums = Sha256Hex(bytes) + "  " + asset + "\n";
    files["SHA256SUMS"] = sums;
    files["SHA256SUMS.sig"] = key.Sign("nightcap v" + version + "\n" + sums);
  }
};

class NightcapSelfUpdateTest : public ::testing::Test {
 protected:
  void SetUp() override {
    root_ = fs::temp_directory_path() /
            ("nightcap-self-update-" + std::to_string(::getpid()) + "-" +
             ::testing::UnitTest::GetInstance()->current_test_info()->name());
    fs::remove_all(root_);
    fs::create_directories(root_ / "apps");
    appimage_ = root_ / "apps/Nightcap-x86_64.AppImage";
    WriteAll(appimage_, "old nightcap");
    ::chmod(appimage_.c_str(), 0755);

    env_.data_root = root_ / "data";
    env_.cache_root = root_ / "cache";
    env_.running_version = "0.5.6";
    env_.public_key_pem = key_.public_pem;
    env_.method.kind = InstallKind::kAppImage;
    env_.method.appimage = appimage_;
    env_.method.self_update = true;
    env_.now = [this] { return now_; };
    env_.fetch = [this](const HttpTransferRequest& request) {
      HttpBytesResult result;
      if (request.url.find("api.github.com") != std::string::npos) {
        ++github_.api_calls;
        result.bytes = github_.LatestJson();
        return result;
      }
      const std::string name = request.url.substr(request.url.rfind('/') + 1);
      const auto it = github_.files.find(name);
      if (it == github_.files.end()) {
        result.error = "404 " + name;
      } else {
        result.bytes = it->second;
      }
      return result;
    };
    env_.download = [this](const HttpTransferRequest& request,
                           const fs::path& destination, int) {
      HttpDownloadResult result;
      const std::string name = request.url.substr(request.url.rfind('/') + 1);
      github_.downloads.push_back(name);
      const std::string bytes = github_.files.at(name);
      fs::create_directories(destination.parent_path());
      WriteAll(destination, bytes);
      result.bytes_written = bytes.size();
      result.sha256 = Sha256Hex(bytes);
      return result;
    };
    env_.run = [this](const std::vector<std::string>& argv) {
      ran_.push_back(argv);
      return 0;
    };
  }

  void TearDown() override { fs::remove_all(root_); }

  fs::path root_;
  fs::path appimage_;
  ReleaseKey key_;
  FakeGithub github_;
  std::int64_t now_ = 1'000'000;
  std::vector<std::vector<std::string>> ran_;
  NightcapUpdaterEnvironment env_;
};

TEST_F(NightcapSelfUpdateTest, CheckAsksGithubAtMostEverySixHours) {
  github_.Publish(key_, "Nightcap-x86_64.AppImage", "new nightcap");
  std::string error;
  auto status = CheckNightcapRelease(env_, false, false, &error);
  ASSERT_TRUE(status) << error;
  EXPECT_EQ(status->latest, "0.6.0");
  EXPECT_TRUE(status->newer);
  EXPECT_TRUE(status->can_install);
  EXPECT_EQ(github_.api_calls, 1);

  now_ += 5 * 3600;
  status = CheckNightcapRelease(env_, false, false, &error);
  ASSERT_TRUE(status) << error;
  EXPECT_EQ(status->latest, "0.6.0");
  EXPECT_EQ(github_.api_calls, 1);

  now_ += 3600;
  ASSERT_TRUE(CheckNightcapRelease(env_, false, false, &error)) << error;
  EXPECT_EQ(github_.api_calls, 2);
  ASSERT_TRUE(CheckNightcapRelease(env_, true, false, &error)) << error;
  EXPECT_EQ(github_.api_calls, 3);
}

TEST_F(NightcapSelfUpdateTest, OfflineCheckNeverAsksGithub) {
  std::string error;
  auto status = CheckNightcapRelease(env_, true, true, &error);
  ASSERT_TRUE(status) << error;
  EXPECT_FALSE(status->latest);
  EXPECT_FALSE(status->newer);
  EXPECT_EQ(github_.api_calls, 0);
}

TEST_F(NightcapSelfUpdateTest, CheckExplainsWhatCannotInstall) {
  github_.Publish(key_, "nightcap_0.6.0_amd64.deb", "deb");
  std::string error;
  auto status = CheckNightcapRelease(env_, true, false, &error);
  ASSERT_TRUE(status) << error;
  EXPECT_TRUE(status->newer);
  EXPECT_FALSE(status->can_install);
  EXPECT_NE(status->note.find("no download"), std::string::npos);

  env_.method = {};
  env_.method.kind = InstallKind::kArch;
  env_.method.command = "paru -S nightcap";
  env_.method.reason = "update it with your AUR helper";
  status = CheckNightcapRelease(env_, false, false, &error);
  ASSERT_TRUE(status) << error;
  EXPECT_FALSE(status->can_install);
  EXPECT_EQ(status->note, "update it with your AUR helper");
  EXPECT_NE(status->ToJson().find(R"("command":"paru -S nightcap")"),
            std::string::npos);

  env_.method.kind = InstallKind::kAppImage;
  env_.method.self_update = true;
  env_.public_key_pem.clear();
  status = CheckNightcapRelease(env_, false, false, &error);
  ASSERT_TRUE(status) << error;
  EXPECT_FALSE(status->can_install);
  EXPECT_NE(status->note.find("release key"), std::string::npos);
}

TEST_F(NightcapSelfUpdateTest, AppImageIsReplacedAndTheOldOneKept) {
  github_.Publish(key_, "Nightcap-x86_64.AppImage", "new nightcap");
  std::string message;
  std::string error;
  ASSERT_TRUE(InstallNightcapRelease(env_, -1, &message, &error)) << error;
  EXPECT_EQ(ReadAll(appimage_), "new nightcap");
  EXPECT_EQ(ReadAll(appimage_.string() + ".previous"), "old nightcap");
  struct stat info {};
  ASSERT_EQ(::stat(appimage_.c_str(), &info), 0);
  EXPECT_EQ(info.st_mode & 0777, 0755U);
  EXPECT_NE(message.find("0.6.0"), std::string::npos);

  // The next check knows it is installed and waiting for a restart.
  auto status = CheckNightcapRelease(env_, false, false, &error);
  ASSERT_TRUE(status) << error;
  EXPECT_EQ(status->installed_pending, "0.6.0");
  EXPECT_FALSE(status->can_install);
}

TEST_F(NightcapSelfUpdateTest, AStoppedInstallsCopyIsRemovedUnlessOneIsRunning) {
  const fs::path stray = root_ / "apps/.Nightcap-x86_64.AppImage.new-4242";
  const fs::path other = root_ / "apps/.Other.AppImage.new-4242";
  WriteAll(stray, "half a nightcap");
  WriteAll(other, "not ours");
  fs::create_directories(env_.data_root / "self-update");
  const int held = ::open((env_.data_root / "self-update/.install.lock").c_str(),
                          O_WRONLY | O_CREAT | O_CLOEXEC, 0600);
  ASSERT_GE(held, 0);
  ASSERT_EQ(::flock(held, LOCK_EX | LOCK_NB), 0);
  CleanUpInterruptedInstall(env_);
  EXPECT_TRUE(fs::exists(stray));
  ::close(held);

  CleanUpInterruptedInstall(env_);
  EXPECT_FALSE(fs::exists(stray));
  EXPECT_TRUE(fs::exists(other));
  EXPECT_EQ(ReadAll(appimage_), "old nightcap");
}

TEST_F(NightcapSelfUpdateTest, AnOldReleasesSignedFilesCannotPoseAsANewOne) {
  github_.version = "0.5.0";
  github_.Publish(key_, "Nightcap-x86_64.AppImage", "old release");
  github_.version = "0.6.0";
  std::string message;
  std::string error;
  EXPECT_FALSE(InstallNightcapRelease(env_, -1, &message, &error));
  EXPECT_NE(error.find("signature"), std::string::npos) << error;
  EXPECT_TRUE(github_.downloads.empty());
  EXPECT_EQ(ReadAll(appimage_), "old nightcap");
}

TEST_F(NightcapSelfUpdateTest, BadSignatureOrHashLeavesTheAppImageAlone) {
  github_.Publish(key_, "Nightcap-x86_64.AppImage", "new nightcap");
  const ReleaseKey stranger;
  github_.files["SHA256SUMS.sig"] =
      stranger.Sign("nightcap v0.6.0\n" + github_.files["SHA256SUMS"]);
  std::string message;
  std::string error;
  EXPECT_FALSE(InstallNightcapRelease(env_, -1, &message, &error));
  EXPECT_NE(error.find("signature"), std::string::npos) << error;
  EXPECT_TRUE(github_.downloads.empty());
  EXPECT_EQ(ReadAll(appimage_), "old nightcap");

  github_.Publish(key_, "Nightcap-x86_64.AppImage", "new nightcap");
  github_.files["Nightcap-x86_64.AppImage"] = "evil nightcap";
  error.clear();
  EXPECT_FALSE(InstallNightcapRelease(env_, -1, &message, &error));
  EXPECT_NE(error.find("SHA256SUMS"), std::string::npos) << error;
  EXPECT_EQ(ReadAll(appimage_), "old nightcap");
}

TEST_F(NightcapSelfUpdateTest, UnsignedReleaseIsRefused) {
  github_.Publish(key_, "Nightcap-x86_64.AppImage", "new nightcap");
  github_.files.erase("SHA256SUMS.sig");
  std::string message;
  std::string error;
  EXPECT_FALSE(InstallNightcapRelease(env_, -1, &message, &error));
  EXPECT_NE(error.find("not signed"), std::string::npos) << error;
  EXPECT_EQ(ReadAll(appimage_), "old nightcap");

  // The check does not offer an update it would refuse.
  auto status = CheckNightcapRelease(env_, true, false, &error);
  ASSERT_TRUE(status) << error;
  EXPECT_TRUE(status->newer);
  EXPECT_FALSE(status->can_install);
  EXPECT_NE(status->note.find("not signed"), std::string::npos) << status->note;
}

TEST_F(NightcapSelfUpdateTest, AnotherCopysUpdateDoesNotStandInForThisOne) {
  github_.Publish(key_, "Nightcap-x86_64.AppImage", "new nightcap");
  std::string message;
  std::string error;
  ASSERT_TRUE(InstallNightcapRelease(env_, -1, &message, &error)) << error;

  const fs::path other = root_ / "apps/Other.AppImage";
  WriteAll(other, "old nightcap");
  env_.method.appimage = other;
  auto status = CheckNightcapRelease(env_, false, false, &error);
  ASSERT_TRUE(status) << error;
  EXPECT_TRUE(status->installed_pending.empty());
  EXPECT_TRUE(status->can_install);
  ASSERT_TRUE(InstallNightcapRelease(env_, -1, &message, &error)) << error;
  EXPECT_EQ(ReadAll(other), "new nightcap");
}

TEST_F(NightcapSelfUpdateTest, NothingNewerInstallsNothing) {
  github_.version = "0.5.6";
  github_.Publish(key_, "Nightcap-x86_64.AppImage", "same nightcap");
  std::string message;
  std::string error;
  ASSERT_TRUE(InstallNightcapRelease(env_, -1, &message, &error)) << error;
  EXPECT_NE(message.find("newest"), std::string::npos) << message;
  EXPECT_TRUE(github_.downloads.empty());
  EXPECT_EQ(ReadAll(appimage_), "old nightcap");
}

TEST_F(NightcapSelfUpdateTest, ReleasePackagesWithoutPkexecGetTheirCommand) {
  github_.Publish(key_, "nightcap_0.6.0_amd64.deb", "deb");
  github_.files["nightcap-0.6.0-1.fc44.x86_64.rpm"] = "rpm";
  const std::string download =
      "https://github.com/CoderDayton/nightcap/releases/download/v0.6.0/";
  std::string error;

  env_.method = {};
  env_.method.kind = InstallKind::kDeb;
  env_.method.package = "nightcap";
  auto status = CheckNightcapRelease(env_, true, false, &error);
  ASSERT_TRUE(status) << error;
  EXPECT_FALSE(status->can_install);
  EXPECT_EQ(status->method.command,
            "curl -LO " + download + "nightcap_0.6.0_amd64.deb && "
            "sudo apt install ./nightcap_0.6.0_amd64.deb");

  env_.method.kind = InstallKind::kRpm;
  env_.method.distro_version = "44";
  status = CheckNightcapRelease(env_, false, false, &error);
  ASSERT_TRUE(status) << error;
  EXPECT_EQ(status->method.command,
            "sudo dnf install " + download + "nightcap-0.6.0-1.fc44.x86_64.rpm");

  // A distro's own package is not the release's to replace.
  env_.method.package = "nightcap-distro";
  status = CheckNightcapRelease(env_, false, false, &error);
  ASSERT_TRUE(status) << error;
  EXPECT_TRUE(status->method.command.empty());
}

TEST_F(NightcapSelfUpdateTest, PackagesInstallThroughPkexec) {
  env_.method = {};
  env_.method.kind = InstallKind::kDeb;
  env_.method.package = "nightcap";
  env_.method.self_update = true;
  github_.Publish(key_, "nightcap_0.6.0_amd64.deb", "deb bytes");
  std::string message;
  std::string error;
  ASSERT_TRUE(InstallNightcapRelease(env_, -1, &message, &error)) << error;
  ASSERT_EQ(ran_.size(), 1U);
  ASSERT_EQ(ran_[0].size(), 5U);
  EXPECT_EQ(ran_[0][0], "pkexec");
  EXPECT_EQ(ran_[0][1], "apt-get");
  EXPECT_EQ(fs::path(ran_[0][4]).filename(), "nightcap_0.6.0_amd64.deb");

  env_.run = [](const std::vector<std::string>&) { return 126; };
  fs::remove_all(env_.data_root / "self-update");
  error.clear();
  EXPECT_FALSE(InstallNightcapRelease(env_, -1, &message, &error));
  EXPECT_NE(error.find("dismissed"), std::string::npos) << error;
}

}  // namespace
}  // namespace mocktail::update
