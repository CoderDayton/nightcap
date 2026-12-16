#include "runtime/place_cache.h"

#include <gtest/gtest.h>
#include <unistd.h>

#include <filesystem>
#include <fstream>
#include <limits>
#include <string>

namespace nightcap::places {
namespace {

const std::string kPng = std::string("\x89PNG\r\n\x1a\n", 8) + "rest-of-image";

class PlaceCacheTest : public ::testing::Test {
 protected:
  void SetUp() override {
    dir_ = std::filesystem::temp_directory_path() /
           ("nightcap-place-cache-" + std::to_string(getpid()));
    std::filesystem::remove_all(dir_);
  }
  void TearDown() override { std::filesystem::remove_all(dir_); }
  std::filesystem::path dir_;
};

TEST_F(PlaceCacheTest, NothingIsCachedAtFirst) {
  EXPECT_FALSE(ReadCachedPlace(dir_, 1818).has_value());
  EXPECT_TRUE(NeedsRefresh(std::nullopt, 1000));
}

TEST_F(PlaceCacheTest, KeepsTheNameAndIcon) {
  std::string error;
  ASSERT_TRUE(StoreCachedPlace(dir_, 1818, "Crossroads", kPng, 1000, &error)) << error;
  const std::optional<CachedPlace> place = ReadCachedPlace(dir_, 1818);
  ASSERT_TRUE(place.has_value());
  EXPECT_EQ(place->name, "Crossroads");
  EXPECT_EQ(place->fetched_at, 1000);
  ASSERT_FALSE(place->icon.empty());
  std::ifstream icon(place->icon, std::ios::binary);
  EXPECT_EQ(std::string(std::istreambuf_iterator<char>(icon), {}), kPng);
}

TEST_F(PlaceCacheTest, RefusesAnIconThatIsNotAPng) {
  std::string error;
  ASSERT_TRUE(StoreCachedPlace(dir_, 1818, "Crossroads", "<html>", 1000, &error));
  const std::optional<CachedPlace> place = ReadCachedPlace(dir_, 1818);
  ASSERT_TRUE(place.has_value());
  EXPECT_TRUE(place->icon.empty());
}

TEST_F(PlaceCacheTest, RetriesAFailedLookupSoonerThanAGoodOne) {
  std::string error;
  ASSERT_TRUE(StoreCachedPlace(dir_, 1, "", "", 1000, &error));
  ASSERT_TRUE(StoreCachedPlace(dir_, 2, "Crossroads", kPng, 1000, &error));
  const auto failed = ReadCachedPlace(dir_, 1);
  const auto good = ReadCachedPlace(dir_, 2);
  EXPECT_FALSE(NeedsRefresh(failed, 1000 + kFailedLookupAge - 1));
  EXPECT_TRUE(NeedsRefresh(failed, 1000 + kFailedLookupAge));
  EXPECT_FALSE(NeedsRefresh(good, 1000 + kFailedLookupAge));
  EXPECT_TRUE(NeedsRefresh(good, 1000 + kPlaceInfoAge));
}

TEST_F(PlaceCacheTest, RefreshesAnEntryStampedInTheFutureOrLongAgo) {
  CachedPlace place;
  place.name = "Crossroads";
  place.fetched_at = 5000;
  EXPECT_TRUE(NeedsRefresh(place, 1000));
  place.fetched_at = std::numeric_limits<std::int64_t>::min();
  EXPECT_TRUE(NeedsRefresh(place, 1000));
}

TEST_F(PlaceCacheTest, AFailedRefreshKeepsTheNameAndRetriesSoon) {
  std::string error;
  ASSERT_TRUE(StoreCachedPlace(dir_, 1818, "Crossroads", kPng, 1000, &error));
  const std::int64_t later = 1000 + kPlaceInfoAge;
  ASSERT_TRUE(StoreCachedPlace(dir_, 1818, "", "", later, &error));
  const auto place = ReadCachedPlace(dir_, 1818);
  ASSERT_TRUE(place.has_value());
  EXPECT_EQ(place->name, "Crossroads");
  EXPECT_FALSE(place->icon.empty());
  EXPECT_FALSE(NeedsRefresh(place, later + kFailedLookupAge - 1));
  EXPECT_TRUE(NeedsRefresh(place, later + kFailedLookupAge));
}

TEST_F(PlaceCacheTest, AMissingIconIsRetriedSoon) {
  std::string error;
  ASSERT_TRUE(StoreCachedPlace(dir_, 1818, "Crossroads", "", 1000, &error));
  const auto place = ReadCachedPlace(dir_, 1818);
  EXPECT_FALSE(NeedsRefresh(place, 1000 + kFailedLookupAge - 1));
  EXPECT_TRUE(NeedsRefresh(place, 1000 + kFailedLookupAge));
}

TEST_F(PlaceCacheTest, ABrokenEntryCountsAsMissing) {
  std::filesystem::create_directories(dir_);
  std::ofstream(dir_ / "1818.json") << "{not json";
  EXPECT_FALSE(ReadCachedPlace(dir_, 1818).has_value());
  EXPECT_FALSE(ReadCachedPlace(dir_, -5).has_value());
}

}  // namespace
}  // namespace nightcap::places
