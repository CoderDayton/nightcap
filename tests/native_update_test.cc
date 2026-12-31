#include <curl/curl.h>
#include <gtest/gtest.h>
#include <fcntl.h>
#include <minizip/zip.h>
#include <sys/file.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <thread>
#include <csignal>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <nlohmann/json.hpp>
#include <string>
#include <string_view>
#include <vector>

#include "compat/build_profile.h"
#include "compat/elf_build_id.h"
#include "compat/file_digest_record.h"
#include "compat/guest_abi.h"
#include "compat/host_abi_profile.h"
#include "update/apkpure_provider.h"
#include "update/background_update_process.h"
#include "update/compatibility_catalog.h"
#include "update/file_lock.h"
#include "update/host_abi_deriver.h"
#include "update/http_download.h"
#include "update/payload_integrity.h"
#include "update/payload_store.h"
#include "update/pinned_apk_provider.h"
#include "update/readiness_canary.h"
#include "update/state_file.h"
#include "update/unsafe_latest_runner.h"
#include "update/update_config.h"
#include "update/update_coordinator.h"
#include "update/zip_archive.h"

namespace mocktail::update {
namespace {

class TemporaryDirectory final {
 public:
  TemporaryDirectory() {
    char pattern[] = "/tmp/mocktail_native_update_XXXXXX";
    const char* created = mkdtemp(pattern);
    if (created != nullptr) root_ = created;
  }

  ~TemporaryDirectory() {
    std::error_code error;
    std::filesystem::remove_all(root_, error);
  }

  const std::filesystem::path& root() const { return root_; }

