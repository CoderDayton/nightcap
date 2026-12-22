#include "update/roblox_update_offer.h"

#include <gtest/gtest.h>
#include <stdlib.h>

#include <filesystem>
#include <nlohmann/json.hpp>
#include <string>

#include "compat/guest_abi.h"
#include "update/state_file.h"

namespace mocktail::update {
namespace {

class RobloxUpdateOfferTest : public ::testing::Test {
 protected:
  void SetUp() override {
    char pattern[] = "/tmp/roblox-update-offer-XXXXXX";
    ASSERT_NE(mkdtemp(pattern), nullptr);
    root = pattern;
    catalog = root / "catalog.json";
    WriteCatalog(300, "2.300.0");
  }
  void TearDown() override { std::filesystem::remove_all(root); }

  void WriteCatalog(std::uint64_t code, const std::string& name) {
    const nlohmann::json profile = {
        {"status", "supported"},
        {"default_allowed", true},
        {"allow_legacy_binary_patches", false},
        {"abi", std::string(compat::kGuestAbi)},
        {"version_name", name},
        {"version_code", code},
        {"elf_build_id", std::string(40, 'a')},
        {"archives",
         {{{"filename", "base.apk"}, {"size", 100}},
          {{"filename", "split.apk"}, {"size", 23}}}}};
    ASSERT_TRUE(WriteStateFile(
        catalog, {{"schema_version", 1}, {"profiles", {profile}}}));
  }
  void Install(std::uint64_t code, const std::string& name) {
    ASSERT_TRUE(WriteStateFile(root / "current.json",
                               {{"version_name", name}, {"version_code", code}}));
  }
  void State(const nlohmann::json& state) {
    ASSERT_TRUE(WriteStateFile(root / "update.json", state));
  }
  static nlohmann::json Version(std::uint64_t code, const std::string& name) {
    return {{"version_name", name}, {"version_code", code}};
  }

  std::filesystem::path root;
  std::filesystem::path catalog;
  const std::string runtime = std::string(40, 'b');
};

TEST_F(RobloxUpdateOfferTest, WithNothingInstalledGivesThePinnedDownloadSize) {
  const RobloxUpdateOffer offer = ReadRobloxUpdateOffer(root, catalog, runtime);
  EXPECT_TRUE(offer.installed_name.empty());
  EXPECT_EQ(offer.download_bytes, 123U);
  EXPECT_TRUE(offer.newer_name.empty());
}

TEST_F(RobloxUpdateOfferTest, SkipsAnEntryWhoseAbiIsNotText) {
  nlohmann::json document = ReadStateFile(catalog);
  nlohmann::json odd = document["profiles"][0];
  odd["status"] = "testing";
  odd["abi"] = 64;
  odd["archives"] = {{{"filename", "base.apk"}, {"size", 9}}};
  document["profiles"].insert(document["profiles"].begin(), odd);
  ASSERT_TRUE(WriteStateFile(catalog, document));
  EXPECT_EQ(ReadRobloxUpdateOffer(root, catalog, runtime).download_bytes, 123U);
}

TEST_F(RobloxUpdateOfferTest, OffersTheNewestKnownBuild) {
  Install(200, "2.200.0");
  State({{"latest_seen", Version(310, "2.310.0")},
         {"latest_downloaded", Version(305, "2.305.0")}});
  const RobloxUpdateOffer offer = ReadRobloxUpdateOffer(root, catalog, runtime);
  EXPECT_EQ(offer.installed_name, "2.200.0");
  EXPECT_EQ(offer.newer_name, "2.310.0");
  EXPECT_EQ(offer.newer_code, 310U);
  EXPECT_EQ(offer.download_bytes, 0U);
}

TEST_F(RobloxUpdateOfferTest, OffersANewerPinWithoutUpdateState) {
  Install(200, "2.200.0");
  const RobloxUpdateOffer offer = ReadRobloxUpdateOffer(root, catalog, runtime);
  EXPECT_EQ(offer.newer_name, "2.300.0");
}

TEST_F(RobloxUpdateOfferTest, OffersNothingWhenCurrent) {
  Install(310, "2.310.0");
  State({{"latest_seen", Version(310, "2.310.0")}});
  EXPECT_TRUE(ReadRobloxUpdateOffer(root, catalog, runtime).newer_name.empty());
}

TEST_F(RobloxUpdateOfferTest, HidesABuildThatFailedWithThisNightcapOnly) {
  Install(200, "2.200.0");
  nlohmann::json rejected = Version(310, "2.310.0");
  rejected["runtime_build_id"] = runtime;
  State({{"latest_seen", Version(310, "2.310.0")}, {"latest_rejected", rejected}});
  EXPECT_TRUE(ReadRobloxUpdateOffer(root, catalog, runtime).newer_name.empty());
  EXPECT_EQ(ReadRobloxUpdateOffer(root, catalog, std::string(40, 'c')).newer_name,
            "2.310.0");
}

TEST_F(RobloxUpdateOfferTest, OffersABuildJustCheckedUnlessItFailedHere) {
  Install(300, "2.300.0");
  EXPECT_EQ(
      ReadRobloxUpdateOffer(root, catalog, runtime, "2.320.0", 320).newer_name,
      "2.320.0");
  nlohmann::json rejected = Version(320, "2.320.0");
  rejected["runtime_build_id"] = runtime;
  State({{"latest_rejected", rejected}});
  EXPECT_TRUE(ReadRobloxUpdateOffer(root, catalog, runtime, "2.320.0", 320)
                  .newer_name.empty());
}

TEST_F(RobloxUpdateOfferTest, FindsTheInstalledCatalogBeforeTheSourceTree) {
  unsetenv("MOCKTAIL_UPDATE_COMPATIBILITY_PATH");
  unsetenv("MOCKTAIL_COMPATIBILITY_MANIFEST");
  const std::filesystem::path fallback = root / "source/roblox_compatibility.json";
  const std::filesystem::path installed =
      root / "prefix/share/mocktail/metadata/roblox_compatibility.json";
  EXPECT_EQ(RobloxCatalogPath(root / "prefix/bin/mocktail", fallback), fallback);
  std::filesystem::create_directories(installed.parent_path());
  ASSERT_TRUE(WriteStateFile(installed, nlohmann::json::object()));
  EXPECT_EQ(RobloxCatalogPath(root / "prefix/bin/mocktail", fallback), installed);
  EXPECT_EQ(RobloxCatalogPath(root / "prefix/lib/mocktail/mocktail", fallback),
            installed);
  setenv("MOCKTAIL_UPDATE_COMPATIBILITY_PATH", catalog.c_str(), 1);
  EXPECT_EQ(RobloxCatalogPath(root / "prefix/bin/mocktail", fallback), catalog);
  unsetenv("MOCKTAIL_UPDATE_COMPATIBILITY_PATH");
}

}  // namespace
}  // namespace mocktail::update