 private:
  std::filesystem::path root_;
};

void Write(const std::filesystem::path& path, std::string_view contents) {
  std::filesystem::create_directories(path.parent_path());
  std::ofstream(path, std::ios::binary) << contents;
  // Approval artifacts are rejected when group or world writable, which a
  // permissive umask would otherwise leave them.
  chmod(path.c_str(), 0600);
}

std::string ReadFile(const std::filesystem::path& path) {
  std::ifstream input(path, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(input),
                     std::istreambuf_iterator<char>());
}

std::string MetadataRecord(std::string_view version_name,
                           std::uint64_t version_code,
                           std::string_view artifact, std::string_view url) {
  const std::string code = std::to_string(version_code);
  std::string record("protobuf-prefix\0", 16);
  record.push_back('\x2a');
  record.push_back(static_cast<char>(code.size()));
  record += code;
  record.push_back('\x32');
  record.push_back(static_cast<char>(version_name.size()));
  record += version_name;
  record += ":metadata";
  record.push_back('\0');
  record += artifact;
  record.append("\0\0", 2);
  record += url;
  record.push_back('\0');
  return record;
}

bool CreateZipWith(
    const std::filesystem::path& path,
    const std::vector<std::pair<std::string, std::string>>& entries) {
  std::filesystem::create_directories(path.parent_path());
  zipFile archive = zipOpen64(path.c_str(), APPEND_STATUS_CREATE);
  if (archive == nullptr) return false;
  for (const auto& [name, contents] : entries) {
    if (zipOpenNewFileInZip64(archive, name.c_str(), nullptr, nullptr, 0,
                              nullptr, 0, nullptr, Z_DEFLATED,
                              Z_DEFAULT_COMPRESSION, 1) != ZIP_OK ||
        zipWriteInFileInZip(archive, contents.data(), contents.size()) !=
            ZIP_OK ||
        zipCloseFileInZip(archive) != ZIP_OK) {
      zipClose(archive, nullptr);
      return false;
    }
  }
  return zipClose(archive, nullptr) == ZIP_OK;
}

bool CreateZip(const std::filesystem::path& path) {
  return CreateZipWith(path, {
                                 {"ignored.txt", "ignored"},
                                 {"assets/content/first.txt", "first"},
                                 {"assets/nested/second.txt", "second"},
                             });
}

// 2.749 moved voice chat into a new library. A build shipping a library the
// reference lacks needs Nightcap to load it before probation can pass it.
TEST(NativeLibraryCheckTest, NamesLibrariesTheReferenceDidNotShip) {
  TemporaryDirectory temporary;
  const std::filesystem::path reference = temporary.root() / "reference";
  const std::filesystem::path candidate = temporary.root() / "candidate";
  const std::string lib = "lib/" + std::string(compat::kGuestAbi) + "/";
  const std::string split =
      "sober_apk/" + std::string(compat::kGuestSplitApkFile);
  ASSERT_TRUE(CreateZipWith(reference / "sober_apk/base.apk",
                            {{lib + "libroblox.so", "x"},
                             {lib + "libother.so", "x"}}));
  ASSERT_TRUE(CreateZipWith(reference / split, {{lib + "libroblox.so", "x"}}));
  ASSERT_TRUE(CreateZipWith(candidate / "sober_apk/base.apk",
                            {{lib + "libroblox.so", "x"},
                             {lib + "libother.so", "x"},
                             {"lib/mips/libelsewhere.so", "x"}}));
  ASSERT_TRUE(CreateZipWith(candidate / split,
                            {{lib + "libroblox.so", "x"},
                             {lib + "libnewfeature.so", "x"}}));

  std::string error;
  EXPECT_EQ(NewNativeLibraries(reference, candidate, &error),
            std::vector<std::string>{"libnewfeature.so"})
      << error;
  // Without the reference's archives there is nothing to compare against.
  EXPECT_TRUE(
      NewNativeLibraries(temporary.root() / "missing", candidate, &error)
          .empty());
}

// 2.749 was approved before its bridge could be derived; its profile has to
// be derived again instead of being approved a second time.
TEST(ReusedProfileTest, FindsAManifestWithoutTheFmodBridge) {
  TemporaryDirectory temporary;
  const auto with = temporary.root() / "with.json";
  const auto without = temporary.root() / "without.json";
  Write(with, nlohmann::json{{"profiles",
                              {{{"elf_build_id", std::string(40, 'c')},
                                {"fmod_output_device_bridge",
                                 {{"vtable_rva", "0x10"}}}}}}}
                  .dump());
  Write(without,
        nlohmann::json{{"profiles", {{{"elf_build_id", std::string(40, 'c')}}}}}
            .dump());

  EXPECT_FALSE(LacksFmodBridge(with));
  EXPECT_TRUE(LacksFmodBridge(without));
  // An unreadable manifest is left to the approval check that already reads it.
  EXPECT_FALSE(LacksFmodBridge(temporary.root() / "missing.json"));
}

// A prepared payload for 2.749.0, with or without the voice chat library.
nlohmann::json WriteVoicePayload(const std::filesystem::path& prepared,
                                 bool with_webrtc) {
  Write(prepared / "libroblox.so", "library");
  Write(prepared / "sober_apk/base.apk", "base");
  Write(prepared / "sober_apk" / compat::kGuestSplitApkFile, "split");
  Write(prepared / "assets/content/fixture", "asset");
  std::size_t asset_count = 0;
  const auto asset_hash = HashAssetTree(prepared / "assets", &asset_count);
  nlohmann::json metadata = {
      {"schema_version", 1},
      {"package", "com.roblox.client"},
      {"version_name", "2.749.0"},
      {"version_code", 749},
      {"elf_build_id", std::string(40, 'c')},
      {"sha256",
       {{"libroblox", HashRegularFile(prepared / "libroblox.so")},
        {"base_apk", HashRegularFile(prepared / "sober_apk/base.apk")},
        {std::string(compat::kGuestSplitApkHashKey),
         HashRegularFile(prepared / "sober_apk" /
                         compat::kGuestSplitApkFile)}}},
      {"assets", {{"file_count", asset_count}, {"sha256_tree", asset_hash}}}};
  if (with_webrtc) {
    Write(prepared / "librobloxwebrtc.so", "webrtc");
    metadata["sha256"]["librobloxwebrtc"] =
        HashRegularFile(prepared / "librobloxwebrtc.so");
  }
  Write(prepared / "roblox_payload.json", metadata.dump());
  return metadata;
}

// Nothing restages the newest Roblox, so a 2.749 approved by an older
// Nightcap has to be repaired in place.
TEST(LocateRuntimeTest, IdentifiesTheRealRuntimeBehindAWrapper) {
  TemporaryDirectory temporary;
  const std::filesystem::path prefix = temporary.root();
  const std::filesystem::path runtime_dir = prefix / "lib/mocktail";
  const std::filesystem::path updater = runtime_dir / "mocktail_updater";
  Write(updater, "updater");
  Write(prefix / "bin/mocktail", "#!/bin/sh\nexec real\n");

  // Without a runtime beside the updater, the launcher is all there is.
  RuntimeLocation location = LocateRuntime(updater);
  EXPECT_EQ(location.launcher, prefix / "bin/mocktail");
  EXPECT_EQ(location.binary, prefix / "bin/mocktail");

  Write(runtime_dir / "mocktail", "real runtime");
  location = LocateRuntime(updater);
  EXPECT_EQ(location.launcher, prefix / "bin/mocktail");
  EXPECT_EQ(location.binary, runtime_dir / "mocktail");

  // A build tree has no bin/ wrapper.
  const std::filesystem::path build = prefix / "build";
  Write(build / "mocktail", "real runtime");
  location = LocateRuntime(build / "mocktail_updater");
  EXPECT_EQ(location.launcher, build / "mocktail");
  EXPECT_EQ(location.binary, build / "mocktail");
}

TEST(RepairCurrentTest, RepairsAnApprovedBuildMissingTheVoiceLibraryOrBridge) {
  TemporaryDirectory temporary;
  const std::string split =
      "sober_apk/" + std::string(compat::kGuestSplitApkFile);
  const std::string lib = "lib/" + std::string(compat::kGuestAbi) + "/";
  const auto manifest = [&](const char* name, bool bridge) {
    nlohmann::json profile = {{"elf_build_id", std::string(40, 'c')}};
    if (bridge) profile["fmod_output_device_bridge"] = {{"vtable_rva", "0x10"}};
    const auto path = temporary.root() / name;
    Write(path, nlohmann::json{{"profiles", {profile}}}.dump());
    return path;
  };
  const auto payload = [&](const char* name, bool ships, bool kept) {
    const auto directory = temporary.root() / name;
    WriteVoicePayload(directory, kept);
    std::filesystem::remove(directory / split);
    std::vector<std::pair<std::string, std::string>> entries = {
        {lib + "libroblox.so", "x"}};
    if (ships) entries.push_back({lib + "librobloxwebrtc.so", "x"});
    EXPECT_TRUE(CreateZipWith(directory / split, entries));
    return directory;
  };
  const auto approved = [&](const std::filesystem::path& directory,
                            const std::filesystem::path& compatibility) {
    PayloadStoreResult current;
    current.payload_directory = directory;
    current.host_abi_profile = temporary.root() / "profile.json";
    current.compatibility_manifest = compatibility;
    return current;
  };
  const auto bridged = manifest("bridged.json", true);

  EXPECT_TRUE(NeedsRepair(approved(payload("lost", true, false), bridged)));
  EXPECT_FALSE(NeedsRepair(approved(payload("kept", true, true), bridged)));
  EXPECT_FALSE(NeedsRepair(approved(payload("none", false, false), bridged)));
  EXPECT_TRUE(NeedsRepair(approved(payload("nobridge", false, false),
                                   manifest("bare.json", false))));
  // A shipped, exact-supported build carries no probation profile to redo.
  PayloadStoreResult exact = approved(payload("exact", true, false), bridged);
  exact.host_abi_profile.clear();
  exact.compatibility_manifest.clear();
  EXPECT_FALSE(NeedsRepair(exact));
}

TEST(VoiceLibraryPayloadTest, ARecordedVoiceLibraryMustMatchItsHash) {
  TemporaryDirectory temporary;
  const auto prepared = temporary.root() / "prepared";
  WriteVoicePayload(prepared, true);
  ASSERT_TRUE(VerifyPreparedPayload(prepared));

  std::filesystem::permissions(prepared / "librobloxwebrtc.so",
                               std::filesystem::perms::owner_write,
                               std::filesystem::perm_options::add);
  Write(prepared / "librobloxwebrtc.so", "tampered");
  const auto tampered = VerifyPreparedPayload(prepared);
  EXPECT_FALSE(tampered);
  EXPECT_NE(tampered.error.find("librobloxwebrtc.so"), std::string::npos)
      << tampered.error;

  std::filesystem::remove(prepared / "librobloxwebrtc.so");
  EXPECT_FALSE(InspectPreparedPayload(prepared));
}

TEST(VoiceLibraryPayloadTest, StagingWithTheVoiceLibraryReplacesAPayloadWithout) {
  TemporaryDirectory temporary;
  const auto data = temporary.root() / "data";
  const auto compatibility = temporary.root() / "compatibility.json";
  Write(compatibility,
        nlohmann::json{{"schema_version", 1},
                       {"profiles", nlohmann::json::array()}}
            .dump());
  PayloadStore store(data, compatibility);
  WriteVoicePayload(temporary.root() / "without", false);
  const auto first = store.Stage(temporary.root() / "without");
  ASSERT_TRUE(first) << first.error;
  ASSERT_FALSE(
      std::filesystem::exists(first.payload_directory / "librobloxwebrtc.so"));

  WriteVoicePayload(temporary.root() / "with", true);
  const auto second = store.Stage(temporary.root() / "with");
  ASSERT_TRUE(second) << second.error;
  EXPECT_EQ(second.payload_directory, first.payload_directory);
  EXPECT_EQ(ReadFile(second.payload_directory / "librobloxwebrtc.so"),
            "webrtc");
}

TEST(UpdateFileLockTest, GivesUpOnAHeldLockAndTakesAFreeOne) {
  TemporaryDirectory temporary;
  const std::filesystem::path path = temporary.root() / "held.lock";
  const int holder = open(path.c_str(), O_WRONLY | O_CREAT | O_CLOEXEC, 0600);
  const int waiter = open(path.c_str(), O_WRONLY | O_CLOEXEC);
  ASSERT_GE(holder, 0);
  ASSERT_GE(waiter, 0);
  ASSERT_EQ(flock(holder, LOCK_EX), 0);

  std::string error;
  const auto started = std::chrono::steady_clock::now();
  EXPECT_FALSE(mocktail::update::LockExclusiveWithin(
      waiter, std::chrono::milliseconds(300), "test lock", &error));
  EXPECT_GE(std::chrono::steady_clock::now() - started,
            std::chrono::milliseconds(300));
  EXPECT_NE(error.find("test lock"), std::string::npos) << error;

  close(holder);
  EXPECT_TRUE(mocktail::update::LockExclusiveWithin(
      waiter, std::chrono::milliseconds(300), "test lock", &error));
  close(waiter);
}

TEST(NativeUpdateConfigTest, ReadsOnlyTypedUpdaterSection) {
  TemporaryDirectory temporary;
  const auto config = temporary.root() / "config.yaml";
  Write(config,
        "version: 1\n"
        "device: pc-windows-11\n"
        "updates:\n"
        "  automatic: false\n"
        "  source: apk-pure\n"
        "  nightcap: notify\n");
  const UpdateConfigResult result = LoadUpdateConfig(config);
  ASSERT_TRUE(result) << result.error;
  EXPECT_TRUE(result.file_loaded);
  EXPECT_FALSE(result.config.automatic);
  EXPECT_EQ(result.config.nightcap, "notify");
  EXPECT_EQ(result.config.source, "apk-pure");
  EXPECT_TRUE(result.warnings.empty());
}

TEST(NativeUpdateConfigTest, IgnoresDeprecatedTestingLatestOnlyWithWarning) {
  TemporaryDirectory temporary;
  const auto config = temporary.root() / "config.yaml";
  Write(config,
        "version: 1\nupdates:\n  testing_latest_only: true\n");
  const UpdateConfigResult result = LoadUpdateConfig(config);
  ASSERT_TRUE(result) << result.error;
  ASSERT_EQ(result.warnings.size(), 1U);
  EXPECT_NE(result.warnings.front().find("no longer supported"),
            std::string::npos);
}

// Only the removed update script read it; old configs still load.
TEST(NativeUpdateConfigTest, IgnoresRemovedLaunchAfterUpdateWithWarning) {
  TemporaryDirectory temporary;
  const auto config = temporary.root() / "config.yaml";
  Write(config, "version: 1\nupdates:\n  launch_after_update: true\n");
  UpdateConfigResult result = LoadUpdateConfig(config);
  ASSERT_TRUE(result) << result.error;
  ASSERT_EQ(result.warnings.size(), 1U);
  EXPECT_NE(result.warnings.front().find("updates.launch_after_update"),
            std::string::npos);

  Write(config, "version: 1\nupdates:\n  launch_after_update: maybe\n");
  result = LoadUpdateConfig(config);
  EXPECT_FALSE(result);
}

TEST(NativeUpdateConfigTest, MissingFileUsesSafeDefaults) {
  TemporaryDirectory temporary;
  const UpdateConfigResult result =
      LoadUpdateConfig(temporary.root() / "missing.yaml");
  ASSERT_TRUE(result) << result.error;
  EXPECT_FALSE(result.file_loaded);
  EXPECT_TRUE(result.config.automatic);
  EXPECT_EQ(result.config.source, "apk-pure");
  EXPECT_EQ(result.config.nightcap, "auto");
}

TEST(NativeUpdateConfigTest, RejectsUnknownNightcapMode) {
  TemporaryDirectory temporary;
  const auto config = temporary.root() / "config.yaml";
  Write(config, "version: 1\nupdates:\n  nightcap: always\n");
  const UpdateConfigResult result = LoadUpdateConfig(config);
  EXPECT_FALSE(result);
  EXPECT_NE(result.error.find("updates.nightcap"), std::string::npos);
}

TEST(NativeUpdateConfigTest, RejectsUnsupportedSource) {
  TemporaryDirectory temporary;
  const auto config = temporary.root() / "config.yaml";
  Write(config,
        "version: 1\nupdates:\n  source: google-play\n");
  const UpdateConfigResult result = LoadUpdateConfig(config);
  EXPECT_FALSE(result);
  EXPECT_NE(result.error.find("apk-pure"), std::string::npos);
}

TEST(ApkPureProviderTest, ParsesExactVersionIdentityAndTrustedUrl) {
  const std::string metadata =
      MetadataRecord("2.727.1199", 2628, "XAPKJ",
                     "https://download.pureapk.com/b/XAPK/roblox");
  const ProviderVersion latest = ParseApkPureLatestMetadata(metadata);
  ASSERT_TRUE(latest) << latest.error;
  EXPECT_EQ(latest.version_name, "2.727.1199");
  EXPECT_EQ(latest.version_code, 2628);
  std::string error;
  const auto urls =
      ParseApkPureExactDownloadUrls(metadata, "2.727.1199", &error);
  ASSERT_TRUE(error.empty()) << error;
  ASSERT_EQ(urls.size(), 1);
  EXPECT_EQ(urls.front(), "https://download.pureapk.com/b/XAPK/roblox");
}

TEST(ApkPureProviderTest, SelectsNewestDownloadableVersionRegardlessOfOrder) {
  const std::string metadata =
      MetadataRecord("2.727.1199", 2628, "XAPKJ",
                     "https://download.pureapk.com/old.xapk") +
      MetadataRecord("2.736.1408", 2998, "APKJ",
                     "https://download.pureapk.com/new.apk") +
      MetadataRecord("2.734.917", 2908, "APKJ",
                     "https://download.pureapk.com/middle.apk") +
      MetadataRecord("2.999.9999", 9999, "APKJ",
                     "https://untrusted.example/bad.apk");
  const auto latest = ParseApkPureLatestMetadata(metadata);
  ASSERT_TRUE(latest) << latest.error;
  EXPECT_EQ(latest.version_code, 2998);
  EXPECT_EQ(latest.version_name, "2.736.1408");
}

TEST(ApkPureProviderTest, ExactDownloadDistinguishesVersionCodes) {
  const std::string metadata =
      MetadataRecord("2.736.1408", 2997, "APKJ",
                     "https://download.pureapk.com/wrong.apk") +
      MetadataRecord("2.736.1408", 2998, "APKJ",
                     "https://download.pureapk.com/right.apk");
  std::string error;
  const auto urls =
      ParseApkPureExactDownloadUrls(metadata, "2.736.1408", &error, 2998);
  ASSERT_TRUE(error.empty()) << error;
  ASSERT_EQ(urls.size(), 1U);
  EXPECT_EQ(urls.front(), "https://download.pureapk.com/right.apk");
}

TEST(ApkPureProviderTest, RepairsCachedArchivesBeforeTryingAnotherSource) {
  TemporaryDirectory temporary;
  const std::string good = std::string("PK\003\004") + "verified";
  const auto destination = temporary.root() / "candidate-1.apk";
  Write(destination, std::string("PK\003\004") + "corrupt");
  int downloads = 0;
  int validations = 0;
  ApkPureProvider provider(
      [](std::string_view) {
        HttpBytesResult result;
        result.bytes = MetadataRecord("2.742.1059", 3222, "APKJ",
                                       "https://download.pureapk.com/one.apk");
        return result;
      },
      [&](const HttpTransferRequest&, const auto& path, int) {
        ++downloads;
        Write(path, good);
        return HttpDownloadResult{};
      });
  const auto result = provider.DownloadVerified(
      {"2.742.1059", 3222, {}}, temporary.root(), -1,
      [&](const ProviderDownloadResult& archive) {
        ++validations;
        return ReadFile(archive.archives.front()) == good ? "" : "bad signature";
      });
  ASSERT_TRUE(result) << result.error;
  EXPECT_EQ(downloads, 1);
  EXPECT_EQ(validations, 2);
  EXPECT_EQ(ReadFile(destination), good);
}

TEST(ApkPureProviderTest, KeepsTheRejectionWhenALaterDownloadFails) {
  TemporaryDirectory temporary;
  int downloads = 0;
  ApkPureProvider provider(
      [](std::string_view) {
        HttpBytesResult result;
        result.bytes =
            MetadataRecord("2.742.1059", 3222, "APKJ",
                            "https://download.pureapk.com/one.apk") +
            MetadataRecord("2.742.1059", 3222, "APKJ",
                            "https://download.pureapk.com/two.apk");
        return result;
      },
      [&](const HttpTransferRequest&, const auto& path, int) {
        HttpDownloadResult result;
        if (++downloads == 1) {
          Write(path, std::string("PK\003\004") + "rejected");
        } else {
          result.error = "transfer timed out";
        }
        return result;
      });
  const auto result = provider.DownloadVerified(
      {"2.742.1059", 3222, {}}, temporary.root(), -1,
      [](const ProviderDownloadResult&) { return "bad signature"; });
  EXPECT_FALSE(result);
  EXPECT_EQ(downloads, 2);
  EXPECT_EQ(result.error, "bad signature");
}

TEST(ApkPureProviderTest, VerifiesAlternativeApksIndividually) {
  TemporaryDirectory temporary;
  int downloads = 0;
  ApkPureProvider provider(
      [](std::string_view) {
        HttpBytesResult result;
        result.bytes =
            MetadataRecord("2.742.1059", 3222, "APKJ",
                            "https://download.pureapk.com/one.apk") +
            MetadataRecord("2.742.1059", 3222, "APKJ",
                            "https://download.pureapk.com/two.apk");
        return result;
      },
      [&](const HttpTransferRequest&, const auto& path, int) {
        ++downloads;
        Write(path, std::string("PK\003\004") + std::to_string(downloads));
        return HttpDownloadResult{};
      });
  const auto result = provider.DownloadVerified(
      {"2.742.1059", 3222, {}}, temporary.root(), -1,
      [](const ProviderDownloadResult& archive) {
        EXPECT_EQ(archive.archives.size(), 1U);
        return archive.archives.front().filename() == "candidate-2.apk"
                   ? "" : "wrong architecture";
      });
  ASSERT_TRUE(result) << result.error;
  EXPECT_EQ(downloads, 2);
  EXPECT_FALSE(std::filesystem::exists(temporary.root() / "candidate-1.apk"));
  EXPECT_EQ(result.archives.front().filename(), "candidate-2.apk");
}

TEST(UpdateStateFileTest, ReplacesStateAndRejectsMalformedOrIndirectFiles) {
  TemporaryDirectory temporary;
  const auto state = temporary.root() / "update.json";
  EXPECT_TRUE(ReadStateFile(state).is_null());
  ASSERT_TRUE(WriteStateFile(state, {{"phase", "downloading"}}));
  ASSERT_TRUE(
      WriteStateFile(state, {{"phase", "ready"}, {"version_code", 2998}}));
  EXPECT_EQ(ReadStateFile(state)["phase"], "ready");
  Write(state, "{broken");
  EXPECT_TRUE(ReadStateFile(state).is_null());
  std::filesystem::remove(state);
  const auto target = temporary.root() / "target";
  Write(target, "{}");
  std::filesystem::create_symlink(target, state);
  EXPECT_TRUE(ReadStateFile(state).is_null());
}

TEST(UnsafeLatestRunnerTest, LaunchesCandidateWithUnapprovedEnvironment) {
  TemporaryDirectory temporary;
  const std::filesystem::path output = temporary.root() / "environment.txt";
  const std::filesystem::path arguments = temporary.root() / "arguments.txt";
  const std::filesystem::path runtime = temporary.root() / "runtime.sh";
  Write(runtime,
        "#!/bin/sh\n"
        "env | sort > \"$ENV_OUTPUT\"\n"
        "printf '%s\\n' \"$@\" > \"$ARGUMENT_OUTPUT\"\n");
  ASSERT_EQ(chmod(runtime.c_str(), 0700), 0);

  const std::filesystem::path payload = temporary.root() / "payload";
  Write(payload / "libroblox.so", "candidate");
  std::filesystem::create_directories(payload / "assets/content");
  const std::filesystem::path compatibility =
      temporary.root() / "compatibility.json";
  const std::filesystem::path profile = temporary.root() / "profile.json";
  Write(compatibility, "{}\n");
  Write(profile, "{}\n");

  UnsafeLatestRunOptions options;
  options.runtime_binary = runtime;
  options.payload_directory = payload;
  options.compatibility_manifest = compatibility;
  options.host_abi_profile = profile;
  options.inherited_environment = {
      "PATH=/usr/bin:/bin", "ENV_OUTPUT=" + output.string(),
      "ARGUMENT_OUTPUT=" + arguments.string(), "UNCHANGED=value",
      "ROBLOX_LIB_PATH=/stale/libroblox.so",
      "MOCKTAIL_HOST_ABI_APPROVAL_RECEIPT=/stale/approval.json",
      "MOCKTAIL_SKIP_UPDATE_CHECK=0",
  };

  const UnsafeLatestRunResult result = RunUnsafeLatestCandidate(options);
  ASSERT_TRUE(result) << result.error;
  const std::string environment = ReadFile(output);
  EXPECT_NE(environment.find("UNCHANGED=value\n"), std::string::npos);
  EXPECT_NE(environment.find("ROBLOX_LIB_PATH=" +
                             (payload / "libroblox.so").string() + "\n"),
            std::string::npos);
  EXPECT_NE(environment.find("MOCKTAIL_COMPATIBILITY_MANIFEST=" +
                             compatibility.string() + "\n"),
            std::string::npos);
  EXPECT_NE(environment.find("MOCKTAIL_HOST_ABI_PROFILE_FILE=" +
                             profile.string() + "\n"),
            std::string::npos);
  EXPECT_NE(environment.find("MOCKTAIL_HOST_ABI_CANARY=1\n"),
            std::string::npos);
  EXPECT_NE(environment.find("MOCKTAIL_ALLOW_CANDIDATE_HOST_ABI=1\n"),
            std::string::npos);
  EXPECT_NE(environment.find("MOCKTAIL_SKIP_UPDATE_CHECK=1\n"),
            std::string::npos);
  EXPECT_NE(environment.find("MOCKTAIL_UNSAFE_LATEST=1\n"),
            std::string::npos);
  EXPECT_EQ(environment.find("/stale/libroblox.so"), std::string::npos);
  EXPECT_EQ(environment.find("/stale/approval.json"), std::string::npos);
  EXPECT_EQ(ReadFile(arguments), "--windowed\n--allow-unverified-build\n");
}

TEST(HttpDownloadPolicyTest, RejectsCredentialsAndHostSuffixTricks) {
  const std::vector<std::string> hosts = {"pureapk.com"};
  EXPECT_TRUE(IsTrustedHttpsUrl("https://download.pureapk.com/a", hosts));
  EXPECT_FALSE(IsTrustedHttpsUrl("http://download.pureapk.com/a", hosts));
  EXPECT_FALSE(IsTrustedHttpsUrl("https://pureapk.com.attacker.test/a", hosts));
  EXPECT_FALSE(IsTrustedHttpsUrl("https://user@pureapk.com/a", hosts));
}

TEST(HttpDownloadPolicyTest, PointsAtTheDnsFaqWhenAHostDoesNotResolve) {
  // .invalid never resolves (RFC 6761), so this needs no network.
  HttpTransferRequest request;
  request.url = "https://nightcap-dns-test.invalid/a";
  request.allowed_hosts = {"nightcap-dns-test.invalid"};
  request.maximum_bytes = 1024;
  request.maximum_attempts = 1;
  request.retry_delay_ms = 0;
  const HttpBytesResult result = DownloadBytes(request);
  ASSERT_FALSE(result);
  EXPECT_NE(result.error.find("nightcap-dns-test.invalid"), std::string::npos)
      << result.error;
  EXPECT_NE(result.error.find("your DNS could not find this server"),
            std::string::npos)
      << result.error;
  EXPECT_NE(result.error.find("FAQ"), std::string::npos) << result.error;
}

TEST(HttpDownloadPolicyTest, PointsAtTheDnsFaqWhenAServerAnswersWithoutTls) {
  const std::string described = DescribeCurlFailure(
      CURLE_SSL_CONNECT_ERROR,
      "TLS connect error: error:0A00010B:SSL routines::wrong version number");
  EXPECT_NE(described.find("wrong version number"), std::string::npos)
      << described;
  EXPECT_NE(described.find("not HTTPS"), std::string::npos) << described;
  EXPECT_NE(described.find("FAQ"), std::string::npos) << described;

  const std::string other = DescribeCurlFailure(
      CURLE_SSL_CONNECT_ERROR, "TLS connect error: certificate expired");
  EXPECT_EQ(other, "TLS connect error: certificate expired");
}

// Providers that block a site drop, reset or redirect its connections.
TEST(HttpDownloadPolicyTest, PointsAtTheBlockedNetworkFaqWhenAServerIsCutOff) {
  const std::pair<int, const char*> blocked[] = {
      {CURLE_COULDNT_CONNECT,
       "Failed to connect to api.pureapk.com port 443 after 5001 ms"},
      {CURLE_OPERATION_TIMEDOUT, "Connection timed out after 5001 milliseconds"},
      {CURLE_RECV_ERROR, "Recv failure: Connection reset by peer"},
      {CURLE_GOT_NOTHING, "Empty reply from server"},
      {CURLE_SSL_CONNECT_ERROR, "Recv failure: Connection reset by peer"},
      {CURLE_SSL_CONNECT_ERROR,
       "TLS connect error: unexpected eof while reading"},
      {CURLE_PEER_FAILED_VERIFICATION,
       "SSL: no alternative certificate subject name matches target host"},
      {CURLE_PEER_FAILED_VERIFICATION,
       "SSL certificate problem: self-signed certificate"},
  };
  for (const auto& [code, message] : blocked) {
    const std::string described = DescribeCurlFailure(code, message);
    EXPECT_NE(described.find(message), std::string::npos) << described;
    EXPECT_NE(described.find("blocking"), std::string::npos) << described;
    EXPECT_NE(described.find("cannot reach the download server"),
              std::string::npos)
        << described;
  }
  EXPECT_EQ(DescribeCurlFailure(CURLE_WRITE_ERROR, "Failure writing output"),
            "Failure writing output");
  // Slow transfers and local clock or CA problems are not blocks.
  const std::pair<int, const char*> not_blocked[] = {
      {CURLE_OPERATION_TIMEDOUT,
       "Operation too slow. Less than 1024 bytes/sec transferred the last 60 "
       "seconds"},
      {CURLE_PEER_FAILED_VERIFICATION,
       "SSL certificate problem: certificate is not yet valid"},
      {CURLE_PEER_FAILED_VERIFICATION,
       "SSL certificate problem: unable to get local issuer certificate"},
  };
  for (const auto& [code, message] : not_blocked) {
    EXPECT_EQ(DescribeCurlFailure(code, message), message);
  }
}

TEST(ReadinessCanaryTest, PreservesEtc2DriverOverride) {
  TemporaryDirectory temporary;
  CanaryOptions options;
  options.runtime_binary = temporary.root() / "runtime";
  options.cache_root = temporary.root() / "cache";
  options.state_root = temporary.root() / "state";
  options.payload_directory = temporary.root() / "payload";
  options.timeout_seconds = 5;
  Write(options.runtime_binary,
        "#!/bin/sh\nprintf 'etc2=%s\\n' \"$vk_require_etc2\"\n");
  ASSERT_EQ(chmod(options.runtime_binary.c_str(), 0700), 0);
  for (const char* value : {"true", "false"}) {
    const pid_t child = fork();
    ASSERT_GE(child, 0);
    if (child == 0) {
      if (setenv("vk_require_etc2", value, 1) != 0) std::_Exit(1);
      const auto result = RunReadinessCanary(options);
      std::_Exit(result.exit_code == 0 &&
                          ReadFile(result.log_path) ==
                              std::string("etc2=") + value + "\n"
                      ? 0 : 2);
    }
    int status = 0;
    ASSERT_EQ(waitpid(child, &status, 0), child);
    ASSERT_TRUE(WIFEXITED(status));
    EXPECT_EQ(WEXITSTATUS(status), 0);
  }
}

TEST(ReadinessCanaryTest, ReportsTerminatingSignal) {
  TemporaryDirectory temporary;
  CanaryOptions options;
  options.runtime_binary = temporary.root() / "runtime";
  options.cache_root = temporary.root() / "cache";
  options.state_root = temporary.root() / "state";
  options.payload_directory = temporary.root() / "payload";
  options.timeout_seconds = 5;
  Write(options.runtime_binary, "#!/bin/sh\nkill -TERM $$\n");
  ASSERT_EQ(chmod(options.runtime_binary.c_str(), 0700), 0);

  const auto result = RunReadinessCanary(options);
  EXPECT_FALSE(result);
  EXPECT_EQ(result.exit_code, 128 + SIGTERM);
  EXPECT_EQ(result.error, "graphics canary exited with status " +
                             std::to_string(128 + SIGTERM));
}

TEST(ReadinessCanaryTest, ReportsTheFatalReasonFromTheLog) {
  TemporaryDirectory temporary;
  CanaryOptions options;
  options.runtime_binary = temporary.root() / "runtime";
  options.cache_root = temporary.root() / "cache";
  options.state_root = temporary.root() / "state";
  options.payload_directory = temporary.root() / "payload";
  options.timeout_seconds = 5;
  Write(options.runtime_binary,
        "#!/bin/sh\necho '  [warn] noise'\n"
        "echo '[FATAL] adapter could not load: libx.so.9 missing' >&2\n"
        "exit 1\n");
  ASSERT_EQ(chmod(options.runtime_binary.c_str(), 0700), 0);

  const auto result = RunReadinessCanary(options);
  EXPECT_FALSE(result);
  EXPECT_EQ(result.error,
            "graphics canary exited with status 1; "
            "adapter could not load: libx.so.9 missing");
}

TEST(ReadinessCanaryTest, AcceptsTeardownCrashAfterReadiness) {
  TemporaryDirectory temporary;
  CanaryOptions options;
  options.runtime_binary = temporary.root() / "runtime";
  options.cache_root = temporary.root() / "cache";
  options.state_root = temporary.root() / "state";
  options.payload_directory = temporary.root() / "payload";
  options.timeout_seconds = 5;
  Write(options.runtime_binary,
        "#!/bin/sh\n"
        "printf '%s\\n' "
        "'[compat] legacy binary patches: disabled' "
        "'[compat] signal-recovery handler disabled' "
        "'[compat] native allocator retained; host allocator bridges "
        "disabled' "
        "'[window] first Roblox Vulkan frame presented' "
        "'[window] vkQueuePresentKHR #240 window=0x1234' "
        "'[window] automatic exit requested 5000 ms after first present' "
        "'[main] window closed, shutting down' "
        "'[FLog::Graphics] Vulkan: Saved pipeline cache (178167 bytes, "
        "hash 1)'\n"
        "kill -SEGV $$\n");
  ASSERT_EQ(chmod(options.runtime_binary.c_str(), 0700), 0);

  const auto result = RunReadinessCanary(options);
  ASSERT_TRUE(result) << result.error;
  EXPECT_TRUE(result.teardown_crash);
  EXPECT_EQ(result.exit_code, 128 + SIGSEGV);
}

TEST(ReadinessCanaryTest, RejectsNonCrashExitAfterReadiness) {
  TemporaryDirectory temporary;
  CanaryOptions options;
  options.runtime_binary = temporary.root() / "runtime";
  options.cache_root = temporary.root() / "cache";
  options.state_root = temporary.root() / "state";
  options.payload_directory = temporary.root() / "payload";
  options.timeout_seconds = 5;
  Write(options.runtime_binary,
        "#!/bin/sh\n"
        "printf '%s\\n' "
        "'[compat] legacy binary patches: disabled' "
        "'[compat] signal-recovery handler disabled' "
        "'[compat] native allocator retained; host allocator bridges "
        "disabled' "
        "'[window] first Roblox Vulkan frame presented' "
        "'[window] vkQueuePresentKHR #240 window=0x1234' "
        "'[window] automatic exit requested 5000 ms after first present' "
        "'[main] window closed, shutting down'\n"
        "exit 1\n");
  ASSERT_EQ(chmod(options.runtime_binary.c_str(), 0700), 0);

  const auto result = RunReadinessCanary(options);
  EXPECT_FALSE(result);
  EXPECT_FALSE(result.teardown_crash);
  EXPECT_EQ(result.exit_code, 1);
}

TEST(ReadinessCanaryTest, RejectsCrashBeforeReadinessCompletes) {
  TemporaryDirectory temporary;
  CanaryOptions options;
  options.runtime_binary = temporary.root() / "runtime";
  options.cache_root = temporary.root() / "cache";
  options.state_root = temporary.root() / "state";
  options.payload_directory = temporary.root() / "payload";
  options.timeout_seconds = 5;
  Write(options.runtime_binary,
        "#!/bin/sh\n"
        "printf '%s\\n' "
        "'[compat] legacy binary patches: disabled' "
        "'[compat] signal-recovery handler disabled' "
        "'[compat] native allocator retained; host allocator bridges "
        "disabled' "
        "'[window] first Roblox Vulkan frame presented' "
        "'[window] vkQueuePresentKHR #12 window=0x1234'\n"
        "kill -SEGV $$\n");
  ASSERT_EQ(chmod(options.runtime_binary.c_str(), 0700), 0);

  const auto result = RunReadinessCanary(options);
  EXPECT_FALSE(result);
  EXPECT_FALSE(result.teardown_crash);
  EXPECT_EQ(result.exit_code, 128 + SIGSEGV);
  // The reason the crash was not accepted as a teardown crash is kept.
  EXPECT_EQ(result.error, "graphics canary exited with status " +
                             std::to_string(128 + SIGSEGV) +
                             "; graphics readiness marker is missing: "
                             "[window] automatic exit requested");
}

TEST(ReadinessCanaryTest, TeardownCrashLogStillRequiresRealEvidence) {
  const std::string crashed =
      "[compat] legacy binary patches: disabled\n"
      "[compat] signal-recovery handler disabled\n"
      "[compat] native allocator retained; host allocator bridges disabled\n"
      "[window] first Roblox Vulkan frame presented\n"
      "[window] vkQueuePresentKHR #240 window=0x1234\n"
      "[window] automatic exit requested 5000 ms after first present\n"
      "[main] window closed, shutting down\n"
      "[FLog::Graphics] Vulkan: Saved pipeline cache (178167 bytes, "
      "hash 1)\n";
  std::string error;
  EXPECT_TRUE(ValidateTeardownCrashLog(CanaryGraphicsBackend::kDirectVulkan,
                                       crashed, &error))
      << error;
  error.clear();
  EXPECT_FALSE(ValidateReadinessLog(CanaryGraphicsBackend::kDirectVulkan,
                                    crashed, &error));

  std::string no_auto_exit = crashed;
  const std::string exit_marker =
      "[window] automatic exit requested 5000 ms after first present\n"
      "[main] window closed, shutting down\n";
  no_auto_exit.erase(no_auto_exit.find(exit_marker), exit_marker.size());
  error.clear();
  EXPECT_FALSE(ValidateTeardownCrashLog(CanaryGraphicsBackend::kDirectVulkan,
                                        no_auto_exit, &error));

  error.clear();
  EXPECT_FALSE(ValidateTeardownCrashLog(
      CanaryGraphicsBackend::kDirectVulkan, crashed + "[FATAL] boom\n",
      &error));

  const std::string fmod_submission =
      "[nightcap][audio] fmod_java first_submission submitted_buffers=4 "
      "submitted_bytes=16384 consumed_buffers=0 consumed_bytes=0 "
      "discarded_buffers=0 discarded_bytes=0 pending_buffers=4\n";
  error.clear();
  EXPECT_FALSE(ValidateTeardownCrashLog(
      CanaryGraphicsBackend::kDirectVulkan, crashed + fmod_submission,
      &error));

  const std::string fmod_consumed =
      fmod_submission +
      "[nightcap][audio] fmod_java first_consumption submitted_buffers=4 "
      "submitted_bytes=16384 consumed_buffers=1 consumed_bytes=4096 "
      "discarded_buffers=0 discarded_bytes=0 pending_buffers=3\n";
  error.clear();
  EXPECT_TRUE(ValidateTeardownCrashLog(
      CanaryGraphicsBackend::kDirectVulkan, crashed + fmod_consumed,
      &error))
      << error;

  error.clear();
  EXPECT_FALSE(ValidateTeardownCrashLog(
      CanaryGraphicsBackend::kDirectVulkan,
      crashed + fmod_consumed +
          "[nightcap][audio] fmod_java write_failed reason=test\n",
      &error));
}

TEST(ReadinessCanaryTest, AcceptsRealPresentWithoutShaderPackSummary) {
  const std::string valid =
      "[compat] legacy binary patches: disabled\n"
      "[compat] signal-recovery handler disabled\n"
      "[compat] native allocator retained; host allocator bridges disabled\n"
      "[window] vkQueuePresentKHR #240 window=0x1234\n"
      "[window] first Roblox Vulkan frame presented\n"
      "[vulkan] SDL WSI adapter shut down\n"
      "[main] Roblox lifecycle shutdown: Stopped\n";
  std::string error;
  EXPECT_TRUE(ValidateReadinessLog(CanaryGraphicsBackend::kDirectVulkan,
                                   valid, &error))
      << error;
  error.clear();
  EXPECT_FALSE(ValidateReadinessLog(CanaryGraphicsBackend::kDirectVulkan,
                                    valid + "[FATAL] crash\n", &error));

  const std::string missing_real_present =
      "[compat] legacy binary patches: disabled\n"
      "[compat] signal-recovery handler disabled\n"
      "[compat] native allocator retained; host allocator bridges disabled\n"
      "Loaded 2988 shaders from pack vulkan_mobile\n"
      "[window] first Roblox Vulkan frame presented\n"
      "[vulkan] SDL WSI adapter shut down\n"
      "[main] Roblox lifecycle shutdown: Stopped\n";
  error.clear();
  EXPECT_FALSE(ValidateReadinessLog(CanaryGraphicsBackend::kDirectVulkan,
                                    missing_real_present, &error));
  EXPECT_NE(error.find("real queue present"), std::string::npos);
}

// 2.749 moved voice chat into a library the payload lacked. It still reached
// the home screen and passed, and voice chat never connected.
TEST(ReadinessCanaryTest, RejectsALibraryRobloxCouldNotLoad) {
  const std::string valid =
      "[compat] legacy binary patches: disabled\n"
      "[compat] signal-recovery handler disabled\n"
      "[compat] native allocator retained; host allocator bridges disabled\n"
      "[window] vkQueuePresentKHR #240 window=0x1234\n"
      "[window] first Roblox Vulkan frame presented\n"
      "[vulkan] SDL WSI adapter shut down\n"
      "[main] Roblox lifecycle shutdown: Stopped\n";
  const std::string missing =
      "[W/RBXWebRTC] librobloxwebrtc.so not available: dlopen failed: "
      "library \"librobloxwebrtc.so\" not found\n";
  std::string error;
  EXPECT_FALSE(ValidateReadinessLog(CanaryGraphicsBackend::kDirectVulkan,
                                    valid + missing, &error));
  EXPECT_NE(error.find("librobloxwebrtc.so"), std::string::npos) << error;
}

TEST(ReadinessCanaryTest, ValidatesRealOpenGlEsThreeSwap) {
  const std::string valid =
      "[compat] legacy binary patches: disabled\n"
      "[compat] signal-recovery handler disabled\n"
      "[compat] native allocator retained; host allocator bridges disabled\n"
      "[window] OpenGL ES context version=3.2\n"
      "[window] EGL context and surface initialized via SDL3\n"
      "[window] SwapBuffers #1 window=0x1234\n"
      "[window] first Roblox frame presented\n"
      "[main] Roblox lifecycle shutdown: Stopped\n";
  std::string error;
  EXPECT_TRUE(ValidateReadinessLog(CanaryGraphicsBackend::kOpenGlEs, valid,
                                   &error))
      << error;

  std::string gles2 = valid;
  gles2.replace(gles2.find("version=3.2"), std::string("version=3.2").size(),
                "version=2.0");
  error.clear();
  EXPECT_FALSE(ValidateReadinessLog(CanaryGraphicsBackend::kOpenGlEs, gles2,
                                    &error));
  EXPECT_NE(error.find("version=3."), std::string::npos);

  std::string missing_swap = valid;
  const std::string swap_marker =
      "[window] SwapBuffers #1 window=0x1234\n";
  missing_swap.erase(missing_swap.find(swap_marker), swap_marker.size());
  error.clear();
  EXPECT_FALSE(ValidateReadinessLog(CanaryGraphicsBackend::kOpenGlEs,
                                    missing_swap, &error));
  EXPECT_NE(error.find("real EGL swap"), std::string::npos);
}

TEST(ReadinessCanaryTest, MapsWindowBackendsToTheirPresentPath) {
  CanaryGraphicsBackend backend = CanaryGraphicsBackend::kDirectVulkan;
  EXPECT_TRUE(ParseCanaryGraphicsBackend("direct-vulkan", &backend));
  EXPECT_EQ(backend, CanaryGraphicsBackend::kDirectVulkan);
  EXPECT_TRUE(ParseCanaryGraphicsBackend("opengl", &backend));
  EXPECT_EQ(backend, CanaryGraphicsBackend::kOpenGlEs);
  EXPECT_TRUE(ParseCanaryGraphicsBackend("angle-vulkan", &backend));
  EXPECT_EQ(backend, CanaryGraphicsBackend::kAngleVulkan);
  EXPECT_EQ(CanaryGraphicsBackendName(backend), "angle-vulkan");
  EXPECT_FALSE(ParseCanaryGraphicsBackend("unknown", &backend));
}

TEST(ZipArchiveTest, ExtractsSelectedPrefixInOneSequentialPass) {
  TemporaryDirectory temporary;
  const std::filesystem::path archive = temporary.root() / "fixture.zip";
  ASSERT_TRUE(CreateZip(archive));
  std::size_t files = 0;
  std::string error;
  const std::filesystem::path output = temporary.root() / "output";
  ASSERT_TRUE(
      ExtractZipPrefix(archive, "assets/", output, 1024, &files, &error))
      << error;
  EXPECT_EQ(files, 2);
  EXPECT_EQ(ReadFile(output / "content/first.txt"), "first");
  EXPECT_EQ(ReadFile(output / "nested/second.txt"), "second");
  EXPECT_FALSE(std::filesystem::exists(output / "ignored.txt"));
}

std::vector<SupportedPayloadProfile> CatalogFixture() {
  return {
      {"2.725.1142", 2546, "d0cb1fa0deb3d9161b4cd77530cbcd2e50de3a21"},
      {"2.727.1199", 2628, "1686400865ae0e408cd7bd67de7a439625c6fd13"},
      {"2.734.917", 2908, "63c5109637b7d7b2bdb8ed8f858023ff5ef49326"},
  };
}

PayloadStoreResult InstalledFixture(std::string_view version_name,
                                    std::uint64_t version_code) {
  PayloadStoreResult installed;
  installed.payload_id = std::to_string(version_code) + "-" +
                         std::string(40, 'a');
  installed.version_name = version_name;
  installed.version_code = version_code;
  return installed;
}

class CoordinatorProvider final : public ApkProvider {
 public:
  ProviderVersion latest{"2.200.0", 200, {}};
  mutable int downloads = 0;
  mutable int checks = 0;
  mutable std::vector<std::uint64_t> requested_versions;
  std::string_view name() const override { return "fixture"; }
  ProviderVersion CheckLatest() const override {
    ++checks;
    return latest;
  }
  ProviderDownloadResult DownloadExact(const ProviderVersion& version,
                                       const std::filesystem::path&,
                                       int) const override {
    ++downloads;
    requested_versions.push_back(version.version_code);
    return {{}, "fixture", "network unavailable"};
  }
};

// Keys of the updater's retry store in update.json that start with `prefix`.
std::vector<std::string> RetryKeys(const std::filesystem::path& data_root,
                                   std::string_view prefix) {
  std::vector<std::string> keys;
  const auto state = ReadStateFile(data_root / "update.json");
  if (!state.is_object() || !state.contains("retry_after")) return keys;
  for (const auto& entry : state["retry_after"].items()) {
    if (entry.key().compare(0, prefix.size(), prefix) == 0)
      keys.push_back(entry.key());
  }
  return keys;
}

class UpdateCoordinatorDownloadTest : public ::testing::Test {
 protected:
  void SetUp() override {
    paths.data_root = temporary.root() / "store";
    paths.cache_root = temporary.root() / "cache";
    paths.state_root = temporary.root() / "state";
    paths.config_file = temporary.root() / "config.yaml";
    paths.compatibility_manifest = temporary.root() / "compatibility.json";
    nlohmann::json profiles = nlohmann::json::array();
    for (const unsigned code : {100U, 200U}) {
      const std::string build_id(40, code == 100 ? 'a' : 'b');
      profiles.push_back({{"version_name", "2." + std::to_string(code) + ".0"},
                          {"version_code", code},
                          {"abi", compat::kGuestAbi},
                          {"elf_build_id", build_id},
                          {"status", "supported"},
                          {"default_allowed", true},
                          {"allow_legacy_binary_patches", false}});
      const auto prepared = temporary.root() / std::to_string(code);
      Write(prepared / "libroblox.so", "library-" + std::to_string(code));
      Write(prepared / "sober_apk/base.apk", "base");
      Write(prepared / "sober_apk" / compat::kGuestSplitApkFile, "split");
      Write(prepared / "assets/content/fixture", "asset");
      std::size_t asset_count = 0;
      const auto asset_hash = HashAssetTree(prepared / "assets", &asset_count);
      const nlohmann::json metadata = {
          {"schema_version", 1},
          {"package", "com.roblox.client"},
          {"version_name", "2." + std::to_string(code) + ".0"},
          {"version_code", code},
          {"elf_build_id", build_id},
          {"sha256",
           {{"libroblox", HashRegularFile(prepared / "libroblox.so")},
            {"base_apk", HashRegularFile(prepared / "sober_apk/base.apk")},
            {std::string(compat::kGuestSplitApkHashKey),
             HashRegularFile(prepared / "sober_apk" /
                             compat::kGuestSplitApkFile)}}},
          {"assets",
           {{"file_count", asset_count}, {"sha256_tree", asset_hash}}}};
      Write(prepared / "roblox_payload.json", metadata.dump());
      PayloadStore store(paths.data_root, paths.compatibility_manifest);
      const auto staged = store.Stage(prepared);
      ASSERT_TRUE(staged) << staged.error;
    }
    Write(paths.compatibility_manifest,
          nlohmann::json{{"schema_version", 1}, {"profiles", profiles}}.dump());
    PayloadStore store(paths.data_root, paths.compatibility_manifest);
    ASSERT_TRUE(store.Promote("100-" + std::string(40, 'a')));
  }

  TemporaryDirectory temporary;
  UpdatePaths paths;
  CoordinatorProvider provider;
};

TEST_F(UpdateCoordinatorDownloadTest,
       BackgroundDownloadNeverPromotesOrRunsCanaries) {
  const auto original = ReadFile(paths.data_root / "current.json");
  UpdateRequest request;
  request.download_only = true;
  const auto result = RunUpdate(paths, request, &provider);
  ASSERT_TRUE(result) << result.error;
  EXPECT_FALSE(result.changed);
  EXPECT_TRUE(result.stale);
  EXPECT_EQ(ReadFile(paths.data_root / "current.json"), original);
  EXPECT_EQ(provider.downloads, 0);
  const auto state = ReadStateFile(paths.data_root / "update.json");
  EXPECT_EQ(state["phase"], "ready");
  EXPECT_EQ(state["latest_downloaded"]["version_code"], 200);
  EXPECT_EQ(state["active"]["version_code"], 100);
}

// A working Roblox starts at once; Home's Update installs the newer one.
TEST_F(UpdateCoordinatorDownloadTest, StartupKeepsAWorkingRobloxUntilAsked) {
  const auto original = ReadFile(paths.data_root / "current.json");
  const auto attempts = temporary.root() / "attempts";
  paths.runtime_binary = std::filesystem::read_symlink("/proc/self/exe");
  paths.runtime_launcher = temporary.root() / "canary.sh";
  Write(paths.runtime_launcher,
        "#!/bin/sh\nprintf x >> '" + attempts.string() + "'\nexit 0\n");
  ASSERT_EQ(chmod(paths.runtime_launcher.c_str(), 0700), 0);
  UpdateRequest request;
  request.startup_preflight = true;
  const auto kept = RunUpdate(paths, request, &provider);
  ASSERT_TRUE(kept) << kept.error;
  EXPECT_FALSE(kept.changed);
  EXPECT_EQ(ReadFile(paths.data_root / "current.json"), original);
  EXPECT_EQ(provider.downloads, 0);
  EXPECT_FALSE(std::filesystem::exists(attempts));

  request.install_waiting = true;
  const auto installed = RunUpdate(paths, request, &provider);
  ASSERT_TRUE(installed) << installed.error;
  EXPECT_TRUE(installed.changed);
  EXPECT_NE(ReadFile(paths.data_root / "current.json"), original);
}

// Roblox refuses the installed build: startup looks for the newest even when
// the background run never downloaded it.
TEST_F(UpdateCoordinatorDownloadTest, InstallWaitingFetchesTheNewestRelease) {
  PayloadStore store(paths.data_root, paths.compatibility_manifest);
  ASSERT_TRUE(store.Promote("200-" + std::string(40, 'b')));
  provider.latest = {"2.300.0", 300, {}};
  UpdateRequest request;
  request.startup_preflight = true;
  request.install_waiting = true;
  const auto result = RunUpdate(paths, request, &provider);
  ASSERT_TRUE(result) << result.error;
  EXPECT_EQ(provider.checks, 1);
  EXPECT_EQ(provider.requested_versions, std::vector<std::uint64_t>({300}));
}

// A staged update whose test launch fails is installed all the same, tested
// once, and an ordinary startup never asks the provider for the latest version.
TEST_F(UpdateCoordinatorDownloadTest,
       StartupInstallsAStagedUpdateEvenWhenItsTestFails) {
  const auto original = ReadFile(paths.data_root / "current.json");
  const auto attempts = temporary.root() / "attempts";
  paths.runtime_binary = std::filesystem::read_symlink("/proc/self/exe");
  paths.runtime_launcher = temporary.root() / "canary.sh";
  Write(paths.runtime_launcher,
        "#!/bin/sh\nprintf x >> '" + attempts.string() + "'\nexit 1\n");
  ASSERT_EQ(chmod(paths.runtime_launcher.c_str(), 0700), 0);
  UpdateRequest request;
  request.startup_preflight = true;
  request.install_waiting = true;
  const auto first = RunUpdate(paths, request, &provider);
  ASSERT_TRUE(first) << first.error;
  EXPECT_TRUE(first.changed);
  EXPECT_FALSE(first.stale);
  EXPECT_NE(first.message.find("failed its test launch"), std::string::npos)
      << first.message;
  EXPECT_NE(ReadFile(paths.data_root / "current.json"), original);
  const int checks = provider.checks;
  request.install_waiting = false;
  const auto second = RunUpdate(paths, request, &provider);
  ASSERT_TRUE(second) << second.error;
  EXPECT_FALSE(second.changed);
  EXPECT_EQ(provider.checks, checks);
  // Without a window, then with one; not tested again after that.
  EXPECT_EQ(ReadFile(attempts), "xx");
  EXPECT_EQ(RetryKeys(paths.data_root, "rejected:").size(), 0U);
  const auto state = ReadStateFile(paths.data_root / "update.json");
  EXPECT_EQ(state["active"]["version_code"], 200);
  ASSERT_TRUE(state.contains("latest_rejected"));
  EXPECT_EQ(state["latest_rejected"]["version_code"], 200);
  EXPECT_EQ(state["latest_rejected"]["runtime_build_id"],
            compat::ReadElfBuildId(paths.runtime_binary.string()).build_id);
}

// A failed fresh install names why, and tries no older build after it.
TEST_F(UpdateCoordinatorDownloadTest, AFailedInstallNamesTheReason) {
  std::filesystem::remove(paths.data_root / "current.json");
  provider.latest = {"2.300.0", 300, {}};
  paths.runtime_binary = std::filesystem::read_symlink("/proc/self/exe");
  paths.runtime_launcher = temporary.root() / "canary.sh";
  Write(paths.runtime_launcher, "#!/bin/sh\nexit 1\n");
  ASSERT_EQ(chmod(paths.runtime_launcher.c_str(), 0700), 0);
  const auto result = RunUpdate(paths, UpdateRequest{}, &provider);
  ASSERT_FALSE(result);
  EXPECT_NE(result.error.find("2.300.0"), std::string::npos) << result.error;
  EXPECT_NE(result.error.find("network unavailable"), std::string::npos)
      << result.error;
  EXPECT_EQ(result.error.find("2.200.0"), std::string::npos) << result.error;
  EXPECT_EQ(provider.requested_versions, (std::vector<std::uint64_t>{300}));
}


TEST_F(UpdateCoordinatorDownloadTest,
       ActivatesDownloadedReleaseWhenMetadataIsUnavailable) {
  UpdateRequest request;
  request.download_only = true;
  ASSERT_TRUE(RunUpdate(paths, request, &provider));
  provider.latest.error = "offline";
  request.download_only = false;
  request.run_canary = false;
  const auto result = RunUpdate(paths, request, &provider);
  ASSERT_TRUE(result) << result.error;
  EXPECT_TRUE(result.changed);
  EXPECT_FALSE(result.stale);
  EXPECT_EQ(provider.downloads, 0);
  const auto state = ReadStateFile(paths.data_root / "update.json");
  EXPECT_EQ(state["metadata_status"], "unavailable");
  EXPECT_EQ(state["active"]["version_code"], 200);
  EXPECT_TRUE(std::filesystem::exists(paths.data_root / "previous_good.json"));
}

TEST_F(UpdateCoordinatorDownloadTest,
       FreshStartupDownloadsOnlyTheSupportedVersion) {
  paths.data_root = temporary.root() / "fresh-store";
  provider.latest = {"2.999.0", 999, {}};
  UpdateRequest request;
  request.startup_preflight = true;
  const auto result = RunUpdate(paths, request, &provider);
  EXPECT_FALSE(result);
  EXPECT_EQ(provider.checks, 0);
  // No older build follows when the pinned one cannot be had.
  EXPECT_EQ(provider.requested_versions, (std::vector<std::uint64_t>{200}));
  EXPECT_EQ(ReadStateFile(paths.data_root / "update.json")["metadata_status"],
            "deferred");
}

// Being behind the pin leaves the update blocked, but only a newer Roblox
// actually seen published means joins can be refused.
TEST_F(UpdateCoordinatorDownloadTest, OnlyAPublishedReleaseMakesTheInstallOutdated) {
  // A pin the mirror cannot serve yet keeps the installed build.
  auto catalog = ReadStateFile(paths.compatibility_manifest);
  catalog["profiles"].push_back({{"version_name", "2.300.0"},
                                 {"version_code", 300},
                                 {"abi", compat::kGuestAbi},
                                 {"elf_build_id", std::string(40, 'c')},
                                 {"status", "supported"},
                                 {"default_allowed", true},
                                 {"allow_legacy_binary_patches", false}});
  Write(paths.compatibility_manifest, catalog.dump());
  UpdateRequest startup;
  startup.startup_preflight = true;
  auto result = RunUpdate(paths, startup, &provider);
  ASSERT_TRUE(result) << result.error;
  EXPECT_TRUE(result.stale);
  EXPECT_FALSE(result.outdated);

  UpdateRequest background;
  background.download_only = true;
  ASSERT_TRUE(RunUpdate(paths, background, &provider));
  result = RunUpdate(paths, startup, &provider);
  ASSERT_TRUE(result) << result.error;
  EXPECT_TRUE(result.outdated);
}

// A pin that cannot be downloaded, say because the network blocks the
// provider, is retried hours later, not on every launch.
TEST_F(UpdateCoordinatorDownloadTest, StartupBacksOffAPinThatCannotBeDownloaded) {
  auto catalog = ReadStateFile(paths.compatibility_manifest);
  catalog["profiles"].push_back({{"version_name", "2.300.0"},
                                 {"version_code", 300},
                                 {"abi", compat::kGuestAbi},
                                 {"elf_build_id", std::string(40, 'c')},
                                 {"status", "supported"},
                                 {"default_allowed", true},
                                 {"allow_legacy_binary_patches", false}});
  Write(paths.compatibility_manifest, catalog.dump());
  PayloadStore store(paths.data_root, paths.compatibility_manifest);
  ASSERT_TRUE(store.Promote("200-" + std::string(40, 'b')));
  UpdateRequest startup;
  startup.startup_preflight = true;
  startup.install_waiting = true;
  for (int launch = 1; launch <= 2; ++launch) {
    const auto result = RunUpdate(paths, startup, &provider);
    ASSERT_TRUE(result) << result.error;
    EXPECT_NE(result.message.find("2.300.0"), std::string::npos)
        << result.message;
  }
  EXPECT_EQ(provider.requested_versions, (std::vector<std::uint64_t>{300}));
  // An update the user asks for still tries.
  ASSERT_TRUE(RunUpdate(paths, UpdateRequest{}, &provider));
  EXPECT_EQ(provider.requested_versions,
            (std::vector<std::uint64_t>{300, 300}));
  // So does startup once the wait is over.
  auto state = ReadStateFile(paths.data_root / "update.json");
  ASSERT_TRUE(state["retry_after"].contains("download:300")) << state.dump();
  auto& at = state["retry_after"]["download:300"]["at"];
  at = at.get<std::int64_t>() - 7 * 3600;
  ASSERT_TRUE(WriteStateFile(paths.data_root / "update.json", state));
  ASSERT_TRUE(RunUpdate(paths, startup, &provider));
  EXPECT_EQ(provider.requested_versions,
            (std::vector<std::uint64_t>{300, 300, 300}));
}

// Stable 0.6.0 shares this data and still keeps download failures in
// update.json and probation failures as rejections/*.txt. Both are read into
// the one store, expired ones dropped, and left in place for stable.
TEST_F(UpdateCoordinatorDownloadTest, ReadsTheStableBuildsBackoffsAndKeepsThem) {
  const std::int64_t now = std::time(nullptr);
  auto state = ReadStateFile(paths.data_root / "update.json");
  if (!state.is_object()) state = nlohmann::json::object();
  state["download_failed"] = {{"300", now - 3000},
                              {"301", now - 60},
                              {"302", now - 7 * 3600}};
  // Recorded later by this build; stable's older time must not shorten it.
  state["retry_after"]["download:300"] = {{"at", now - 10}, {"reason", "x"}};
  ASSERT_TRUE(WriteStateFile(paths.data_root / "update.json", state));
  const std::string marker = "200-" + std::string(40, 'b') + "-runtime-hash";
  const auto marker_file =
      paths.data_root / "rejections" / (marker + "-direct-vulkan.txt");
  Write(marker_file, "graphics canary exited with status 1\n");

  UpdateRequest startup;
  startup.startup_preflight = true;
  startup.install_waiting = true;
  ASSERT_TRUE(RunUpdate(paths, startup, &provider));

  state = ReadStateFile(paths.data_root / "update.json");
  EXPECT_EQ(RetryKeys(paths.data_root, "download:"),
            (std::vector<std::string>{"download:300", "download:301"}));
  EXPECT_EQ(state["retry_after"]["download:300"]["at"], now - 10);
  const auto rejected = RetryKeys(paths.data_root, "rejected:");
  ASSERT_EQ(rejected.size(), 1U);
  EXPECT_EQ(rejected[0], "rejected:" + marker + "-direct-vulkan");
  EXPECT_EQ(state["retry_after"][rejected[0]]["reason"],
            "graphics canary exited with status 1");
  EXPECT_EQ(state["download_failed"]["301"], now - 60) << state.dump();
  EXPECT_TRUE(std::filesystem::is_regular_file(marker_file));
}

// Startup never learns the latest version; old payloads still go.
TEST_F(UpdateCoordinatorDownloadTest, UpToDateStartupCollectsSupersededPayloads) {
  PayloadStore store(paths.data_root, paths.compatibility_manifest);
  ASSERT_TRUE(store.Promote("200-" + std::string(40, 'b')));
  const auto superseded =
      paths.data_root / "payloads" / ("50-" + std::string(40, 'c'));
  Write(superseded / "libroblox.so", "payload bytes");
  UpdateRequest request;
  request.startup_preflight = true;
  const auto result = RunUpdate(paths, request, &provider);
  ASSERT_TRUE(result) << result.error;
  EXPECT_EQ(provider.checks, 0);
  EXPECT_FALSE(std::filesystem::exists(superseded));
  EXPECT_TRUE(std::filesystem::exists(paths.data_root / "payloads" /
                                      ("100-" + std::string(40, 'a'))));
}

TEST_F(UpdateCoordinatorDownloadTest, UpToDateStartupRemovesAnInterruptedDownload) {
  PayloadStore store(paths.data_root, paths.compatibility_manifest);
  ASSERT_TRUE(store.Promote("200-" + std::string(40, 'b')));
  const auto downloads = paths.cache_root / "downloads/native-updater";
  Write(downloads / ".update-killed/candidate-1/base.apk", "partial");
  Write(downloads / "archives/x86_64-200/base.apk", "kept");
  UpdateRequest request;
  request.startup_preflight = true;
  ASSERT_TRUE(RunUpdate(paths, request, &provider));
  EXPECT_FALSE(std::filesystem::exists(downloads / ".update-killed"));
  EXPECT_TRUE(
      std::filesystem::exists(downloads / "archives/x86_64-200/base.apk"));
}

TEST_F(UpdateCoordinatorDownloadTest, RunnableStartupDoesNotDependOnTheNetwork) {
  PayloadStore store(paths.data_root, paths.compatibility_manifest);
  ASSERT_TRUE(store.Promote("200-" + std::string(40, 'b')));
  provider.latest = {{}, 0, "offline"};
  UpdateRequest request;
  request.startup_preflight = true;
  const auto result = RunUpdate(paths, request, &provider);
  ASSERT_TRUE(result) << result.error;
  EXPECT_FALSE(result.changed);
  EXPECT_EQ(provider.checks, 0);
  EXPECT_EQ(provider.downloads, 0);
  EXPECT_EQ(ReadStateFile(paths.data_root / "update.json")["phase"], "current");
}

TEST_F(UpdateCoordinatorDownloadTest,
       DisabledAutomaticUpdatesDoNotDownloadOrActivate) {
  Write(paths.config_file, "updates:\n  automatic: false\n");
  const auto original = ReadFile(paths.data_root / "current.json");
  UpdateRequest request;
  request.download_only = true;
  ASSERT_TRUE(RunUpdate(paths, request, &provider));
  EXPECT_EQ(provider.downloads, 0);
  EXPECT_EQ(ReadFile(paths.data_root / "current.json"), original);
  EXPECT_EQ(ReadStateFile(paths.data_root / "update.json")["phase"],
            "disabled");
}

// A nightly sharing this data activated a Roblox version this build's catalog
// lacks. With updates off, start the version it ran before instead of failing.
TEST_F(UpdateCoordinatorDownloadTest,
       DisabledUpdatesFallBackToThePreviousVersionThisBuildSupports) {
  const std::string newer = "200-" + std::string(40, 'b');
  const std::string older = "100-" + std::string(40, 'a');
  {
    PayloadStore store(paths.data_root, paths.compatibility_manifest);
    ASSERT_TRUE(store.Promote(newer));
  }
  auto catalog = nlohmann::json::parse(ReadFile(paths.compatibility_manifest));
  catalog["profiles"].erase(1);
  Write(paths.compatibility_manifest, catalog.dump());
  Write(paths.config_file, "updates:\n  automatic: false\n");

  UpdateRequest request;
  request.startup_preflight = true;
  const auto result = RunUpdate(paths, request, &provider);

  ASSERT_TRUE(result) << result.error;
  EXPECT_EQ(result.payload_id, older);
  EXPECT_EQ(provider.downloads, 0);
  EXPECT_EQ(
      nlohmann::json::parse(ReadFile(paths.data_root / "current.json"))
          ["payload_id"],
      older);
}

TEST_F(UpdateCoordinatorDownloadTest,
       DisabledUpdatesKeepTheCurrentVersionWhenThePreviousOneIsBroken) {
  const std::string newer = "200-" + std::string(40, 'b');
  const std::string older = "100-" + std::string(40, 'a');
  {
    PayloadStore store(paths.data_root, paths.compatibility_manifest);
    ASSERT_TRUE(store.Promote(newer));
  }
  auto catalog = nlohmann::json::parse(ReadFile(paths.compatibility_manifest));
  catalog["profiles"].erase(1);
  Write(paths.compatibility_manifest, catalog.dump());
  Write(paths.config_file, "updates:\n  automatic: false\n");
  const auto library = paths.data_root / "payloads" / older / "libroblox.so";
  std::filesystem::permissions(library, std::filesystem::perms::owner_write,
                               std::filesystem::perm_options::add);
  Write(library, "corrupt");
  const auto original = ReadFile(paths.data_root / "current.json");

  UpdateRequest request;
  request.startup_preflight = true;
  const auto result = RunUpdate(paths, request, &provider);

  EXPECT_FALSE(result);
  EXPECT_EQ(ReadFile(paths.data_root / "current.json"), original);
}

TEST_F(UpdateCoordinatorDownloadTest, RedownloadsACorruptedStagedCandidate) {
  const auto original = ReadFile(paths.data_root / "current.json");
  const auto library = paths.data_root / "payloads" /
                       ("200-" + std::string(40, 'b')) / "libroblox.so";
  std::filesystem::permissions(library, std::filesystem::perms::owner_write,
                               std::filesystem::perm_options::add);
  Write(library, "corrupt");
  UpdateRequest request;
  request.download_only = true;
  const auto result = RunUpdate(paths, request, &provider);
  EXPECT_TRUE(result);
  EXPECT_TRUE(result.stale);
  EXPECT_EQ(provider.downloads, 1);
  EXPECT_EQ(ReadFile(paths.data_root / "current.json"), original);
  EXPECT_EQ(ReadStateFile(paths.data_root / "update.json")["phase"], "blocked");
}

// An interrupted download is kept so it can resume, but only for the release
// being downloaded now.
TEST_F(UpdateCoordinatorDownloadTest, DropsArchivesOfOtherReleases) {
  const auto archives = paths.cache_root / "downloads/native-updater/archives";
  const auto older = archives / (std::string(compat::kGuestAbi) + "-150");
  Write(older / "archive-0.apk", "partial");
  const auto library = paths.data_root / "payloads" /
                       ("200-" + std::string(40, 'b')) / "libroblox.so";
  std::filesystem::permissions(library, std::filesystem::perms::owner_write,
                               std::filesystem::perm_options::add);
  Write(library, "corrupt");
  UpdateRequest request;
  request.download_only = true;
  RunUpdate(paths, request, &provider);
  ASSERT_EQ(provider.downloads, 1);
  EXPECT_FALSE(std::filesystem::exists(older));
}

TEST_F(UpdateCoordinatorDownloadTest,
       PreservesObservedVersionWhenProviderRegresses) {
  UpdateRequest request;
  request.download_only = true;
  ASSERT_TRUE(RunUpdate(paths, request, &provider));
  provider.latest = {"2.100.0", 100, {}};
  ASSERT_TRUE(RunUpdate(paths, request, &provider));
  const auto state = ReadStateFile(paths.data_root / "update.json");
  EXPECT_EQ(state["latest_seen"]["version_code"], 200);
  EXPECT_EQ(state["latest_downloaded"]["version_code"], 200);
  EXPECT_EQ(state["active"]["version_code"], 100);
  EXPECT_EQ(state["phase"], "ready");
}

// The background check runs every 30 minutes. A staged candidate whose files
// have not changed is not hashed again.
TEST_F(UpdateCoordinatorDownloadTest, RemembersTheDigestsOfAStagedCandidate) {
  UpdateRequest request;
  request.download_only = true;
  ASSERT_TRUE(RunUpdate(paths, request, &provider));
  const auto library = paths.data_root / "payloads" /
                       ("200-" + std::string(40, 'b')) / "libroblox.so";
  struct stat status {};
  ASSERT_EQ(stat(library.c_str(), &status), 0);
  const auto record = paths.cache_root / compat::kFileDigestRecordDirectory /
                      (std::to_string(status.st_dev) + "-" +
                       std::to_string(status.st_ino));
  ASSERT_TRUE(std::filesystem::exists(record));
  // With a wrong remembered digest the candidate fails verification and is
  // downloaded again.
  std::string identity;
  {
    std::ifstream input(record);
    std::getline(input, identity);
  }
  Write(record, identity + "\n" + std::string(64, '0') + "\n");
  ASSERT_TRUE(RunUpdate(paths, request, &provider));
  EXPECT_EQ(provider.downloads, 1);
}

TEST(BackgroundUpdateProcessTest, RunsAtLowPriorityAndEndsWithItsParent) {
  ASSERT_EQ(prctl(PR_SET_CHILD_SUBREAPER, 1), 0);
  int report[2] = {-1, -1};
  ASSERT_EQ(pipe(report), 0);
  const pid_t parent = fork();
  ASSERT_GE(parent, 0);
  if (parent == 0) {
    int ready[2] = {-1, -1};
    if (pipe(ready) != 0) _exit(1);
    const pid_t self = getpid();
    if (fork() == 0) {
      const int entered = EnterBackgroundUpdateMode(self) ? 1 : 0;
      const int observed[3] = {entered, getpriority(PRIO_PROCESS, 0),
                               static_cast<int>(getpid())};
      (void)!write(report[1], observed, sizeof(observed));
      (void)!write(ready[1], "r", 1);
      pause();
      _exit(0);
    }
    char byte = 0;
    (void)!read(ready[0], &byte, 1);
    _exit(0);
  }
  close(report[1]);
  int observed[3] = {};
  ASSERT_EQ(read(report[0], observed, sizeof(observed)),
            static_cast<ssize_t>(sizeof(observed)));
  close(report[0]);
  int status = 0;
  ASSERT_EQ(waitpid(parent, &status, 0), parent);
  // The orphaned updater is reparented to this process, the subreaper.
  const auto deadline =
      std::chrono::steady_clock::now() + std::chrono::seconds(5);
  pid_t reaped = 0;
  while ((reaped = waitpid(observed[2], &status, WNOHANG)) == 0 &&
         std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  if (reaped == 0) {
    kill(observed[2], SIGKILL);
    waitpid(observed[2], nullptr, 0);
  }
  ASSERT_EQ(prctl(PR_SET_CHILD_SUBREAPER, 0), 0);
  EXPECT_EQ(observed[0], 1);
  EXPECT_EQ(observed[1], 19);
  ASSERT_EQ(reaped, observed[2]) << "the updater outlived its parent";
  ASSERT_TRUE(WIFSIGNALED(status));
  EXPECT_EQ(WTERMSIG(status), SIGTERM);
}

TEST(BackgroundUpdateProcessTest, RefusesToRunWhenItsParentIsAlreadyGone) {
  const pid_t child = fork();
  ASSERT_GE(child, 0);
  // getpid() is never the caller's parent, as after a reparent.
  if (child == 0) _exit(EnterBackgroundUpdateMode(getpid()) ? 0 : 1);
  int status = 0;
  ASSERT_EQ(waitpid(child, &status, 0), child);
  ASSERT_TRUE(WIFEXITED(status));
  EXPECT_EQ(WEXITSTATUS(status), 1);
}

// One build for everyone: the newest, with no older build behind it.
TEST(UpdateCandidatePlanTest, TheNewestBuildIsTheOnlyCandidate) {
  const auto profiles = CatalogFixture();
  const ProviderVersion latest{"2.736.1408", 2998, {}};
  const PayloadStoreResult current = InstalledFixture("2.725.1142", 2546);

  const std::vector<UpdateCandidatePlan> plans =
      PlanUpdateCandidates(profiles, profiles.back(), &latest, current,
                           current);

  ASSERT_EQ(plans.size(), 1U);
  EXPECT_EQ(plans[0].identity.version_code, 2998U);
  EXPECT_FALSE(plans[0].exact_supported);
}

TEST(UpdateCandidatePlanTest, OffersTheLatestOnceWhenItIsExactSupported) {
  const auto profiles = CatalogFixture();
  const ProviderVersion latest{"2.734.917", 2908, {}};
  const PayloadStoreResult current = InstalledFixture("2.725.1142", 2546);

  const std::vector<UpdateCandidatePlan> plans =
      PlanUpdateCandidates(profiles, profiles.back(), &latest, current,
                           current);

  ASSERT_EQ(plans.size(), 1U);
  EXPECT_EQ(plans[0].identity.version_code, 2908U);
  EXPECT_TRUE(plans[0].exact_supported);
  EXPECT_EQ(plans[0].identity.exact_build_id,
            "63c5109637b7d7b2bdb8ed8f858023ff5ef49326");
}

TEST(UpdateCandidatePlanTest, NeverDowngradesARunnablePayload) {
  const auto profiles = CatalogFixture();
  const ProviderVersion latest{"2.736.1408", 2998, {}};
  const PayloadStoreResult current = InstalledFixture("2.736.1408", 2998);

  EXPECT_TRUE(
      PlanUpdateCandidates(profiles, profiles.back(), &latest, current, current)
          .empty());
  // The same holds when the provider cannot be reached at all.
  EXPECT_TRUE(PlanUpdateCandidates(profiles, profiles.back(), nullptr, current,
                                   current)
                  .empty());
}

// Without the provider's answer the pinned build is the newest known.
TEST(UpdateCandidatePlanTest, AFreshInstallGetsOnlyThePinnedBuild) {
  const auto profiles = CatalogFixture();

  const std::vector<UpdateCandidatePlan> plans = PlanUpdateCandidates(
      profiles, profiles.back(), nullptr, PayloadStoreResult{},
      PayloadStoreResult{});

  ASSERT_EQ(plans.size(), 1U);
  EXPECT_EQ(plans[0].identity.version_code, 2908U);
  EXPECT_TRUE(plans[0].exact_supported);
}

TEST(UpdateCandidatePlanTest, InstallsTheSupportedProfileWithoutAProvider) {
  const auto profiles = CatalogFixture();
  const PayloadStoreResult current = InstalledFixture("2.725.1142", 2546);

  const std::vector<UpdateCandidatePlan> plans =
      PlanUpdateCandidates(profiles, profiles.back(), nullptr, current,
                           current);

  ASSERT_EQ(plans.size(), 1U);
  EXPECT_EQ(plans[0].identity.version_code, 2908U);
}

TEST(UpdateCandidatePlanTest, ReusesAnApprovedPayloadForTheSameVersion) {
  const auto profiles = CatalogFixture();
  const ProviderVersion latest{"2.736.1408", 2998, {}};
  PayloadStoreResult installed = InstalledFixture("2.736.1408", 2998);
  installed.host_abi_profile = "host_abi_profiles/2998.json";
  installed.compatibility_manifest = "compatibility_profiles/2998.json";

  const std::vector<UpdateCandidatePlan> plans = PlanUpdateCandidates(
      profiles, profiles.back(), &latest, PayloadStoreResult{}, installed);

  ASSERT_FALSE(plans.empty());
  EXPECT_EQ(plans[0].identity.version_code, 2998U);
  EXPECT_TRUE(plans[0].reuse_installed);
}

nlohmann::json ReferenceEntry(const std::string& version_name,
                              std::uint64_t version_code,
                              const std::string& build_id) {
  return {{"version_name", version_name},
          {"version_code", version_code},
          {"abi", compat::kGuestAbi},
          {"elf_build_id", build_id},
          {"host_abi_profile", {{"init_array_count", 1}}},
          {"host_abi_reference",
           {{"payload_sha256", std::string(64, 'c')},
            {"reference", {{"elf_build_id", "x"}}},
            {"derivation_anchors", {{"signature_version", 1}}}}}};
}

TEST(HostAbiSidecarTest, CatalogReferencesCarryTheirProfile) {
  TemporaryDirectory temporary;
  const std::string build_id(40, 'b');
  nlohmann::json other_abi =
      ReferenceEntry("2.748.1527", 22294, std::string(40, 'f'));
  other_abi["abi"] = compat::kGuestAbi == std::string_view("x86_64")
                         ? "arm64-v8a"
                         : "x86_64";
  const std::filesystem::path catalog = temporary.root() / "catalog.json";
  Write(catalog,
        nlohmann::json(
            {{"schema_version", 1},
             {"profiles",
              {ReferenceEntry("2.749.1425", 23328, build_id),
               other_abi,
               {{"version_name", "2.748.1527"},
                {"version_code", 22294},
                {"elf_build_id", std::string(40, 'd')}}}}})
            .dump(2));

  std::string error;
  const std::vector<CatalogReference> references =
      LoadCatalogReferences(catalog, &error);
  EXPECT_EQ(error, "");
  ASSERT_EQ(references.size(), 1U);
  const std::string payload_id = "23328-" + build_id;
  EXPECT_EQ(references[0].payload_id, payload_id);
  EXPECT_EQ(references[0].profile.version_code, 23328U);
  const std::filesystem::path sidecar = temporary.root() / "sidecar.json";
  Write(sidecar, references[0].sidecar);
  const HostAbiSidecarIdentity identity = ReadHostAbiSidecarIdentity(sidecar);
  ASSERT_TRUE(identity) << identity.error;
  EXPECT_EQ(identity.elf_build_id, build_id);
  EXPECT_EQ(identity.payload_id, payload_id);
  const auto written = nlohmann::json::parse(references[0].sidecar);
  EXPECT_EQ(written.at("payload_sha256"), std::string(64, 'c'));
  EXPECT_EQ(written.at("profile").at("init_array_count"), 1);
}

// One bad entry costs only itself, and a catalog past 64 KiB still loads.
TEST(HostAbiSidecarTest, ABadOrLargeCatalogStillLoadsTheGoodReferences) {
  TemporaryDirectory temporary;
  const std::string build_id(40, 'b');
  nlohmann::json bad = ReferenceEntry("2.750.1", 24000, std::string(40, 'e'));
  bad["host_abi_reference"] = "not an object";
  nlohmann::json unprofiled =
      ReferenceEntry("2.750.2", 24001, std::string(40, 'a'));
  unprofiled.erase("host_abi_profile");
  nlohmann::json good = ReferenceEntry("2.749.1425", 23328, build_id);
  good["reason"] = std::string(96 * 1024, 'x');
  const std::filesystem::path catalog = temporary.root() / "catalog.json";
  Write(catalog, nlohmann::json({{"schema_version", 1},
                                 {"profiles", {bad, unprofiled, good}}})
                     .dump(2));
  ASSERT_GT(std::filesystem::file_size(catalog), 64U * 1024U);

  std::string error;
  const std::vector<CatalogReference> references =
      LoadCatalogReferences(catalog, &error);
  EXPECT_NE(error.find("24000"), std::string::npos) << error;
  EXPECT_NE(error.find("24001"), std::string::npos) << error;
  ASSERT_EQ(references.size(), 1U);
  EXPECT_EQ(references[0].payload_id, "23328-" + build_id);
}

TEST(HostAbiSidecarTest, RejectsAnIdentityThatDoesNotDescribeItsOwnPayload) {
  TemporaryDirectory temporary;
  const std::string build_id = "1686400865ae0e408cd7bd67de7a439625c6fd13";
  const std::filesystem::path consistent = temporary.root() / "good.json";
  Write(consistent, nlohmann::json({{"schema_version", 1},
                                    {"elf_build_id", build_id},
                                    {"payload_id", "2628-" + build_id},
                                    {"payload_path",
                                     "payloads/2628-" + build_id}})
                            .dump(2) +
                        "\n");
  const HostAbiSidecarIdentity identity =
      ReadHostAbiSidecarIdentity(consistent);
  ASSERT_TRUE(identity) << identity.error;
  EXPECT_EQ(identity.elf_build_id, build_id);
  EXPECT_EQ(identity.payload_id, "2628-" + build_id);

  const std::filesystem::path mismatched = temporary.root() / "bad.json";
  const std::string other = "2908-" + std::string(40, 'b');
  Write(mismatched,
        nlohmann::json({{"schema_version", 1},
                        {"elf_build_id", build_id},
                        {"payload_id", other},
                        {"payload_path", "payloads/" + other}})
                .dump(2) +
            "\n");
  EXPECT_FALSE(ReadHostAbiSidecarIdentity(mismatched));
}

CatalogReference ReferenceFor(const SupportedPayloadProfile& profile) {
  CatalogReference reference;
  reference.profile = profile;
  reference.payload_id =
      std::to_string(profile.version_code) + "-" + profile.elf_build_id;
  return reference;
}

// The regression: the library used to be the newest supported profile while
// the sidecar stayed whatever file shipped, and the pair failed every
// derivation.
TEST(ReferenceProfileTest, FollowsTheReferenceRatherThanTheNewestProfile) {
  const auto profiles = CatalogFixture();
  const auto preferred = PreferredSupportedProfile(profiles);
  ASSERT_TRUE(preferred.has_value());
  const auto& older = profiles[1];

  const auto reference =
      ResolveReferenceProfile({ReferenceFor(older)}, profiles);
  ASSERT_TRUE(reference.has_value());
  EXPECT_EQ(reference->profile.elf_build_id, older.elf_build_id);
  EXPECT_NE(reference->profile.elf_build_id, preferred->elf_build_id);
}

TEST(ReferenceProfileTest, PicksTheNewestReference) {
  const auto profiles = CatalogFixture();
  const auto reference = ResolveReferenceProfile(
      {ReferenceFor(profiles[1]), ReferenceFor(profiles[2])}, profiles);
  ASSERT_TRUE(reference.has_value());
  EXPECT_EQ(reference->profile.version_code, 2908U);

  // A reference for a Build ID no supported profile owns is not one.
  const auto orphaned = ResolveReferenceProfile(
      {ReferenceFor(profiles[2])}, {{"2.740.0", 3100, std::string(40, 'c')}});
  EXPECT_FALSE(orphaned.has_value());
}

// Someone on an older build derives from what they have, rather than
// downloading a newer reference their network may block.
TEST(ReferenceProfileTest, PrefersAReferenceAlreadyInTheStore) {
  TemporaryDirectory temporary;
  const std::filesystem::path payloads = temporary.root() / "payloads";
  const auto profiles = CatalogFixture();
  const std::vector<CatalogReference> references = {ReferenceFor(profiles[1]),
                                                    ReferenceFor(profiles[2])};
  std::filesystem::create_directories(payloads / references[0].payload_id);

  auto reference = ResolveReferenceProfile(references, profiles, payloads);
  ASSERT_TRUE(reference.has_value());
  EXPECT_EQ(reference->profile.version_code, profiles[1].version_code);

  // Once the newest is in the store too, it wins again.
  std::filesystem::create_directories(payloads / references[1].payload_id);
  reference = ResolveReferenceProfile(references, profiles, payloads);
  ASSERT_TRUE(reference.has_value());
  EXPECT_EQ(reference->profile.version_code, 2908U);
}

nlohmann::json ShippedCatalog() {
  return nlohmann::json::parse(
      ReadFile(std::filesystem::path(MOCKTAIL_TEST_SOURCE_DIR) /
               "config/roblox_compatibility.json"));
}

// The sidecar the updater hands the deriver for `payload_id`, from the shipped
// catalog.
std::filesystem::path ShippedReferenceSidecar(
    const std::filesystem::path& directory, const std::string& payload_id) {
  std::string error;
  const std::vector<CatalogReference> references = LoadCatalogReferences(
      std::filesystem::path(MOCKTAIL_TEST_SOURCE_DIR) /
          "config/roblox_compatibility.json",
      &error);
  EXPECT_EQ(error, "");
  const std::filesystem::path sidecar =
      directory / ("reference-" + payload_id + ".json");
  for (const CatalogReference& reference : references) {
    if (reference.payload_id == payload_id) Write(sidecar, reference.sidecar);
  }
  EXPECT_TRUE(std::filesystem::exists(sidecar)) << payload_id;
  return sidecar;
}

std::vector<SupportedPayloadProfile> ShippedProfiles(
    const nlohmann::json& catalog, std::string_view abi) {
  std::vector<SupportedPayloadProfile> profiles;
  for (const auto& entry : catalog.at("profiles")) {
    if (entry.value("abi", "x86_64") == abi &&
        entry.value("status", "") == "supported" &&
        entry.value("default_allowed", false) &&
        !entry.value("allow_legacy_binary_patches", true)) {
      profiles.push_back({entry.at("version_name").get<std::string>(),
                          entry.at("version_code").get<std::uint64_t>(),
                          entry.at("elf_build_id").get<std::string>()});
    }
  }
  return profiles;
}

// Every build carries its reference, so whichever one a user has installed
// can derive the next Roblox. A reference for a Build ID the catalog does not
// carry disables Tier C, and a stale one derives a client without fullscreen
// sync or the audio device menu.
TEST(ShippedMetadataTest, EveryBuildCarriesItsDerivationReference) {
  const std::filesystem::path root = MOCKTAIL_TEST_SOURCE_DIR;
  const std::filesystem::path catalog_path =
      root / "config/roblox_compatibility.json";
  const CompatibilityCatalogResult catalog =
      LoadCompatibilityCatalog(catalog_path);
  ASSERT_TRUE(catalog) << catalog.error;
  if (compat::kGuestAbi != std::string_view("x86_64")) {
    GTEST_SKIP() << "derivation references cover x86_64 only";
  }
  TemporaryDirectory temporary;
  for (const SupportedPayloadProfile& profile : catalog.profiles) {
    SCOPED_TRACE(profile.version_name);
    const std::string payload_id =
        std::to_string(profile.version_code) + "-" + profile.elf_build_id;
    const HostAbiSidecarIdentity identity = ReadHostAbiSidecarIdentity(
        ShippedReferenceSidecar(temporary.root(), payload_id));
    ASSERT_TRUE(identity) << identity.error;
    EXPECT_EQ(identity.elf_build_id, profile.elf_build_id);
    const auto runtime =
        compat::FindBuildProfile(catalog_path.string(), profile.elf_build_id);
    ASSERT_TRUE(runtime) << runtime.error;
    ASSERT_TRUE(runtime.profile.has_value());
    EXPECT_TRUE(
        runtime.profile->user_game_settings_fullscreen_setter_rva.has_value());
    ASSERT_TRUE(runtime.profile->fmod_output_device_bridge.has_value());
    EXPECT_TRUE(runtime.profile->fmod_output_device_bridge->has_input_devices());
  }
}

TEST(ShippedMetadataTest, EveryArchitectureCanUpgradeToThePinnedRelease) {
  const std::filesystem::path root = MOCKTAIL_TEST_SOURCE_DIR;
  const nlohmann::json catalog = ShippedCatalog();
  for (const char* abi : {"x86_64", "arm64-v8a"}) {
    SCOPED_TRACE(abi);
    std::vector<SupportedPayloadProfile> profiles =
        ShippedProfiles(catalog, abi);
    const auto preferred = PreferredSupportedProfile(profiles);
    ASSERT_TRUE(preferred.has_value());
    const auto* builtin = compat::FindHostAbiProfile(preferred->elf_build_id);
    ASSERT_NE(builtin, nullptr);
    EXPECT_TRUE(builtin->HasValidNativeMimallocConstructorRanges());
    EXPECT_TRUE(builtin->HasValidNativePreJniBootstrap());

    const auto installed = InstalledFixture("2.736.1408", 2998);
    const auto plans = PlanUpdateCandidates(profiles, *preferred, nullptr,
                                            installed, installed);
    ASSERT_FALSE(plans.empty());
    EXPECT_TRUE(plans.front().exact_supported);
    EXPECT_EQ(plans.front().identity.exact_build_id, preferred->elf_build_id);

    // A pinned build the mirror lacks comes from APKPure; one the mirror
    // carries must follow it, or a blocked APKPure leaves nothing to install.
    std::sort(profiles.begin(), profiles.end(),
              [](const auto& left, const auto& right) {
                return left.version_code > right.version_code;
              });
    bool mirrored = false;
    for (const SupportedPayloadProfile& profile : profiles) {
      const auto pinned = LoadPinnedApkSource(
          root / "config/roblox_compatibility.json",
          {profile.version_name, profile.version_code, {}}, abi);
      if (!pinned) continue;
      EXPECT_EQ(pinned.build_id, profile.elf_build_id);
      EXPECT_NE(compat::FindHostAbiProfile(profile.elf_build_id), nullptr);
      mirrored = true;
    }
    EXPECT_TRUE(mirrored);
  }
}

std::string ActivationManifestFixture(const std::string& payload_id) {
  return nlohmann::json({{"schema_version", 1},
                         {"payload_id", payload_id},
                         {"payload_path", "payloads/" + payload_id}})
             .dump(2) +
         "\n";
}

// Both publication entry points must preserve the original rollback manifest.
class PayloadStorePromotionTest : public ::testing::TestWithParam<bool> {
 protected:
  void SetUp() override {
    root = temporary.root() / "store";
    compatibility = temporary.root() / "compatibility.json";
    profile = temporary.root() / "candidate.json";
    candidate_compatibility = temporary.root() / "candidate-compatibility.json";
    const auto prepared = temporary.root() / "prepared";
    Write(prepared / "libroblox.so", "native-library");
    Write(prepared / "sober_apk/base.apk", "base-apk");
    Write(prepared / "sober_apk" / compat::kGuestSplitApkFile, "split-apk");
    Write(prepared / "assets/content/fixture", "asset");
    std::string error;
    std::size_t asset_count = 0;
    const auto asset_hash =
        HashAssetTree(prepared / "assets", &asset_count, &error);
    ASSERT_TRUE(error.empty()) << error;
    const std::string build_id =
        GetParam() ? "a6c1f5c57f9d7aa3fb99a5fa30565e07e5c88f6a"
                   : "1686400865ae0e408cd7bd67de7a439625c6fd13";
    const auto library_hash = HashRegularFile(prepared / "libroblox.so");
    const nlohmann::json metadata = {
        {"schema_version", 1},
        {"package", "com.roblox.client"},
        {"version_name", "2.727.1199"},
        {"version_code", 2628},
        {"abi", std::string(compat::kGuestAbi)},
        {"elf_build_id", build_id},
        {"sha256",
         {{"libroblox", library_hash},
          {"base_apk", HashRegularFile(prepared / "sober_apk/base.apk")},
          {std::string(compat::kGuestSplitApkHashKey),
           HashRegularFile(prepared / "sober_apk" /
                           compat::kGuestSplitApkFile)}}},
        {"assets", {{"file_count", asset_count}, {"sha256_tree", asset_hash}}}};
    Write(prepared / "roblox_payload.json", metadata.dump(2) + "\n");
    Write(compatibility,
          "{\"schema_version\":1,\"profiles\":[{"
          "\"version_name\":\"2.727.1199\",\"version_code\":2628,"
          "\"elf_build_id\":\"1686400865ae0e408cd7bd67de7a439625c6fd13\","
          "\"status\":\"supported\",\"default_allowed\":true,"
          "\"allow_legacy_binary_patches\":false,\"abi\":\"" +
          std::string(compat::kGuestAbi) + "\"}]}\n");
    runtime = std::filesystem::canonical("/proc/self/exe");
    PayloadStore store(root, compatibility, runtime);
    const auto staged = store.Stage(prepared);
    ASSERT_TRUE(staged) << staged.error;
    candidate_id = staged.payload_id;
    Write(profile,
          nlohmann::json(
              {{"schema_version", 1},
               {"elf_build_id", build_id},
               {"payload_sha256", library_hash},
               {"payload_id", candidate_id},
               {"payload_path", "payloads/" + candidate_id},
               {"reference",
                {{"elf_build_id", "1686400865ae0e408cd7bd67de7a439625c6fd13"},
                 {"payload_sha256",
                  "3e9c26c81186f93458ff65d8a8bc240c220974db02b8388b91340b77b336"
                  "997d"}}},
               {"profile", {{"elf_build_id", build_id}}},
               {"derivation_anchors", {{"signature_version", 1}}}})
                  .dump(2) +
              "\n");
    Write(candidate_compatibility,
          nlohmann::json(
              {{"schema_version", 1},
               {"profiles", nlohmann::json::array(
                                {{{"version_name", "2.727.1199"},
                                  {"version_code", 2628},
                                  {"elf_build_id", build_id},
                                  {"status", "experimental"},
                                  {"default_allowed", true},
                                  {"allow_legacy_binary_patches", false},
                                  {"allow_host_abi_bridges", true},
                                  {"allow_host_constructor_replay", true}}})}})
                  .dump(2) +
              "\n");
    logs = {temporary.root() / "canary-1.log",
            temporary.root() / "canary-2.log"};
    Write(logs[0], "first independent Tier C pass\n");
    Write(logs[1], "second independent Tier C pass\n");
  }

  PayloadStoreResult Promote(ManifestWriteFault fault = {}) {
    PayloadStore store(root, compatibility, runtime, std::move(fault));
    return GetParam() ? store.PromoteProbation(candidate_id, profile,
                                               candidate_compatibility, logs)
                      : store.Promote(candidate_id);
  }

  // A second complete payload, so the installed version can pass inspection.
  std::string StageOlderPayload() {
    const auto older = temporary.root() / "older";
    std::filesystem::copy(temporary.root() / "prepared", older,
                          std::filesystem::copy_options::recursive);
    auto metadata =
        nlohmann::json::parse(ReadFile(older / "roblox_payload.json"));
    metadata["version_name"] = "2.726.1100";
    metadata["version_code"] = 2600;
    Write(older / "roblox_payload.json", metadata.dump(2) + "\n");
    PayloadStore store(root, compatibility, runtime);
    const auto staged = store.Stage(older);
    EXPECT_TRUE(staged) << staged.error;
    return staged.payload_id;
  }

  std::string InstalledManifest(const std::string& payload_id) {
    const auto metadata = nlohmann::json::parse(
        ReadFile(root / "payloads" / payload_id / "roblox_payload.json"));
    auto manifest = nlohmann::json::parse(ActivationManifestFixture(payload_id));
    for (const char* field : {"version_name", "version_code", "elf_build_id"})
      manifest[field] = metadata[field];
    return manifest.dump(2) + "\n";
  }

  void ResetManifests(bool previous_present = true) {
    Write(root / "current.json", current_bytes);
    std::filesystem::remove(root / "previous_good.json");
    if (previous_present) Write(root / "previous_good.json", previous_bytes);
  }

  void ExpectManifests(bool previous_present = true) {
    EXPECT_EQ(ReadFile(root / "current.json"), current_bytes);
    EXPECT_EQ(std::filesystem::exists(root / "previous_good.json"),
              previous_present);
    if (previous_present)
      EXPECT_EQ(ReadFile(root / "previous_good.json"), previous_bytes);
    EXPECT_FALSE(
        std::filesystem::exists(root / ".previous_good-recovery.json"));
    EXPECT_FALSE(
        std::filesystem::exists(root / ".previous_good-recovery.absent"));
    for (const auto& entry : std::filesystem::directory_iterator(root)) {
      EXPECT_NE(entry.path().filename().string().find(".manifest-"), 0U);
    }
  }

  TemporaryDirectory temporary;
  std::filesystem::path root, compatibility, runtime, profile,
      candidate_compatibility;
  std::array<std::filesystem::path, 2> logs;
  std::string candidate_id;
  const std::string previous_id = "2908-" + std::string(40, 'b');
  const std::string current_bytes =
      ActivationManifestFixture("2998-" + std::string(40, 'a'));
  std::string previous_bytes =
      "\n\t" + ActivationManifestFixture(previous_id) + " \n";
  const std::array<ManifestWritePhase, 4> phases = {
      ManifestWritePhase::kCreate, ManifestWritePhase::kWrite,
      ManifestWritePhase::kFileFsync, ManifestWritePhase::kRename};
};

TEST_P(PayloadStorePromotionTest, CurrentWriteFailureRestoresPrevious) {
  for (const auto phase : phases) {
    for (const bool present : {true, false}) {
      SCOPED_TRACE(static_cast<int>(phase));
      SCOPED_TRACE(present);
      ResetManifests(present);
      int faults = 0;
      const auto result = Promote([&](const auto& path, auto at) {
        if (path.filename() != "current.json" || at != phase) return false;
        ++faults;
        return true;
      });
      EXPECT_FALSE(result);
      EXPECT_EQ(faults, 1);
      ExpectManifests(present);
    }
  }
}

TEST_P(PayloadStorePromotionTest, RepeatedApprovalsAcrossSecondsDoNotCollide) {
  if (!GetParam()) GTEST_SKIP();
  const auto started = std::chrono::system_clock::now();
  const auto first_second =
      std::chrono::duration_cast<std::chrono::seconds>(started.time_since_epoch());
  int attempts = 0;
  while (std::chrono::duration_cast<std::chrono::seconds>(
             std::chrono::system_clock::now().time_since_epoch()) <
         first_second + std::chrono::seconds(3)) {
    ResetManifests();
    const auto result = Promote();
    ++attempts;
    ASSERT_EQ(result.error.find("collision"), std::string::npos)
        << "attempt " << attempts << ": " << result.error;
  }
}

TEST_P(PayloadStorePromotionTest, FirstWriteFailurePreservesBothManifests) {
  for (const auto phase : phases) {
    for (const bool present : {true, false}) {
      SCOPED_TRACE(static_cast<int>(phase));
      SCOPED_TRACE(present);
      ResetManifests(present);
      int faults = 0;
      const auto result = Promote([&](const auto& path, auto at) {
        if (path.filename() != "previous_good.json" || at != phase)
          return false;
        ++faults;
        return true;
      });
      EXPECT_FALSE(result);
      EXPECT_EQ(faults, 1);
      ExpectManifests(present);
    }
  }
}

TEST_P(PayloadStorePromotionTest, SuccessfulPublicationKeepsOldCurrent) {
  for (const bool present : {true, false}) {
    ResetManifests(present);
    const auto result = Promote();
    ASSERT_TRUE(result) << result.error;
    EXPECT_EQ(
        nlohmann::json::parse(ReadFile(root / "current.json"))["payload_id"],
        candidate_id);
    EXPECT_EQ(ReadFile(root / "previous_good.json"), current_bytes);
    EXPECT_FALSE(
        std::filesystem::exists(root / ".previous_good-recovery.json"));
    EXPECT_FALSE(
        std::filesystem::exists(root / ".previous_good-recovery.absent"));
  }
}

TEST_P(PayloadStorePromotionTest,
       FailedRestorationRetainsBytesAndBlocksGarbageCollection) {
  for (const auto phase : phases) {
    SCOPED_TRACE(static_cast<int>(phase));
    ResetManifests();
    Write(root / "payloads" / previous_id / "libroblox.so", "last fallback");
    Write(root / "quarantine/collision/libroblox.so", "quarantined");
    int previous_writes = 0;
    const auto result = Promote([&](const auto& path, auto at) {
      if (path.filename() == "current.json" &&
          at == ManifestWritePhase::kCreate)
        return true;
      return path.filename() == "previous_good.json" && at == phase &&
             ++previous_writes == 2;
    });
    EXPECT_FALSE(result);
    EXPECT_EQ(previous_writes, 2);
    EXPECT_NE(result.error.find("cannot create atomic payload manifest"),
              std::string::npos);
    EXPECT_NE(result.error.find("previous_good restoration failed:"),
              std::string::npos);
    EXPECT_NE(result.error.find("recovery retained at"), std::string::npos);
    EXPECT_EQ(ReadFile(root / "current.json"), current_bytes);
    EXPECT_EQ(ReadFile(root / "previous_good.json"), current_bytes);
    EXPECT_EQ(ReadFile(root / ".previous_good-recovery.json"), previous_bytes);
    PayloadStore store(root, compatibility);
    const auto garbage = store.CollectGarbage({});
    EXPECT_FALSE(garbage);
    EXPECT_TRUE(garbage.removed.empty());
    EXPECT_EQ(garbage.freed_bytes, 0U);
    EXPECT_TRUE(std::filesystem::exists(root / "payloads" / previous_id));
    EXPECT_TRUE(
        std::filesystem::exists(root / "quarantine/collision/libroblox.so"));
    EXPECT_FALSE(Promote());
    EXPECT_EQ(ReadFile(root / ".previous_good-recovery.json"), previous_bytes);
    std::filesystem::remove(root / ".previous_good-recovery.json");
  }
}

TEST_P(PayloadStorePromotionTest, FailedAbsenceRestorationRetainsMarker) {
  ResetManifests(false);
  const auto result = Promote([&](const auto& path, auto phase) {
    if (path.filename() != "current.json" ||
        phase != ManifestWritePhase::kCreate)
      return false;
    std::filesystem::remove(root / "previous_good.json");
    Write(root / "previous_good.json/blocked",
          "cannot remove nonempty directory");
    return true;
  });
  EXPECT_FALSE(result);
  EXPECT_NE(result.error.find("cannot create atomic payload manifest"),
            std::string::npos);
  EXPECT_NE(result.error.find("cannot restore absence of previous_good"),
            std::string::npos);
  EXPECT_EQ(ReadFile(root / "current.json"), current_bytes);
  EXPECT_EQ(ReadFile(root / ".previous_good-recovery.absent"), "absent\n");
  PayloadStore store(root, compatibility);
  EXPECT_FALSE(store.CollectGarbage({}));
  EXPECT_TRUE(std::filesystem::exists(root / "payloads" / candidate_id));
  EXPECT_FALSE(Promote());
  EXPECT_EQ(ReadFile(root / ".previous_good-recovery.absent"), "absent\n");
}

TEST_P(PayloadStorePromotionTest, RestoresExplicitlyPresentEmptyPrevious) {
  previous_bytes.clear();
  ResetManifests();
  const auto result = Promote([](const auto& path, auto phase) {
    return path.filename() == "current.json" &&
           phase == ManifestWritePhase::kRename;
  });
  EXPECT_FALSE(result);
  ExpectManifests();
}

TEST_P(PayloadStorePromotionTest, SnapshotFailureDoesNotChangeManifests) {
  for (const auto phase : phases) {
    for (const bool present : {true, false}) {
      SCOPED_TRACE(static_cast<int>(phase));
      SCOPED_TRACE(present);
      ResetManifests(present);
      int faults = 0;
      const auto result = Promote([&](const auto& path, auto at) {
        if (path.filename() != (present ? ".previous_good-recovery.json"
                                        : ".previous_good-recovery.absent") ||
            at != phase)
          return false;
        ++faults;
        return true;
      });
      EXPECT_FALSE(result);
      EXPECT_EQ(faults, 1);
      ExpectManifests(present);
    }
  }
  ResetManifests();
  std::filesystem::remove(root / "previous_good.json");
  std::filesystem::create_directory(root / "previous_good.json");
  EXPECT_FALSE(Promote());
  EXPECT_EQ(ReadFile(root / "current.json"), current_bytes);
  EXPECT_TRUE(std::filesystem::is_directory(root / "previous_good.json"));
  EXPECT_FALSE(std::filesystem::exists(root / ".previous_good-recovery.json"));
}

TEST_P(PayloadStorePromotionTest,
       PendingRecoveryIncludingSymlinksBlocksPublicationAndCollection) {
  ResetManifests();
  Write(root / "payloads" / previous_id / "libroblox.so", "last fallback");
  for (const char* name :
       {".previous_good-recovery.json", ".previous_good-recovery.absent"}) {
    for (const bool symlink : {false, true}) {
      SCOPED_TRACE(name);
      SCOPED_TRACE(symlink);
      const auto recovery = root / name;
      if (symlink)
        std::filesystem::create_symlink("missing-target", recovery);
      else
        Write(recovery, "pending recovery bytes");
      const auto result = Promote();
      EXPECT_FALSE(result);
      EXPECT_NE(result.error.find("recovery is pending"), std::string::npos);
      PayloadStore store(root, compatibility);
      EXPECT_FALSE(store.CollectGarbage({}));
      EXPECT_EQ(ReadFile(root / "current.json"), current_bytes);
      EXPECT_EQ(ReadFile(root / "previous_good.json"), previous_bytes);
      EXPECT_TRUE(std::filesystem::exists(root / "payloads" / previous_id));
      if (symlink)
        EXPECT_TRUE(std::filesystem::is_symlink(recovery));
      else
        EXPECT_EQ(ReadFile(recovery), "pending recovery bytes");
      std::filesystem::remove(recovery);
    }
  }
}

TEST_P(PayloadStorePromotionTest,
       InterruptedPublicationIsFinishedWhenCurrentIsValid) {
  const std::string old_id = StageOlderPayload();
  ASSERT_FALSE(old_id.empty());
  const std::string old_bytes = InstalledManifest(old_id);
  const std::string new_bytes = InstalledManifest(candidate_id);
  enum Stop { kSnapshotWritten, kPreviousReplaced, kCurrentReplaced };
  for (const Stop stop :
       {kSnapshotWritten, kPreviousReplaced, kCurrentReplaced}) {
    for (const bool present : {true, false}) {
      for (const bool reinstall : {true, false}) {
        SCOPED_TRACE(static_cast<int>(stop));
        SCOPED_TRACE(present);
        SCOPED_TRACE(reinstall);
        const std::string& installed = reinstall ? new_bytes : old_bytes;
        ResetManifests(present);
        Write(root / "payloads" / previous_id / "libroblox.so", "older");
        const auto recovery =
            root / (present ? ".previous_good-recovery.json"
                            : ".previous_good-recovery.absent");
        Write(recovery, present ? previous_bytes : "absent\n");
        Write(root / "current.json",
              stop == kCurrentReplaced ? new_bytes : installed);
        if (stop != kSnapshotWritten) {
          Write(root / "previous_good.json",
                stop == kCurrentReplaced ? old_bytes : installed);
        }

        PayloadStore store(root, compatibility);
        EXPECT_FALSE(store.CollectGarbage({}));
        EXPECT_TRUE(std::filesystem::exists(recovery));
        EXPECT_TRUE(std::filesystem::exists(root / "payloads" / previous_id));

        const auto result = Promote();
        EXPECT_TRUE(result) << result.error;
        EXPECT_FALSE(std::filesystem::exists(recovery));
        EXPECT_EQ(
            nlohmann::json::parse(ReadFile(root / "current.json"))["payload_id"],
            candidate_id);
        // Reinstalling the current version leaves the rollback target alone,
        // so it shows what recovery put back.
        if (!reinstall || stop == kCurrentReplaced)
          EXPECT_EQ(ReadFile(root / "previous_good.json"), old_bytes);
        else if (present)
          EXPECT_EQ(ReadFile(root / "previous_good.json"), previous_bytes);
        else
          EXPECT_FALSE(std::filesystem::exists(root / "previous_good.json"));
        const auto garbage = store.CollectGarbage({old_id});
        EXPECT_TRUE(garbage) << garbage.error;
        EXPECT_EQ(std::filesystem::exists(root / "payloads" / previous_id),
                  reinstall && present && stop != kCurrentReplaced);
        std::filesystem::remove(recovery);
      }
    }
  }
}

TEST_P(PayloadStorePromotionTest, FailedRecoveryKeepsTheSnapshot) {
  const std::string old_id = StageOlderPayload();
  ASSERT_FALSE(old_id.empty());
  const std::string old_bytes = InstalledManifest(old_id);
  const auto recovery = root / ".previous_good-recovery.json";
  for (const auto phase : phases) {
    SCOPED_TRACE(static_cast<int>(phase));
    Write(root / "current.json", old_bytes);
    Write(root / "previous_good.json", old_bytes);
    Write(recovery, previous_bytes);
    EXPECT_FALSE(Promote([&](const auto& path, auto at) {
      return path.filename() == "previous_good.json" && at == phase;
    }));
    EXPECT_EQ(ReadFile(recovery), previous_bytes);
    EXPECT_EQ(ReadFile(root / "current.json"), old_bytes);
    EXPECT_EQ(ReadFile(root / "previous_good.json"), old_bytes);
  }
}

TEST_P(PayloadStorePromotionTest, UnreadableManifestsKeepTheOlderVersion) {
  const std::string installed = InstalledManifest(candidate_id);
  const auto recovery = root / ".previous_good-recovery.json";
  const auto older = root / "payloads" / previous_id;
  Write(older / "libroblox.so", "older");
  Write(root / "current.json", installed);

  // Over the manifest size limit, so the snapshot cannot be read.
  const std::string oversized(1024U * 1024U + 1U, ' ');
  Write(root / "previous_good.json", installed);
  Write(recovery, oversized);
  EXPECT_FALSE(Promote());
  EXPECT_TRUE(std::filesystem::exists(recovery));

  Write(root / "previous_good.json", "damaged");
  Write(recovery, previous_bytes);
  const auto result = Promote();
  EXPECT_TRUE(result) << result.error;
  EXPECT_EQ(ReadFile(root / "previous_good.json"), previous_bytes);
  EXPECT_FALSE(std::filesystem::exists(recovery));
  PayloadStore store(root, compatibility);
  EXPECT_TRUE(store.CollectGarbage({}));
  EXPECT_TRUE(std::filesystem::exists(older));
}

TEST_P(PayloadStorePromotionTest,
       InterruptedPublicationStillBlocksWhenItCannotBeTrusted) {
  const std::string old_id = StageOlderPayload();
  ASSERT_FALSE(old_id.empty());
  const std::string old_bytes = InstalledManifest(old_id);
  Write(root / "current.json", old_bytes);
  Write(root / "previous_good.json", old_bytes);
  const auto recovery = root / ".previous_good-recovery.json";
  const auto expect_blocked = [&] {
    const auto result = Promote();
    EXPECT_FALSE(result);
    EXPECT_NE(result.error.find("recovery is pending"), std::string::npos);
    PayloadStore store(root, compatibility);
    EXPECT_FALSE(store.CollectGarbage({}));
    EXPECT_EQ(ReadFile(root / "current.json"), old_bytes);
  };

  Write(temporary.root() / "elsewhere.json", previous_bytes);
  std::filesystem::create_symlink(temporary.root() / "elsewhere.json",
                                  recovery);
  expect_blocked();
  EXPECT_TRUE(std::filesystem::is_symlink(recovery));
  std::filesystem::remove(recovery);

  Write(recovery, previous_bytes);
  const auto library = root / "payloads" / old_id / "libroblox.so";
  std::filesystem::permissions(library, std::filesystem::perms::owner_write,
                               std::filesystem::perm_options::add);
  Write(library, "damaged-librar");
  expect_blocked();
  EXPECT_EQ(ReadFile(recovery), previous_bytes);
}

TEST_P(PayloadStorePromotionTest,
       NoPreviousExchangeForFirstInstallOrSamePayload) {
  for (const bool same_payload : {false, true}) {
    for (const bool fail_current : {false, true}) {
      for (const bool present : {false, true}) {
        ResetManifests(present);
        if (same_payload)
          Write(root / "current.json", ActivationManifestFixture(candidate_id));
        else
          std::filesystem::remove(root / "current.json");
        const auto before = ReadFile(root / "current.json");
        int other_writes = 0;
        const auto result = Promote([&](const auto& path, auto phase) {
          if (path.filename() != "current.json") ++other_writes;
          return fail_current && path.filename() == "current.json" &&
                 phase == ManifestWritePhase::kCreate;
        });
        EXPECT_EQ(static_cast<bool>(result), !fail_current);
        EXPECT_EQ(other_writes, 0);
        EXPECT_EQ(std::filesystem::exists(root / "previous_good.json"),
                  present);
        if (present)
          EXPECT_EQ(ReadFile(root / "previous_good.json"), previous_bytes);
        if (fail_current) {
          EXPECT_EQ(ReadFile(root / "current.json"), before);
          EXPECT_EQ(std::filesystem::exists(root / "current.json"),
                    same_payload);
        }
      }
    }
  }
}

TEST_P(PayloadStorePromotionTest,
       CleanupFailureReportsWhetherCurrentWasPublished) {
  for (const bool publish : {false, true}) {
    ResetManifests();
    const auto recovery = root / ".previous_good-recovery.json";
    const auto result = Promote([&](const auto& path, auto phase) {
      if (path.filename() != "current.json" ||
          phase != ManifestWritePhase::kCreate)
        return false;
      // Preserve the snapshot in a nonempty directory to make unlink fail.
      const auto bytes = ReadFile(recovery);
      std::filesystem::remove(recovery);
      Write(recovery / "original", bytes);
      return !publish;
    });
    EXPECT_FALSE(result);
    EXPECT_NE(result.error.find("cannot remove previous_good recovery"),
              std::string::npos);
    EXPECT_EQ(
        result.error.find("current manifest published") != std::string::npos,
        publish);
    EXPECT_EQ(ReadFile(recovery / "original"), previous_bytes);
    if (publish) {
      EXPECT_EQ(
          nlohmann::json::parse(ReadFile(root / "current.json"))["payload_id"],
          candidate_id);
      EXPECT_EQ(ReadFile(root / "previous_good.json"), current_bytes);
    } else {
      EXPECT_EQ(ReadFile(root / "current.json"), current_bytes);
      EXPECT_EQ(ReadFile(root / "previous_good.json"), previous_bytes);
    }
    PayloadStore store(root, compatibility);
    EXPECT_FALSE(store.CollectGarbage({}));
    EXPECT_FALSE(Promote());
    std::filesystem::remove_all(recovery);
  }
}

TEST_P(PayloadStorePromotionTest, JsonManifestSchemaTypeReturnsError) {
  Write(root / "current.json", "{\"schema_version\":\"1\"}\n");
  ASSERT_EXIT(
      {
        PayloadStore store(root, compatibility);
        const auto result = store.InspectCurrent();
        std::_Exit(!result && !result.error.empty() ? 0 : 10);
      },
      ::testing::ExitedWithCode(0), "");
}

TEST_P(PayloadStorePromotionTest, JsonIntegrityNestedHashTypeReturnsError) {
  const auto prepared = temporary.root() / "prepared";
  auto metadata =
      nlohmann::json::parse(ReadFile(prepared / "roblox_payload.json"));
  metadata["sha256"]["libroblox"] = false;
  Write(prepared / "roblox_payload.json", metadata.dump());
  ASSERT_EXIT(
      {
        const auto result = InspectPreparedPayload(prepared);
        std::_Exit(!result && !result.error.empty() ? 0 : 10);
      },
      ::testing::ExitedWithCode(0), "");
}

TEST_P(PayloadStorePromotionTest, JsonCatalogFlagTypeReturnsError) {
  auto catalog = nlohmann::json::parse(ReadFile(compatibility));
  catalog["profiles"][0]["default_allowed"] = "true";
  Write(compatibility, catalog.dump());
  ASSERT_EXIT(
      {
        const auto result = LoadCompatibilityCatalog(compatibility);
        std::_Exit(!result && !result.error.empty() ? 0 : 10);
      },
      ::testing::ExitedWithCode(0), "");
}

std::string JsonWithOverflowNumber(nlohmann::json document,
                                   const nlohmann::json::json_pointer& field) {
  document[field] = "overflow-number";
  std::string contents = document.dump();
  const auto offset = contents.find("\"overflow-number\"");
  contents.replace(offset, std::string("\"overflow-number\"").size(),
                   "18446744073709551616");
  return contents;
}

TEST_P(PayloadStorePromotionTest, JsonManifestRejectsInvalidFields) {
  ASSERT_TRUE(Promote());
  const auto valid = nlohmann::json::parse(ReadFile(root / "current.json"));
  std::vector<std::string> cases = {"null", "[]", "true", "1"};
  for (const char* field :
       {"schema_version", "payload_id", "payload_path", "version_name",
        "version_code", "elf_build_id", "host_abi_profile_path",
        "compatibility_manifest_path", "approval_path", "payload_sha256"}) {
    for (const auto& bad :
         nlohmann::json::array({nullptr, true, 42, nlohmann::json::object(),
                                nlohmann::json::array()})) {
      auto document = valid;
      document[field] = bad;
      cases.push_back(document.dump());
    }
    if (std::string_view(field).find("_path") == std::string_view::npos ||
        std::string_view(field) == "payload_path") {
      if (std::string_view(field) != "payload_sha256") {
        auto document = valid;
        document.erase(field);
        cases.push_back(document.dump());
      }
    }
  }
  for (const auto& bad :
       nlohmann::json::array({"1", 0, -1, 1.0, 4294967297ULL})) {
    for (const char* field : {"schema_version", "version_code"}) {
      auto document = valid;
      document[field] = bad;
      cases.push_back(document.dump());
    }
  }
  cases.push_back(JsonWithOverflowNumber(
      valid, nlohmann::json::json_pointer("/version_code")));
  cases.push_back(JsonWithOverflowNumber(
      valid, nlohmann::json::json_pointer("/schema_version")));
  for (const auto& contents : cases) {
    SCOPED_TRACE(contents);
    Write(root / "current.json", contents);
    ASSERT_EXIT(
        {
          PayloadStore store(root, compatibility);
          const auto inspected = store.InspectCurrent();
          const auto verified = store.VerifyCurrent();
          std::_Exit(!inspected && !inspected.error.empty() && !verified &&
                             !verified.error.empty()
                         ? 0
                         : 10);
        },
        ::testing::ExitedWithCode(0), "");
  }
}

TEST_P(PayloadStorePromotionTest, JsonIntegrityRejectsInvalidFields) {
  const auto prepared = temporary.root() / "prepared";
  const auto valid =
      nlohmann::json::parse(ReadFile(prepared / "roblox_payload.json"));
  std::vector<std::string> cases = {"null", "[]", "true", "1"};
  const std::vector<std::string> fields = {
      "/schema_version",
      "/package",
      "/version_name",
      "/version_code",
      "/elf_build_id",
      "/sha256",
      "/assets",
      "/sha256/libroblox",
      "/sha256/base_apk",
      "/sha256/" + std::string(compat::kGuestSplitApkHashKey),
      "/assets/file_count",
      "/assets/sha256_tree"};
  for (const auto& field : fields) {
    const nlohmann::json::json_pointer pointer(field);
    auto missing = valid;
    const auto slash = field.find_last_of('/');
    missing[nlohmann::json::json_pointer(field.substr(0, slash))].erase(
        field.substr(slash + 1));
    cases.push_back(missing.dump());
    for (const auto& bad : nlohmann::json::array(
             {nullptr, true, -1, 1.5, nlohmann::json::array()})) {
      auto document = valid;
      document[pointer] = bad;
      cases.push_back(document.dump());
    }
  }
  for (const char* field :
       {"/schema_version", "/version_code", "/assets/file_count"}) {
    cases.push_back(
        JsonWithOverflowNumber(valid, nlohmann::json::json_pointer(field)));
  }
  for (const char* field :
       {"/schema_version", "/version_code", "/assets/file_count"}) {
    auto string_number = valid;
    string_number[nlohmann::json::json_pointer(field)] = "1";
    cases.push_back(string_number.dump());
  }
  auto zero_version = valid;
  zero_version["version_code"] = 0;
  cases.push_back(zero_version.dump());
  auto wrapped_schema = valid;
  wrapped_schema["schema_version"] = 4294967297ULL;
  cases.push_back(wrapped_schema.dump());
  if (std::numeric_limits<std::size_t>::max() <
      std::numeric_limits<std::uint64_t>::max()) {
    auto too_many = valid;
    too_many["assets"]["file_count"] =
        static_cast<std::uint64_t>(std::numeric_limits<std::size_t>::max()) + 1;
    cases.push_back(too_many.dump());
  }
  for (const auto& contents : cases) {
    SCOPED_TRACE(contents);
    Write(prepared / "roblox_payload.json", contents);
    ASSERT_EXIT(
        {
          const auto inspected = InspectPreparedPayload(prepared);
          const auto verified = VerifyPreparedPayload(prepared);
          PayloadStore store(root, compatibility);
          const auto staged = store.Stage(prepared);
          std::_Exit(!inspected && !inspected.error.empty() && !verified &&
                             !verified.error.empty() && !staged &&
                             !staged.error.empty()
                         ? 0
                         : 10);
        },
        ::testing::ExitedWithCode(0), "");
  }
}

TEST_P(PayloadStorePromotionTest, JsonCatalogRejectsInvalidFields) {
  const auto valid = nlohmann::json::parse(ReadFile(compatibility));
  std::vector<std::string> cases = {"null", "[]", "true", "1"};
  for (const char* field : {"schema_version", "profiles"}) {
    auto missing = valid;
    missing.erase(field);
    cases.push_back(missing.dump());
    for (const auto& bad : nlohmann::json::array(
             {nullptr, true, "wrong", 1.5, nlohmann::json::object()})) {
      auto document = valid;
      document[field] = bad;
      cases.push_back(document.dump());
    }
  }
  for (const char* field :
       {"status", "default_allowed", "allow_legacy_binary_patches",
        "version_name", "version_code", "elf_build_id", "abi"}) {
    for (const auto& bad :
         nlohmann::json::array({nullptr, 1.5, nlohmann::json::object(),
                                nlohmann::json::array()})) {
      auto document = valid;
      document["profiles"][0][field] = bad;
      cases.push_back(document.dump());
    }
    if (std::string_view(field) == "version_name" ||
        std::string_view(field) == "version_code" ||
        std::string_view(field) == "elf_build_id") {
      auto missing = valid;
      missing["profiles"][0].erase(field);
      cases.push_back(missing.dump());
    }
  }
  for (const char* field : {"default_allowed", "allow_legacy_binary_patches"}) {
    for (const auto& bad : nlohmann::json::array({"true", 1})) {
      auto document = valid;
      document["profiles"][0][field] = bad;
      cases.push_back(document.dump());
    }
  }
  for (const auto& bad : nlohmann::json::array({-1, "2628", 0})) {
    auto document = valid;
    document["profiles"][0]["version_code"] = bad;
    cases.push_back(document.dump());
  }
  cases.push_back(JsonWithOverflowNumber(
      valid, nlohmann::json::json_pointer("/profiles/0/version_code")));
  cases.push_back(JsonWithOverflowNumber(
      valid, nlohmann::json::json_pointer("/schema_version")));
  auto wrapped_schema = valid;
  wrapped_schema["schema_version"] = 4294967297ULL;
  cases.push_back(wrapped_schema.dump());
  for (const auto& contents : cases) {
    SCOPED_TRACE(contents);
    Write(compatibility, contents);
    ASSERT_EXIT(
        {
          const auto result = LoadCompatibilityCatalog(compatibility);
          std::_Exit(!result && !result.error.empty() ? 0 : 10);
        },
        ::testing::ExitedWithCode(0), "");
  }
}

TEST_P(PayloadStorePromotionTest,
       JsonOptionalDefaultsAndNumericLimitsStayValid) {
  ASSERT_TRUE(Promote());
  const auto activation =
      nlohmann::json::parse(ReadFile(root / "current.json"));
  PayloadStore store(root, compatibility);
  for (const bool absent : {false, true}) {
    auto document = activation;
    for (const char* field : {"host_abi_profile_path",
                              "compatibility_manifest_path", "approval_path"}) {
      if (absent)
        document.erase(field);
      else
        document[field] = "";
    }
    document.erase("payload_sha256");
    Write(root / "current.json", document.dump());
    ASSERT_TRUE(store.InspectCurrent());
  }
  Write(root / "current.json", activation.dump());
  ASSERT_TRUE(store.VerifyCurrent());

  const auto prepared = temporary.root() / "prepared";
  auto metadata =
      nlohmann::json::parse(ReadFile(prepared / "roblox_payload.json"));
  metadata["version_code"] = std::numeric_limits<std::uint64_t>::max();
  metadata["assets"]["file_count"] = 0;
  Write(prepared / "roblox_payload.json", metadata.dump());
  auto inspected = InspectPreparedPayload(prepared);
  ASSERT_TRUE(inspected) << inspected.error;
  EXPECT_EQ(inspected.metadata.version_code,
            std::numeric_limits<std::uint64_t>::max());
  EXPECT_EQ(inspected.metadata.asset_file_count, 0U);
  metadata["assets"]["file_count"] = std::numeric_limits<std::size_t>::max();
  Write(prepared / "roblox_payload.json", metadata.dump());
  inspected = InspectPreparedPayload(prepared);
  ASSERT_TRUE(inspected) << inspected.error;
  EXPECT_EQ(inspected.metadata.asset_file_count,
            std::numeric_limits<std::size_t>::max());

  const auto catalog = nlohmann::json::parse(ReadFile(compatibility));
  for (const char* field :
       {"status", "default_allowed", "allow_legacy_binary_patches", "abi"}) {
    auto document = catalog;
    auto extra = catalog["profiles"][0];
    extra.erase(field);
    document["profiles"].push_back(extra);
    Write(compatibility, document.dump());
    const auto result = LoadCompatibilityCatalog(compatibility);
    ASSERT_TRUE(result) << result.error;
    // A profile without abi means x86_64, so only an x86_64 host counts it.
    const bool defaults_to_host =
        std::string_view(field) == "abi" && compat::kGuestAbi == "x86_64";
    EXPECT_EQ(result.profiles.size(), defaults_to_host ? 2U : 1U);
  }
  auto document = catalog;
  document["profiles"][0]["version_code"] =
      std::numeric_limits<std::uint64_t>::max();
  auto foreign = document["profiles"][0];
  foreign["abi"] = "foreign-abi";
  document["profiles"].push_back(foreign);
  document["profiles"].push_back(nullptr);
  document["profiles"].push_back(nlohmann::json::array());
  Write(compatibility, document.dump());
  const auto result = LoadCompatibilityCatalog(compatibility);
  ASSERT_TRUE(result) << result.error;
  ASSERT_EQ(result.profiles.size(), 1U);
  EXPECT_EQ(result.profiles[0].version_code,
            std::numeric_limits<std::uint64_t>::max());
}

INSTANTIATE_TEST_SUITE_P(Publication, PayloadStorePromotionTest,
                         ::testing::Values(false, true));

class UpdateCoordinatorTest : public PayloadStorePromotionTest {
 protected:
  void SetUp() override {
    PayloadStorePromotionTest::SetUp();
    ASSERT_FALSE(GetParam());
    ASSERT_TRUE(Promote());
    active_id = candidate_id;
    const auto prepared = temporary.root() / "newer-prepared";
    std::filesystem::copy(temporary.root() / "prepared", prepared,
                          std::filesystem::copy_options::recursive);
    Write(prepared / "libroblox.so", "newer-native-library");
    auto metadata =
        nlohmann::json::parse(ReadFile(prepared / "roblox_payload.json"));
    metadata["version_name"] = "2.734.917";
    metadata["version_code"] = 2908;
    metadata["elf_build_id"] = std::string(40, 'b');
    metadata["sha256"]["libroblox"] =
        HashRegularFile(prepared / "libroblox.so");
    Write(prepared / "roblox_payload.json", metadata.dump());
    auto catalog = nlohmann::json::parse(ReadFile(compatibility));
    auto newer = catalog["profiles"][0];
    newer["version_name"] = metadata["version_name"];
    newer["version_code"] = metadata["version_code"];
    newer["elf_build_id"] = metadata["elf_build_id"];
    catalog["profiles"].push_back(newer);
    Write(compatibility, catalog.dump());
    PayloadStore store(root, compatibility, runtime);
    const auto staged = store.Stage(prepared);
    ASSERT_TRUE(staged) << staged.error;
    newer_id = staged.payload_id;
    ASSERT_TRUE(store.VerifyCurrent());
    const auto identity = compat::ReadElfBuildId(runtime.string());
    ASSERT_TRUE(identity) << identity.error;
    paths.config_file = temporary.root() / "config.yaml";
    Write(paths.config_file,
          "version: 1\nupdates:\n  automatic: true\n  source: apk-pure\n");
    paths.data_root = root;
    paths.cache_root = temporary.root() / "cache";
    paths.state_root = temporary.root() / "state";
    paths.compatibility_manifest = compatibility;
    paths.runtime_binary = runtime;
    request.startup_preflight = true;
    request.install_waiting = true;
    request.check_latest = false;
    request.run_canary = true;
    script = temporary.root() / "canary.sh";
    WriteScript();
  }

  void WriteScript(bool accepted = true, const std::string& first = "") {
    Write(
        script,
        "#!/bin/sh\n" + first +
            "cat <<'READY'\n"
        "[compat] legacy binary patches: disabled\n"
        "[compat] signal-recovery handler disabled\n"
        "[compat] native allocator retained; host allocator bridges disabled\n"
        "[window] vkQueuePresentKHR #240 window=0x1234\n"
        "[window] first Roblox Vulkan frame presented\n"
        "[vulkan] SDL WSI adapter shut down\n"
        "[window] OpenGL ES context version=3.2\n"
        "[window] EGL context and surface initialized via SDL3\n"
        "[window] SwapBuffers #1 window=0x1234\n"
        "[window] first Roblox frame presented\n"
        "[main] Roblox lifecycle shutdown: Stopped\nREADY\n" +
            std::string(accepted ? "" : "echo '[FATAL] rejected graphics'\n"));
    ASSERT_EQ(chmod(script.c_str(), 0700), 0);
  }

  CanarySpawn Spawn(int initial_error = 0) {
    return [this, initial_error](pid_t* child, const char*,
                                 const posix_spawn_file_actions_t* actions,
                                 const posix_spawnattr_t* attributes,
                                 char* const arguments[],
                                 char* const environment[]) {
      ++spawns;
      if (spawns == 1 && initial_error != 0) return initial_error;
      return posix_spawn(child, script.c_str(), actions, attributes, arguments,
                         environment);
    };
  }

  std::string CurrentId() const {
    PayloadStore store(root, compatibility, paths.runtime_binary);
    const auto current = store.VerifyCurrent();
    EXPECT_TRUE(current) << current.error;
    return current.payload_id;
  }

  std::uint64_t RejectedVersion() const {
    const auto state = ReadStateFile(root / "update.json");
    if (!state.contains("latest_rejected")) return 0;
    return state["latest_rejected"].value("version_code", std::uint64_t{0});
  }

  void FailOnce(int spawn_error = 0) {
    WriteScript(false);
    request.canary_spawn = Spawn(spawn_error);
    const auto result = RunUpdate(paths, request);
    ASSERT_TRUE(result) << result.error;
    EXPECT_TRUE(result.changed);
    EXPECT_EQ(result.payload_id, newer_id);
    EXPECT_EQ(CurrentId(), newer_id);
    // Without a window first, then with one.
    EXPECT_EQ(spawns, spawn_error != 0 ? 1 : 2);
    EXPECT_EQ(RejectedVersion(), 2908U);
    EXPECT_EQ(RetryKeys(root, "rejected:").size(), 0U);
    WriteScript();
  }

  CanaryOptions Options() const {
    CanaryOptions options;
    options.runtime_binary = paths.runtime_binary;
    options.payload_directory = root / "payloads" / newer_id;
    options.compatibility_manifest = compatibility;
    options.cache_root = paths.cache_root;
    options.state_root = paths.state_root;
    options.timeout_seconds = 2;
    return options;
  }

  UpdatePaths paths;
  UpdateRequest request;
  std::filesystem::path script;
  std::string active_id, newer_id;
  int spawns = 0;
};

TEST_P(UpdateCoordinatorTest, AFailedTestLaunchStillInstallsTheBuild) {
  FailOnce();
  const auto second = RunUpdate(paths, request);
  ASSERT_TRUE(second) << second.error;
  EXPECT_FALSE(second.changed);
  EXPECT_EQ(CurrentId(), newer_id);
  EXPECT_EQ(spawns, 2) << "an installed build is not tested again";
}

TEST_P(UpdateCoordinatorTest, TestLaunchesShowNoWindow) {
  WriteScript(true, "[ \"$NIGHTCAP_HIDDEN_WINDOW\" = 1 ] || exit 1\n");
  request.canary_spawn = Spawn();
  const auto result = RunUpdate(paths, request);
  ASSERT_TRUE(result) << result.error;
  EXPECT_EQ(RejectedVersion(), 0U);
}

TEST_P(UpdateCoordinatorTest, AFailedHiddenLaunchRunsAgainWithAWindow) {
  WriteScript(true, "[ -z \"$NIGHTCAP_HIDDEN_WINDOW\" ] || exit 1\n");
  request.canary_spawn = Spawn();
  const auto result = RunUpdate(paths, request);
  ASSERT_TRUE(result) << result.error;
  EXPECT_EQ(RejectedVersion(), 0U);
}

TEST_P(UpdateCoordinatorTest, AnUntestableBuildIsStillInstalled) {
  request.canary_spawn = Spawn(EAGAIN);
  const auto result = RunUpdate(paths, request);
  ASSERT_TRUE(result) << result.error;
  EXPECT_TRUE(result.changed);
  EXPECT_EQ(CurrentId(), newer_id);
  EXPECT_EQ(spawns, 1);
  EXPECT_NE(result.message.find("could not be tested"), std::string::npos)
      << result.message;
  EXPECT_EQ(RejectedVersion(), 0U) << "an untested build did not fail";
}

TEST_P(UpdateCoordinatorTest, ASpawnFailureStillInstallsTheBuild) {
  FailOnce(ENOEXEC);
}

TEST_P(UpdateCoordinatorTest, APassingTestLaunchClearsAnOldRejection) {
  auto state = ReadStateFile(root / "update.json");
  if (!state.is_object()) state = nlohmann::json::object();
  state["latest_rejected"] = {{"version_name", "2.734.917"},
                              {"version_code", 2908},
                              {"runtime_build_id", std::string(40, 'f')}};
  ASSERT_TRUE(WriteStateFile(root / "update.json", state));
  request.canary_spawn = Spawn();
  const auto result = RunUpdate(paths, request);
  ASSERT_TRUE(result) << result.error;
  EXPECT_TRUE(result.changed);
  EXPECT_EQ(RejectedVersion(), 0U);
}

TEST_P(UpdateCoordinatorTest, AnUntestedInstallKeepsTheRejection) {
  auto state = ReadStateFile(root / "update.json");
  if (!state.is_object()) state = nlohmann::json::object();
  state["latest_rejected"] = {{"version_name", "2.734.917"},
                              {"version_code", 2908},
                              {"runtime_build_id", std::string(40, 'f')}};
  ASSERT_TRUE(WriteStateFile(root / "update.json", state));
  request.run_canary = false;
  const auto result = RunUpdate(paths, request);
  ASSERT_TRUE(result) << result.error;
  EXPECT_TRUE(result.changed);
  EXPECT_EQ(spawns, 0);
  EXPECT_EQ(RejectedVersion(), 2908U);
}

TEST_P(UpdateCoordinatorTest, StartupKeepsTheCurrentPayloadWhenUpdatesAreOff) {
  request.canary_spawn = Spawn();
  Write(paths.config_file,
        "version: 1\nupdates:\n  automatic: false\n  source: apk-pure\n");
  const auto off = RunUpdate(paths, request);
  ASSERT_TRUE(off) << off.error;
  EXPECT_FALSE(off.changed);
  EXPECT_EQ(off.payload_id, active_id);
  EXPECT_EQ(CurrentId(), active_id);
  EXPECT_EQ(spawns, 0);
  EXPECT_NE(off.message.find("updates are disabled"), std::string::npos);

  Write(paths.config_file,
        "version: 1\nupdates:\n  automatic: true\n  source: apk-pure\n");
  const auto on = RunUpdate(paths, request);
  ASSERT_TRUE(on) << on.error;
  EXPECT_TRUE(on.changed);
  EXPECT_EQ(CurrentId(), newer_id);
}

TEST_P(UpdateCoordinatorTest, CanaryReportsSpawnEagainAndCleansItsWorkspace) {
  auto options = Options();
  options.spawn = Spawn(EAGAIN);
  const auto result = RunReadinessCanary(options);
  EXPECT_FALSE(result);
  EXPECT_EQ(result.spawn_error, EAGAIN);
  EXPECT_EQ(result.exit_code, -1);
  EXPECT_FALSE(result.error.empty());
  EXPECT_EQ(spawns, 1);
  EXPECT_TRUE(std::filesystem::is_regular_file(result.log_path));
  EXPECT_EQ(CurrentId(), active_id);
  for (const auto& entry :
       std::filesystem::directory_iterator(paths.cache_root)) {
    EXPECT_NE(entry.path().filename().string().find(".native-update-canary"),
              0U);
  }
  EXPECT_EQ(RetryKeys(root, "rejected:").size(), 0U);
}

TEST_P(UpdateCoordinatorTest, CanaryFailureBeforeSpawnHasNoSpawnError) {
  auto options = Options();
  options.spawn = Spawn(EAGAIN);
  options.timeout_seconds = 0;
  const auto result = RunReadinessCanary(options);
  EXPECT_FALSE(result);
  EXPECT_EQ(result.spawn_error, 0);
  EXPECT_EQ(result.exit_code, -1);
  EXPECT_FALSE(result.error.empty());
  EXPECT_EQ(spawns, 0);
}

INSTANTIATE_TEST_SUITE_P(Startup, UpdateCoordinatorTest,
                         ::testing::Values(false));

TEST(PayloadStoreTest, CollectsSupersededPayloadsAndKeepsTheRollbackTarget) {
  TemporaryDirectory temporary;
  const std::filesystem::path root = temporary.root() / "store";
  const std::string active = "2998-" + std::string(40, 'a');
  const std::string rollback = "2908-" + std::string(40, 'b');
  const std::string reference = "2628-" + std::string(40, 'c');
  const std::string superseded = "2546-" + std::string(40, 'd');
  const std::string abandoned = ".stage-" + superseded + "-4242";
  for (const std::string& id : {active, rollback, reference, superseded,
                                abandoned}) {
    Write(root / "payloads" / id / "libroblox.so", "payload bytes");
  }
  // Payloads are published read-only; the collector has to cope.
  ASSERT_EQ(chmod((root / "payloads" / superseded).c_str(), 0555), 0);
  Write(root / "current.json", ActivationManifestFixture(active));
  Write(root / "previous_good.json", ActivationManifestFixture(rollback));

  PayloadStore store(root, temporary.root() / "compatibility.json");
  const PayloadGarbageResult collected = store.CollectGarbage({reference});
  ASSERT_TRUE(collected) << collected.error;
  EXPECT_EQ(collected.removed.size(), 2U);
  EXPECT_GT(collected.freed_bytes, 0U);
  EXPECT_TRUE(std::filesystem::exists(root / "payloads" / active));
  EXPECT_TRUE(std::filesystem::exists(root / "payloads" / rollback));
  EXPECT_TRUE(std::filesystem::exists(root / "payloads" / reference));
  EXPECT_FALSE(std::filesystem::exists(root / "payloads" / superseded));
  EXPECT_FALSE(std::filesystem::exists(root / "payloads" / abandoned));
}

// #110: the metadata carries the moment of preparation, so restaging the same
// bytes quarantined the running payload, took it out of payloads/, and left
// the next launch to download it again.
TEST(PayloadStoreTest, RestagingIdenticalBytesKeepsTheInstalledPayload) {
  TemporaryDirectory temporary;
  const std::filesystem::path prepared = temporary.root() / "prepared";
  const std::filesystem::path restaged = temporary.root() / "restaged";
  Write(prepared / "libroblox.so", "native-library");
  Write(prepared / "sober_apk/base.apk", "base-apk");
  Write(prepared / "sober_apk" / compat::kGuestSplitApkFile, "split-apk");
  Write(prepared / "assets/content/fixture", "asset");
  std::string error;
  std::size_t asset_count = 0;
  const std::string asset_hash =
      HashAssetTree(prepared / "assets", &asset_count, &error);
  ASSERT_TRUE(error.empty()) << error;
  nlohmann::json metadata = {
      {"schema_version", 1},
      {"package", "com.roblox.client"},
      {"version_name", "2.727.1199"},
      {"version_code", 2628},
      {"elf_build_id", "1686400865ae0e408cd7bd67de7a439625c6fd13"},
      {"sha256",
       {{"libroblox", HashRegularFile(prepared / "libroblox.so")},
        {"base_apk", HashRegularFile(prepared / "sober_apk/base.apk")},
        {std::string(compat::kGuestSplitApkHashKey),
         HashRegularFile(prepared / "sober_apk" / compat::kGuestSplitApkFile)}}},
      {"assets", {{"file_count", asset_count}, {"sha256_tree", asset_hash}}},
      {"source", "apk-pure-native"},
      {"imported_at", "2026-09-04T03:49:16Z"},
  };
  Write(prepared / "roblox_payload.json", metadata.dump(2) + "\n");
  std::filesystem::copy(prepared, restaged,
                        std::filesystem::copy_options::recursive);
  metadata["imported_at"] = "2026-09-04T04:12:55Z";
  Write(restaged / "roblox_payload.json", metadata.dump(2) + "\n");

  const std::filesystem::path store_root = temporary.root() / "store";
  PayloadStore store(store_root, temporary.root() / "compatibility.json");
  const PayloadStoreResult initial = store.Stage(prepared);
  ASSERT_TRUE(initial) << initial.error;
  const auto written_at =
      std::filesystem::last_write_time(initial.payload_directory);

  const PayloadStoreResult again = store.Stage(restaged);
  ASSERT_TRUE(again) << again.error;
  EXPECT_EQ(again.payload_id, initial.payload_id);
  EXPECT_EQ(std::filesystem::last_write_time(initial.payload_directory),
            written_at);
  EXPECT_FALSE(std::filesystem::exists(store_root / "quarantine"));
}

TEST(PayloadStoreTest, CollectsNothingWhileTheStoreIsUnreadable) {
  TemporaryDirectory temporary;
  const std::filesystem::path root = temporary.root() / "store";
  const std::string superseded = "2546-" + std::string(40, 'd');
  Write(root / "payloads" / superseded / "libroblox.so", "payload bytes");
  Write(root / "current.json", "{not json\n");

  PayloadStore store(root, temporary.root() / "compatibility.json");
  const PayloadGarbageResult collected = store.CollectGarbage({});
  EXPECT_FALSE(collected);
  EXPECT_TRUE(std::filesystem::exists(root / "payloads" / superseded));
}

TEST(PayloadStoreTest, StagesAndPromotesVerifiedExactPayload) {
  TemporaryDirectory temporary;
  const std::filesystem::path prepared = temporary.root() / "prepared";
  Write(prepared / "libroblox.so", "native-library");
  Write(prepared / "sober_apk/base.apk", "base-apk");
  Write(prepared / "sober_apk" / compat::kGuestSplitApkFile, "split-apk");
  Write(prepared / "assets/content/fixture", "asset");
  std::string error;
  std::size_t asset_count = 0;
  const std::string asset_hash =
      HashAssetTree(prepared / "assets", &asset_count, &error);
  ASSERT_TRUE(error.empty()) << error;
  constexpr std::string_view kBuildId =
      "1686400865ae0e408cd7bd67de7a439625c6fd13";
  nlohmann::json metadata = {
      {"schema_version", 1},
      {"package", "com.roblox.client"},
      {"version_name", "2.727.1199"},
      {"version_code", 2628},
      {"elf_build_id", kBuildId},
      {"sha256",
       {{"libroblox", HashRegularFile(prepared / "libroblox.so")},
        {"base_apk", HashRegularFile(prepared / "sober_apk/base.apk")},
        {std::string(compat::kGuestSplitApkHashKey),
         HashRegularFile(prepared / "sober_apk" / compat::kGuestSplitApkFile)}}},
      {"assets", {{"file_count", asset_count}, {"sha256_tree", asset_hash}}},
  };
  Write(prepared / "roblox_payload.json", metadata.dump(2) + "\n");
  const std::filesystem::path compatibility =
      temporary.root() / "compatibility.json";
  Write(compatibility,
        "{\"schema_version\":1,\"profiles\":[{"
        "\"abi\":\"" + std::string(compat::kGuestAbi) + "\","
        "\"version_name\":\"2.727.1199\",\"version_code\":2628,"
        "\"elf_build_id\":\"1686400865ae0e408cd7bd67de7a439625c6fd13\","
        "\"status\":\"supported\",\"default_allowed\":true,"
        "\"allow_legacy_binary_patches\":false,\"abi\":\"" +
        std::string(compat::kGuestAbi) + "\"}]}\n");
  PayloadStore store(temporary.root() / "store", compatibility);
  const PayloadStoreResult staged = store.Stage(prepared);
  ASSERT_TRUE(staged) << staged.error;
  const PayloadStoreResult promoted = store.Promote(staged.payload_id);
  ASSERT_TRUE(promoted) << promoted.error;
  const PayloadStoreResult current = store.VerifyCurrent();
  ASSERT_TRUE(current) << current.error;
  EXPECT_EQ(current.payload_id,
            "2628-1686400865ae0e408cd7bd67de7a439625c6fd13");
  const nlohmann::json activation = nlohmann::json::parse(
      ReadFile(temporary.root() / "store/current.json"));
  EXPECT_EQ(activation["version_name"], metadata["version_name"]);
  EXPECT_EQ(activation["version_code"], metadata["version_code"]);
  EXPECT_EQ(activation["elf_build_id"], metadata["elf_build_id"]);
  EXPECT_EQ(activation["payload_sha256"],
            metadata["sha256"]["libroblox"]);

  nlohmann::json tampered_activation = activation;
  tampered_activation["payload_sha256"] = std::string(64, '0');
  Write(temporary.root() / "store/current.json",
        tampered_activation.dump(2) + "\n");
  const PayloadStoreResult tampered = store.VerifyCurrent();
  EXPECT_FALSE(tampered);
  EXPECT_EQ(tampered.error,
            "active payload manifest hash does not match payload");

  Write(temporary.root() / "store/current.json", activation.dump(2) + "\n");
  const std::filesystem::path records = temporary.root() / "records";
  ASSERT_TRUE(store.VerifyCurrent(records));
  std::vector<std::string> recorded;
  for (const auto& entry : std::filesystem::directory_iterator(records)) {
    recorded.push_back(ReadFile(entry.path()));
  }
  ASSERT_EQ(recorded.size(), 1U);
  const std::string library_sha256 = metadata["sha256"]["libroblox"];
  EXPECT_NE(recorded[0].find(library_sha256), std::string::npos);

  const std::filesystem::path library =
      current.payload_directory / "libroblox.so";
  ASSERT_EQ(chmod(library.c_str(), 0600), 0);
  Write(library, "Native-library");
  const PayloadStoreResult rewritten = store.VerifyCurrent(records);
  EXPECT_FALSE(rewritten);
  EXPECT_EQ(rewritten.error, "current payload library hash mismatch");
}

TEST(PayloadStoreTest, RestagesReadOnlyCorruptPayloadCollision) {
  TemporaryDirectory temporary;
  const std::filesystem::path prepared = temporary.root() / "prepared";
  Write(prepared / "libroblox.so", "native-library");
  Write(prepared / "sober_apk/base.apk", "base-apk");
  Write(prepared / "sober_apk" / compat::kGuestSplitApkFile, "split-apk");
  Write(prepared / "assets/content/fixture", "asset");
  std::string error;
  std::size_t asset_count = 0;
  const std::string asset_hash =
      HashAssetTree(prepared / "assets", &asset_count, &error);
  ASSERT_TRUE(error.empty()) << error;
  constexpr std::string_view kBuildId =
      "1686400865ae0e408cd7bd67de7a439625c6fd13";
  const nlohmann::json metadata = {
      {"schema_version", 1},
      {"package", "com.roblox.client"},
      {"version_name", "2.727.1199"},
      {"version_code", 2628},
      {"elf_build_id", kBuildId},
      {"sha256",
       {{"libroblox", HashRegularFile(prepared / "libroblox.so")},
        {"base_apk", HashRegularFile(prepared / "sober_apk/base.apk")},
        {std::string(compat::kGuestSplitApkHashKey),
         HashRegularFile(prepared / "sober_apk" / compat::kGuestSplitApkFile)}}},
      {"assets", {{"file_count", asset_count}, {"sha256_tree", asset_hash}}},
  };
  Write(prepared / "roblox_payload.json", metadata.dump(2) + "\n");

  const std::filesystem::path store_root = temporary.root() / "store";
  PayloadStore store(store_root, temporary.root() / "compatibility.json");
  const PayloadStoreResult initial = store.Stage(prepared);
  ASSERT_TRUE(initial) << initial.error;

  const std::filesystem::path stored_metadata =
      initial.payload_directory / "roblox_payload.json";
  std::error_code filesystem_error;
  std::filesystem::permissions(stored_metadata,
                               std::filesystem::perms::owner_write,
                               std::filesystem::perm_options::add,
                               filesystem_error);
  ASSERT_FALSE(filesystem_error);
  Write(stored_metadata, "corrupt\n");
  std::filesystem::permissions(stored_metadata,
                               std::filesystem::perms::owner_read,
                               std::filesystem::perm_options::replace,
                               filesystem_error);
  ASSERT_FALSE(filesystem_error);

  const PayloadStoreResult recovered = store.Stage(prepared);
  ASSERT_TRUE(recovered) << recovered.error;
  EXPECT_TRUE(VerifyPreparedPayload(recovered.payload_directory));

  const std::filesystem::path quarantine = store_root / "quarantine";
  std::filesystem::directory_iterator iterator(quarantine, filesystem_error);
  ASSERT_FALSE(filesystem_error);
  ASSERT_NE(iterator, std::filesystem::directory_iterator());
  const auto quarantined_status = iterator->symlink_status(filesystem_error);
  ASSERT_FALSE(filesystem_error);
  EXPECT_EQ(quarantined_status.permissions() &
                std::filesystem::perms::owner_write,
            std::filesystem::perms::none);
  ++iterator;
  EXPECT_EQ(iterator, std::filesystem::directory_iterator());
}

// Promotion is separated from staging by the readiness canaries, which run the
// real client against the staged directory in a child process. A candidate
// modified in that window must never become current, so promotion rehashes the
// immutable bytes even though the very same instance staged them.
TEST(PayloadStoreTest, PromoteRehashesBytesTamperedAfterStaging) {
  TemporaryDirectory temporary;
  const std::filesystem::path prepared = temporary.root() / "prepared";
  Write(prepared / "libroblox.so", "native-library");
  Write(prepared / "sober_apk/base.apk", "base-apk");
  Write(prepared / "sober_apk" / compat::kGuestSplitApkFile, "split-apk");
  Write(prepared / "assets/content/fixture", "asset");
  std::string error;
  std::size_t asset_count = 0;
  const std::string asset_hash =
      HashAssetTree(prepared / "assets", &asset_count, &error);
  ASSERT_TRUE(error.empty()) << error;
  const nlohmann::json metadata = {
      {"schema_version", 1},
      {"package", "com.roblox.client"},
      {"version_name", "2.727.1199"},
      {"version_code", 2628},
      {"elf_build_id", "1686400865ae0e408cd7bd67de7a439625c6fd13"},
      {"sha256",
       {{"libroblox", HashRegularFile(prepared / "libroblox.so")},
        {"base_apk", HashRegularFile(prepared / "sober_apk/base.apk")},
        {std::string(compat::kGuestSplitApkHashKey),
         HashRegularFile(prepared / "sober_apk" / compat::kGuestSplitApkFile)}}},
      {"assets", {{"file_count", asset_count}, {"sha256_tree", asset_hash}}},
  };
  Write(prepared / "roblox_payload.json", metadata.dump(2) + "\n");
  const std::filesystem::path compatibility =
      temporary.root() / "compatibility.json";
  Write(compatibility,
        "{\"schema_version\":1,\"profiles\":[{"
        "\"version_name\":\"2.727.1199\",\"version_code\":2628,"
        "\"elf_build_id\":\"1686400865ae0e408cd7bd67de7a439625c6fd13\","
        "\"status\":\"supported\",\"default_allowed\":true,"
        "\"allow_legacy_binary_patches\":false,\"abi\":\"" +
        std::string(compat::kGuestAbi) + "\"}]}\n");

  const std::filesystem::path store_root = temporary.root() / "store";
  PayloadStore store(store_root, compatibility);
  const PayloadStoreResult staged = store.Stage(prepared);
  ASSERT_TRUE(staged) << staged.error;

  // Stands in for the canary interval. Content bytes only: the metadata still
  // describes the original payload, so nothing short of hashing the contents
  // can detect this.
  const std::filesystem::path asset =
      staged.payload_directory / "assets/content/fixture";
  std::error_code filesystem_error;
  std::filesystem::permissions(asset, std::filesystem::perms::owner_write,
                               std::filesystem::perm_options::add,
                               filesystem_error);
  ASSERT_FALSE(filesystem_error);
  Write(asset, "tampered");

  const PayloadStoreResult promoted = store.Promote(staged.payload_id);
  EXPECT_FALSE(promoted);
  EXPECT_EQ(promoted.error, "payload asset tree does not match metadata");
  EXPECT_FALSE(std::filesystem::exists(store_root / "current.json",
                                       filesystem_error));
}

// The same guarantee holds for a library modified in that window.
TEST(PayloadStoreTest, PromoteRejectsALibraryTamperedAfterStaging) {
  TemporaryDirectory temporary;
  const std::filesystem::path prepared = temporary.root() / "prepared";
  Write(prepared / "libroblox.so", "native-library");
  Write(prepared / "sober_apk/base.apk", "base-apk");
  Write(prepared / "sober_apk" / compat::kGuestSplitApkFile, "split-apk");
  Write(prepared / "assets/content/fixture", "asset");
  std::string error;
  std::size_t asset_count = 0;
  const std::string asset_hash =
      HashAssetTree(prepared / "assets", &asset_count, &error);
  ASSERT_TRUE(error.empty()) << error;
  const nlohmann::json metadata = {
      {"schema_version", 1},
      {"package", "com.roblox.client"},
      {"version_name", "2.727.1199"},
      {"version_code", 2628},
      {"elf_build_id", "1686400865ae0e408cd7bd67de7a439625c6fd13"},
      {"sha256",
       {{"libroblox", HashRegularFile(prepared / "libroblox.so")},
        {"base_apk", HashRegularFile(prepared / "sober_apk/base.apk")},
        {std::string(compat::kGuestSplitApkHashKey),
         HashRegularFile(prepared / "sober_apk" / compat::kGuestSplitApkFile)}}},
      {"assets", {{"file_count", asset_count}, {"sha256_tree", asset_hash}}},
  };
  Write(prepared / "roblox_payload.json", metadata.dump(2) + "\n");
  const std::filesystem::path compatibility =
      temporary.root() / "compatibility.json";
  Write(compatibility,
        "{\"schema_version\":1,\"profiles\":[{"
        "\"version_name\":\"2.727.1199\",\"version_code\":2628,"
        "\"elf_build_id\":\"1686400865ae0e408cd7bd67de7a439625c6fd13\","
        "\"status\":\"supported\",\"default_allowed\":true,"
        "\"allow_legacy_binary_patches\":false,\"abi\":\"" +
        std::string(compat::kGuestAbi) + "\"}]}\n");

  const std::filesystem::path store_root = temporary.root() / "store";
  PayloadStore store(store_root, compatibility);
  const PayloadStoreResult staged = store.Stage(prepared);
  ASSERT_TRUE(staged) << staged.error;

  const std::filesystem::path library =
      staged.payload_directory / "libroblox.so";
  std::error_code filesystem_error;
  std::filesystem::permissions(library, std::filesystem::perms::owner_write,
                               std::filesystem::perm_options::add,
                               filesystem_error);
  ASSERT_FALSE(filesystem_error);
  Write(library, "backdoored");

  const PayloadStoreResult promoted = store.Promote(staged.payload_id);
  EXPECT_FALSE(promoted);
  EXPECT_EQ(promoted.error, "payload hash mismatch: libroblox.so");
  EXPECT_FALSE(std::filesystem::exists(store_root / "current.json",
                                       filesystem_error));
}

TEST(PayloadStoreTest, EmptyResultCannotReportFalsePromotion) {
  const PayloadStoreResult result;
  EXPECT_FALSE(result);
}

TEST(PayloadStoreTest, BindsTheTestRunsOfALatestCandidate) {
  TemporaryDirectory temporary;
  const std::filesystem::path prepared = temporary.root() / "prepared";
  Write(prepared / "libroblox.so", "new-native-library");
  Write(prepared / "sober_apk/base.apk", "new-base-apk");
  Write(prepared / "sober_apk" / compat::kGuestSplitApkFile, "new-split-apk");
  Write(prepared / "assets/content/fixture", "new-asset");
  std::string error;
  std::size_t asset_count = 0;
  const std::string asset_hash =
      HashAssetTree(prepared / "assets", &asset_count, &error);
  ASSERT_TRUE(error.empty()) << error;
  constexpr std::string_view kBuildId =
      "a6c1f5c57f9d7aa3fb99a5fa30565e07e5c88f6a";
  const nlohmann::json metadata = {
      {"schema_version", 1},
      {"package", "com.roblox.client"},
      {"version_name", "2.732.1043"},
      {"version_code", 2814},
      {"abi", std::string(compat::kGuestAbi)},
      {"elf_build_id", kBuildId},
      {"sha256",
       {{"libroblox", HashRegularFile(prepared / "libroblox.so")},
        {"base_apk", HashRegularFile(prepared / "sober_apk/base.apk")},
        {std::string(compat::kGuestSplitApkHashKey),
         HashRegularFile(prepared / "sober_apk" / compat::kGuestSplitApkFile)}}},
      {"assets", {{"file_count", asset_count}, {"sha256_tree", asset_hash}}},
  };
  Write(prepared / "roblox_payload.json", metadata.dump(2) + "\n");
  const std::filesystem::path compatibility =
      temporary.root() / "repository-compatibility.json";
  Write(compatibility,
        "{\"schema_version\":1,\"profiles\":[{"
        "\"version_name\":\"2.727.1199\",\"version_code\":2628,"
        "\"elf_build_id\":\"1686400865ae0e408cd7bd67de7a439625c6fd13\","
        "\"status\":\"supported\",\"default_allowed\":true,"
        "\"allow_legacy_binary_patches\":false,\"abi\":\"" +
        std::string(compat::kGuestAbi) + "\"}]}\n");
  std::error_code filesystem_error;
  const std::filesystem::path runtime =
      std::filesystem::canonical("/proc/self/exe", filesystem_error);
  ASSERT_FALSE(filesystem_error);
  PayloadStore store(temporary.root() / "store", compatibility, runtime);
  const PayloadStoreResult staged = store.Stage(prepared);
  ASSERT_TRUE(staged) << staged.error;

  const std::string payload_id =
      "2814-a6c1f5c57f9d7aa3fb99a5fa30565e07e5c88f6a";
  const std::filesystem::path profile = temporary.root() / "candidate.json";
  Write(profile,
        nlohmann::json(
            {{"schema_version", 1},
             {"elf_build_id", kBuildId},
             {"payload_sha256", metadata["sha256"]["libroblox"]},
             {"payload_id", payload_id},
             {"payload_path", "payloads/" + payload_id},
             {"reference",
              {{"elf_build_id", "1686400865ae0e408cd7bd67de7a439625c6fd13"},
               {"payload_sha256",
                "3e9c26c81186f93458ff65d8a8bc240c220974db02b8"
                "388b91340b77b336997d"}}},
             {"profile", {{"elf_build_id", kBuildId}}},
             {"derivation_anchors", {{"signature_version", 1}}}})
                .dump(2) +
            "\n");
  const std::filesystem::path candidate_compatibility =
      temporary.root() / "candidate-compatibility.json";
  Write(candidate_compatibility,
        nlohmann::json(
            {{"schema_version", 1},
             {"profiles", nlohmann::json::array(
                              {{{"version_name", "2.732.1043"},
                                {"version_code", 2814},
                                {"elf_build_id", kBuildId},
                                {"status", "experimental"},
                                {"default_allowed", true},
                                {"allow_legacy_binary_patches", false},
                                {"allow_host_abi_bridges", true},
                                {"allow_host_constructor_replay", true}}})}})
                .dump(2) +
            "\n");
  const std::array<std::filesystem::path, 2> canary_logs = {
      temporary.root() / "canary-1.log",
      temporary.root() / "canary-2.log",
  };
  Write(canary_logs[0], "first independent Tier C pass\n");
  Write(canary_logs[1], "second independent Tier C pass\n");

  const PayloadStoreResult promoted = store.PromoteProbation(
      staged.payload_id, profile, candidate_compatibility, canary_logs);
  ASSERT_TRUE(promoted) << promoted.error;
  EXPECT_FALSE(promoted.approval_receipt.empty());
  const PayloadStoreResult current = store.VerifyCurrent();
  ASSERT_TRUE(current) << current.error;
  EXPECT_EQ(current.payload_id, payload_id);
  EXPECT_EQ(current.approval_receipt, promoted.approval_receipt);

  // A Mocktail rebuild does not invalidate a canary result for unchanged
  // Roblox bytes. The immutable receipt still binds the two original canary
  // runs, payload, profile, and compatibility manifest to one evidence set.
  nlohmann::json legacy_activation = nlohmann::json::parse(
      ReadFile(temporary.root() / "store/current.json"));
  legacy_activation.erase("payload_sha256");
  Write(temporary.root() / "store/current.json",
        legacy_activation.dump(2) + "\n");
  PayloadStore rebuilt_runtime_store(temporary.root() / "store", compatibility);
  const PayloadStoreResult cached = rebuilt_runtime_store.VerifyCurrent();
  ASSERT_TRUE(cached) << cached.error;
  EXPECT_EQ(cached.payload_id, payload_id);
  EXPECT_EQ(cached.approval_receipt, promoted.approval_receipt);
  const nlohmann::json activation = nlohmann::json::parse(
      ReadFile(temporary.root() / "store/current.json"));
  EXPECT_EQ(activation["payload_sha256"],
            metadata["sha256"]["libroblox"]);

  // A build whose second test run did not pass is approved all the same, and
  // its receipt cannot claim a pass it lacks.
  const PayloadStoreResult partly = store.PromoteProbation(
      staged.payload_id, profile, candidate_compatibility,
      {canary_logs[0], std::filesystem::path()});
  ASSERT_TRUE(partly) << partly.error;
  ASSERT_TRUE(store.VerifyCurrent()) << store.VerifyCurrent().error;
  const std::filesystem::path receipt_path =
      temporary.root() / "store" / partly.approval_receipt;
  nlohmann::json receipt = nlohmann::json::parse(ReadFile(receipt_path));
  EXPECT_EQ(receipt["successful_runs"], 1);
  receipt["successful_runs"] = 2;
  ASSERT_EQ(chmod(receipt_path.c_str(), 0644), 0);
  Write(receipt_path, receipt.dump(2) + "\n");
  ASSERT_EQ(chmod(receipt_path.c_str(), 0444), 0);
  EXPECT_FALSE(store.VerifyCurrent());
}

// Needs real Roblox payloads. MOCKTAIL_TEST_UPDATE_DATA_ROOT is an updater data
// root whose derived 3092 profile has no FMOD output-device bridge.
TEST(HostAbiDeriverRealPayloadTest, FallbackLibrarySuppliesMissingFmodBridge) {
  const char* data_root = std::getenv("MOCKTAIL_TEST_UPDATE_DATA_ROOT");
  if (data_root == nullptr) {
    GTEST_SKIP() << "real Roblox payloads were not explicitly provided";
  }
  const std::filesystem::path root = data_root;
  const std::string reference_id =
      "3092-5f0704edd9064f566ee3d6df2bd2fabbcc709f03";
  // Derived profiles are named <payload id>-<runtime hash>.json.
  std::string installed_profile;
  std::error_code scan_error;
  for (const auto& entry : std::filesystem::directory_iterator(
           root / "host_abi_profiles", scan_error)) {
    const std::string name = entry.path().filename().string();
    if (name.rfind(reference_id + "-", 0) == 0 &&
        std::filesystem::exists(root / "compatibility_profiles" / name)) {
      installed_profile = name;
      break;
    }
  }
  if (installed_profile.empty()) {
    GTEST_SKIP() << "no derived " << reference_id << " profile in " << root;
  }
  char pattern[] = "/tmp/mocktail_fmod_fallback_XXXXXX";
  const char* created = mkdtemp(pattern);
  ASSERT_NE(created, nullptr);
  const std::filesystem::path output = created;

  const auto derive = [&](const std::filesystem::path& directory,
                          const std::filesystem::path& fallback) {
    HostAbiDerivationOptions options;
    options.reference_library =
        root / "payloads" / reference_id / "libroblox.so";
    options.reference_profile = root / "host_abi_profiles" / installed_profile;
    options.reference_compatibility_manifests = {
        root / "compatibility_profiles" / installed_profile,
        std::filesystem::path(MOCKTAIL_TEST_SOURCE_DIR) /
            "config/roblox_compatibility.json"};
    options.runtime_fallback_library = fallback;
    options.candidate_payload_directory =
        root / "payloads/3222-a67a91ef96c700c0730acd36a250c2f93cfafbc1";
    options.output_directory = directory;
    const HostAbiDerivationResult derived = DeriveHostAbiProfile(options);
    EXPECT_TRUE(derived) << derived.error;
    std::ifstream input(derived.compatibility_manifest);
    const nlohmann::json manifest =
        nlohmann::json::parse(input, nullptr, false);
    return manifest.is_object() ? manifest["profiles"][0] : nlohmann::json();
  };

  const nlohmann::json without = derive(output / "without", {});
  EXPECT_FALSE(without.contains("fmod_output_device_bridge"));

  const nlohmann::json with = derive(
      output / "with",
      root / "payloads/2998-ade08266c67aee88ec9c1d00902150e1684dad3a/"
             "libroblox.so");
  ASSERT_TRUE(with.contains("fmod_output_device_bridge"));
  EXPECT_TRUE(
      with["fmod_output_device_bridge"].contains("input_count_method_rva"));
  EXPECT_EQ(with["fmod_output_device_bridge"]["vtable_layout_version"], 2);

  std::error_code filesystem_error;
  std::filesystem::remove_all(output, filesystem_error);
}

// 2.749 moved the device list fields (0x58 to 0x78, 0xa4 to 0x118); the bridge
// only calls the methods through the vtable.
TEST(HostAbiDeriverRealPayloadTest, Roblox2749KeepsTheFmodBridge) {
  const char* data_root = std::getenv("MOCKTAIL_TEST_UPDATE_DATA_ROOT");
  if (data_root == nullptr) {
    GTEST_SKIP() << "real Roblox payloads were not explicitly provided";
  }
  const std::filesystem::path root = data_root;
  const std::filesystem::path source = MOCKTAIL_TEST_SOURCE_DIR;
  TemporaryDirectory temporary;
  HostAbiDerivationOptions options;
  options.reference_library =
      root / "payloads/22294-00ce2627eafafafe6257fdf5a544879fa2da7424/libroblox.so";
  options.reference_profile = ShippedReferenceSidecar(
      temporary.root(), "22294-00ce2627eafafafe6257fdf5a544879fa2da7424");
  options.reference_compatibility_manifests = {
      source / "config/roblox_compatibility.json"};
  options.candidate_payload_directory =
      root / "payloads/23328-4b14fd9636e1f009a892a8040c1364394e7ac7e4";
  options.output_directory = temporary.root() / "derived";
  const HostAbiDerivationResult derived = DeriveHostAbiProfile(options);
  ASSERT_TRUE(derived) << derived.error;
  const auto bridge = nlohmann::json::parse(ReadFile(
      derived.compatibility_manifest))["profiles"][0]["fmod_output_device_bridge"];
  EXPECT_EQ(bridge["input_count_method_rva"], "0x2ba6692");
  EXPECT_EQ(bridge["input_info_method_rva"], "0x2ba66a2");
  EXPECT_EQ(bridge["input_current_method_rva"], "0x2ba6b8c");
  EXPECT_EQ(bridge["input_select_method_rva"], "0x2ba58a6");
}

// The updater re-derives an approved build from the shipped reference, never
// from itself; a derivation against itself must say why it stopped.
TEST(HostAbiDeriverRealPayloadTest, NamesWhyItCannotDeriveABuildFromItself) {
  const char* data_root = std::getenv("MOCKTAIL_TEST_UPDATE_DATA_ROOT");
  if (data_root == nullptr) {
    GTEST_SKIP() << "real Roblox payloads were not explicitly provided";
  }
  const std::filesystem::path root = data_root;
  const std::string id = "23328-4b14fd9636e1f009a892a8040c1364394e7ac7e4";
  std::string sidecar;
  std::error_code scan_error;
  for (const auto& entry : std::filesystem::directory_iterator(
           root / "host_abi_profiles", scan_error)) {
    const std::string name = entry.path().filename().string();
    if (name.rfind(id + "-", 0) == 0 &&
        std::filesystem::exists(root / "compatibility_profiles" / name)) {
      sidecar = name;
    }
  }
  ASSERT_FALSE(sidecar.empty());
  TemporaryDirectory temporary;
  HostAbiDerivationOptions options;
  options.reference_library = root / "payloads" / id / "libroblox.so";
  options.reference_profile = root / "host_abi_profiles" / sidecar;
  options.reference_compatibility_manifests = {
      root / "compatibility_profiles" / sidecar,
      std::filesystem::path(MOCKTAIL_TEST_SOURCE_DIR) /
          "config/roblox_compatibility.json"};
  options.runtime_fallback_library =
      root / "payloads/22294-00ce2627eafafafe6257fdf5a544879fa2da7424/libroblox.so";
  options.candidate_payload_directory = root / "payloads" / id;
  options.output_directory = temporary.root() / "derived";
  const HostAbiDerivationResult derived = DeriveHostAbiProfile(options);
  EXPECT_FALSE(derived);
  EXPECT_EQ(derived.error, "reference and candidate are the same Roblox build");
}

// Without its FMOD bridge a build plays sound only through the fallback path
// and loses the output device menu, so it must not pass. The data root must
// hold 2.748.1527 and 2.749.1425.
TEST(HostAbiDeriverRealPayloadTest, FailsInsteadOfDroppingTheFmodBridge) {
  const char* data_root = std::getenv("MOCKTAIL_TEST_UPDATE_DATA_ROOT");
  if (data_root == nullptr) {
    GTEST_SKIP() << "real Roblox payloads were not explicitly provided";
  }
  const std::filesystem::path root = data_root;
  const std::filesystem::path source = MOCKTAIL_TEST_SOURCE_DIR;
  TemporaryDirectory temporary;
  auto manifest =
      nlohmann::json::parse(ReadFile(source / "config/roblox_compatibility.json"));
  for (auto& profile : manifest["profiles"]) {
    if (profile["elf_build_id"] == "00ce2627eafafafe6257fdf5a544879fa2da7424") {
      profile["fmod_output_device_bridge"]["input_select_method_rva"] = "0x1000";
    }
  }
  const auto manifest_path = temporary.root() / "compatibility.json";
  Write(manifest_path, manifest.dump());

  HostAbiDerivationOptions options;
  options.reference_library =
      root / "payloads/22294-00ce2627eafafafe6257fdf5a544879fa2da7424/libroblox.so";
  options.reference_profile = ShippedReferenceSidecar(
      temporary.root(), "22294-00ce2627eafafafe6257fdf5a544879fa2da7424");
  options.reference_compatibility_manifests = {manifest_path};
  options.candidate_payload_directory =
      root / "payloads/23328-4b14fd9636e1f009a892a8040c1364394e7ac7e4";
  options.output_directory = temporary.root() / "derived";
  const HostAbiDerivationResult derived = DeriveHostAbiProfile(options);

  EXPECT_FALSE(derived);
  EXPECT_NE(derived.error.find("FMOD output-device bridge"), std::string::npos)
      << derived.error;
}

// Every 2.749 payload staged before Nightcap kept the voice chat library.
TEST(NativeLibraryRealPayloadTest, RestagesA2749PayloadWithoutItsVoiceLibrary) {
  const char* data_root = std::getenv("MOCKTAIL_TEST_UPDATE_DATA_ROOT");
  if (data_root == nullptr) {
    GTEST_SKIP() << "real Roblox payloads were not explicitly provided";
  }
  const std::string id = "23328-4b14fd9636e1f009a892a8040c1364394e7ac7e4";
  TemporaryDirectory temporary;
  UpdatePaths paths;
  paths.data_root = temporary.root() / "data";
  paths.compatibility_manifest = temporary.root() / "compatibility.json";
  paths.signing_trust_manifest = std::filesystem::path(MOCKTAIL_TEST_SOURCE_DIR) /
                                 "config/roblox_signing_certificates.json";
  Write(paths.compatibility_manifest,
        nlohmann::json{{"schema_version", 1},
                       {"profiles", nlohmann::json::array()}}
            .dump());
  const auto apks = std::filesystem::path(data_root) / "payloads" / id /
                    "sober_apk";
  const PreparedPayload prepared = PreparePayloadFromArchives(
      {apks / "base.apk", apks / compat::kGuestSplitApkFile},
      {"2.749.1425", 23328, std::nullopt}, paths.signing_trust_manifest,
      temporary.root() / "old", "test");
  ASSERT_TRUE(prepared) << prepared.error;
  std::filesystem::remove(prepared.directory / "librobloxwebrtc.so");
  auto metadata = nlohmann::json::parse(
      ReadFile(prepared.directory / "roblox_payload.json"));
  metadata["sha256"].erase("librobloxwebrtc");
  Write(prepared.directory / "roblox_payload.json", metadata.dump());
  PayloadStore store(paths.data_root, paths.compatibility_manifest);
  const PayloadStoreResult staged = store.Stage(prepared.directory);
  ASSERT_TRUE(staged) << staged.error;
  const auto old = staged.payload_directory;
  ASSERT_FALSE(std::filesystem::exists(old / "librobloxwebrtc.so"));

  const PayloadStoreResult restaged = AddMissingVoiceLibrary(
      paths, staged, {"2.749.1425", 23328, std::nullopt},
      temporary.root() / "workspace");

  ASSERT_TRUE(restaged) << restaged.error;
  EXPECT_EQ(restaged.payload_directory, old);
  const PayloadIntegrityResult verified = VerifyPreparedPayload(old);
  ASSERT_TRUE(verified) << verified.error;
  EXPECT_EQ(verified.metadata.webrtc_library_sha256,
            "e8b82e8eaa96cc080c57a1e6a445c57f80b924ff0d07bf63ff6ac18e3018a875");
}

TEST(NativeLibraryRealPayloadTest, Roblox2749AddsNoLibraryNightcapCannotLoad) {
  const char* data_root = std::getenv("MOCKTAIL_TEST_UPDATE_DATA_ROOT");
  if (data_root == nullptr) {
    GTEST_SKIP() << "real Roblox payloads were not explicitly provided";
  }
  const std::filesystem::path payloads =
      std::filesystem::path(data_root) / "payloads";
  std::string error;
  EXPECT_EQ(
      NewNativeLibraries(
          payloads / "22294-00ce2627eafafafe6257fdf5a544879fa2da7424",
          payloads / "23328-4b14fd9636e1f009a892a8040c1364394e7ac7e4", &error),
      std::vector<std::string>{})
      << error;
}

}  // namespace
}  // namespace mocktail::update
