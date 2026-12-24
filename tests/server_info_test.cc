#include "runtime/server_info.h"
#include "runtime/server_locations.h"

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include <stdlib.h>

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>

namespace mocktail::runtime {
namespace {

constexpr std::int64_t kMs = 1000;

TEST(ServerInfoTest, ReadsTheGameServerFromRobloxsJoinLine) {
  const std::optional<GameServerEndpoint> endpoint = ParseGameServerLog(
      "2026-10-18T16:56:32.279Z,19.279047,8aad96c0,7 [FLog::Network] UDMUX "
      "Address = 128.116.2.33, Port = 53358 | RCC Server Address = "
      "10.37.6.90, Port = 53358");
  ASSERT_TRUE(endpoint.has_value());
  EXPECT_EQ(endpoint->address, "128.116.2.33");
  EXPECT_EQ(endpoint->port, 53358);
}

TEST(ServerInfoTest, IgnoresOtherLinesAndMalformedAddresses) {
  EXPECT_FALSE(ParseGameServerLog("[FLog::Network] serverId: 1.2.3.4|5"));
  EXPECT_FALSE(ParseGameServerLog("UDMUX Address = 999.1.1.1, Port = 5"));
  EXPECT_FALSE(ParseGameServerLog("UDMUX Address = 1.2.3.4, Port = 0"));
  EXPECT_FALSE(ParseGameServerLog("UDMUX Address = 1.2.3.4, Port = 70000"));
  EXPECT_FALSE(ParseGameServerLog("UDMUX Address = 1.2.3.4"));
}

TEST(ServerInfoTest, ReadsTheDatacenterFromRobloxsTransportLine) {
  EXPECT_EQ(ParseDatacenterIdLog(
                "2026-12-17T22:49:45.215Z,15.215641,253426c0,6,Info [DFLog::NetworkClient] "
                "Transport selection: useRbxTransportEnabled=true, selectedTransport="
                "RbxTransport, rccPort=62941, DatacenterId=26620"),
            26620u);
  EXPECT_FALSE(ParseDatacenterIdLog("Transport selection: rccPort=62941"));
  EXPECT_FALSE(ParseDatacenterIdLog("DatacenterId="));
  EXPECT_FALSE(ParseDatacenterIdLog("DatacenterId=0"));
  EXPECT_FALSE(ParseDatacenterIdLog("DatacenterId=99999999999"));
}

TEST(ServerInfoTest, NamesThePlaceByCityAndCountry) {
  const auto place = [](const char* text) {
    return ParseIpInfoPlace(nlohmann::json::parse(text, nullptr, false));
  };
  EXPECT_EQ(place(R"({"ip":"128.116.2.33","city":"Ashburn",)"
                  R"("region":"Virginia","country":"US"})"),
            "Ashburn, US");
  EXPECT_EQ(place(R"({"region":"Virginia","country":"US"})"),
            "Virginia, US");
  EXPECT_EQ(place(R"({"country":"DE"})"), "DE");
  EXPECT_EQ(place(R"({"ip":"10.0.0.1","bogon":true})"), "");
  EXPECT_EQ(place(R"({"city":7,"country":"US"})"), "US");
  EXPECT_EQ(place("not json"), "");
  EXPECT_EQ(place("[1,2]"), "");
  EXPECT_EQ(place(R"({"city":"San Mateo","region":"California","country":"US",)"
                  R"("org":"AS22697 Roblox"})"),
            "")
      << "Roblox's head office stands in for blocks ipinfo cannot place";
  EXPECT_EQ(place(R"({"city":"San Mateo","country":"US","org":"AS7922 Comcast"})"),
            "San Mateo, US");
}

TEST(ServerInfoTest, SplitsTheCountryCodeIntoItsFlag) {
  const FlaggedPlace ashburn = SplitCountryFlag("Ashburn, US");
  EXPECT_EQ(ashburn.name, "Ashburn");
  EXPECT_EQ(ashburn.flag, u8"\U0001F1FA\U0001F1F8");
  const FlaggedPlace edges = SplitCountryFlag("Washington, D.C., AZ");
  EXPECT_EQ(edges.name, "Washington, D.C.");
  EXPECT_EQ(edges.flag, u8"\U0001F1E6\U0001F1FF");
  const FlaggedPlace country_only = SplitCountryFlag("DE");
  EXPECT_EQ(country_only.name, "");
  EXPECT_EQ(country_only.flag, u8"\U0001F1E9\U0001F1EA");
  for (const char* place : {"Somewhere, Nowhere", "Ashburn", "Ashburn, us", ""}) {
    EXPECT_EQ(SplitCountryFlag(place).name, place);
    EXPECT_EQ(SplitCountryFlag(place).flag, "") << place;
  }
}

TEST(ServerLocationsTest, ReadsTheCommunityListInItsPublishedForm) {
  const std::vector<nightcap::servers::ServerRange> ranges =
      nightcap::servers::ParseServerLocationList(R"(
{ "cdir": "128.116.51.0/24", "city": "Sydney", "country": "Australia", "org": "Roblox" }
{ "cdir": "128.116.0.0/17", "city": "Somewhere", "country": "Nowhere" }
{ "cdir": "15.220.120.0/21", "city": "", "region": "Buenos Aires", "country": "Argentina" }
{ "cdir": "0.0.0.0/0", "city": "Everywhere", "country": "United States" }
{ "cdir": "2001:db8::/32", "city": "V6", "country": "Japan" }
{ "cdir": "128.116.9.0/24", "city": "Line\nBreak {}", "country": "Japan" }
{ broken }
)");
  ASSERT_EQ(ranges.size(), 4U);
  using nightcap::servers::FindServerPlace;
  EXPECT_EQ(FindServerPlace(ranges, "128.116.51.33"), "Sydney, AU");
  EXPECT_EQ(FindServerPlace(ranges, "128.116.33.33"), "Somewhere, Nowhere");
  EXPECT_EQ(FindServerPlace(ranges, "15.220.127.1"), "Buenos Aires, AR");
  EXPECT_EQ(FindServerPlace(ranges, "128.116.9.1"), "LineBreak {}, JP");
  EXPECT_EQ(FindServerPlace(ranges, "1.1.1.1"), "");
  EXPECT_EQ(FindServerPlace(ranges, "not an address"), "");

  const auto array = nightcap::servers::ParseServerLocationList(
      R"([{"cidr":"128.116.2.0/24","city":"Atlanta","country":"United States"}])");
  EXPECT_EQ(FindServerPlace(array, "128.116.2.33"), "Atlanta, US");
}

TEST(ServerLocationsTest, DownloadsWeeklyAndKeepsTheLastCopy) {
  char pattern[] = "/tmp/nightcap_server_locations_XXXXXX";
  const std::filesystem::path directory = mkdtemp(pattern);
  const std::filesystem::path cache = directory / "cache" / "server-locations.json";
  std::int64_t now = 1000;
  int fetches = 0;
  std::optional<std::string> answer =
      R"({"cdir":"128.116.2.0/24","city":"Atlanta","country":"United States"})";
  const auto fetch = [&](const std::string& url, const std::atomic<bool>*) {
    ++fetches;
    EXPECT_EQ(url, nightcap::servers::kCommunityServerListUrl);
    return answer;
  };
  const auto clock = [&] { return now; };
  {
    nightcap::servers::ServerLocationList list(nightcap::servers::kCommunityServerList, cache,
                                               fetch, clock);
    EXPECT_EQ(list.Find("128.116.2.33", nullptr), "Atlanta, US");
    EXPECT_EQ(list.Find("128.116.2.34", nullptr), "Atlanta, US");
    EXPECT_EQ(fetches, 1);
  }
  answer.reset();
  now += 6 * 24 * 3600;
  {
    nightcap::servers::ServerLocationList list(nightcap::servers::kCommunityServerList, cache,
                                               fetch, clock);
    EXPECT_EQ(list.Find("128.116.2.33", nullptr), "Atlanta, US") << "read from disk";
    EXPECT_EQ(fetches, 1);
    now += 2 * 24 * 3600;
    EXPECT_EQ(list.Find("128.116.2.33", nullptr), "Atlanta, US")
        << "a failed refresh keeps the last copy";
    EXPECT_EQ(fetches, 2);
    EXPECT_EQ(list.Find("128.116.2.33", nullptr), "Atlanta, US");
    EXPECT_EQ(fetches, 2) << "retried at most hourly";
    answer = R"({"cdir":"128.116.2.0/24","city":"Ashburn","country":"United States"})";
    now += 3600;
    EXPECT_EQ(list.Find("128.116.2.33", nullptr), "Ashburn, US");
    EXPECT_EQ(fetches, 3);
  }
  std::filesystem::remove_all(directory);
}

TEST(ServerLocationsTest, NightcapsListComesFromItsOwnUrlAndRefreshesDaily) {
  std::int64_t now = 1000;
  std::string fetched_url;
  int fetches = 0;
  const auto fetch = [&](const std::string& url, const std::atomic<bool>*) {
    ++fetches;
    fetched_url = url;
    return std::optional<std::string>(
        R"([{"cidr":"128.116.33.0/24","city":"Manila","country":"Philippines"}])");
  };
  nightcap::servers::ServerLocationList list(nightcap::servers::kNightcapServerList, {}, fetch,
                                             [&] { return now; });
  EXPECT_EQ(list.Find("128.116.33.33", nullptr), "Manila, PH");
  EXPECT_EQ(fetched_url, nightcap::servers::kNightcapServerListUrl);
  now += 23 * 3600;
  EXPECT_EQ(list.Find("128.116.33.33", nullptr), "Manila, PH");
  EXPECT_EQ(fetches, 1);
  now += 3600;
  EXPECT_EQ(list.Find("128.116.33.33", nullptr), "Manila, PH");
  EXPECT_EQ(fetches, 2);
}

TEST(ServerLocationsTest, PointsABlockWithoutStunAtOneInTheSameCity) {
  char pattern[] = "/tmp/nightcap_server_locations_XXXXXX";
  const std::filesystem::path directory = mkdtemp(pattern);
  const std::filesystem::path cache = directory / "nightcap-server-locations.json";
  int fetches = 0;
  const auto fetch = [&](const std::string&, const std::atomic<bool>*) {
    ++fetches;
    return std::optional<std::string>(R"([
      {"cidr":"128.116.53.0/24","city":"Ashburn","country":"United States","pop":"iad4"},
      {"cidr":"128.116.56.0/24","city":"Ashburn","country":"United States"},
      {"cidr":"128.116.30.0/24","city":"New York City","country":"United States"}])");
  };
  const auto clock = [] { return std::int64_t{1000}; };
  const std::uint32_t ashburn_pop = 0x80743500u;  // 128.116.53.0
  {
    nightcap::servers::ServerLocationList list(nightcap::servers::kNightcapServerList, cache,
                                               fetch, clock);
    EXPECT_EQ(list.Find("128.116.56.33", nullptr), "Ashburn, US");
    EXPECT_EQ(list.StunBlockFor("128.116.56.33"), ashburn_pop);
    EXPECT_FALSE(list.StunBlockFor("128.116.53.33")) << "its own block has one";
    EXPECT_FALSE(list.StunBlockFor("128.116.30.33")) << "no PoP in that city";
    EXPECT_FALSE(list.StunBlockFor("10.0.0.1"));
  }
  nightcap::servers::ServerLocationList reloaded(nightcap::servers::kNightcapServerList, cache,
                                                 fetch, clock);
  EXPECT_EQ(reloaded.StunBlockFor("128.116.56.33"), ashburn_pop) << "kept in the cache";
  EXPECT_EQ(fetches, 1);
  std::filesystem::remove_all(directory);
}

TEST(ServerInfoTest, TheStatsCardShowsOnlyWithSomethingToShow) {
  EXPECT_FALSE(StatsHaveSomethingToShow(false, false, 40));
  EXPECT_FALSE(StatsHaveSomethingToShow(false, true, std::nullopt))
      << "ping alone, unmeasured: no empty card";
  EXPECT_TRUE(StatsHaveSomethingToShow(false, true, 40));
  EXPECT_TRUE(StatsHaveSomethingToShow(true, false, std::nullopt));
  EXPECT_TRUE(StatsHaveSomethingToShow(true, true, std::nullopt));
}
TEST(ServerInfoTest, RatesPingForTheSignalBars) {
  EXPECT_EQ(RatePing(38), PingRating::kGood);
  EXPECT_EQ(RatePing(79), PingRating::kGood);
  EXPECT_EQ(RatePing(80), PingRating::kFair);
  EXPECT_EQ(RatePing(159), PingRating::kFair);
  EXPECT_EQ(RatePing(160), PingRating::kPoor);
}

TEST(ServerInfoTest, PlacesTheHudAtEachPosition) {
  const auto at = [](OverlayPosition position) {
    return PlaceOverlay(position, 1280, 720, 300, 32, 44, 24);
  };
  EXPECT_EQ(at(OverlayPosition::kTopCenter), (OverlayPoint{490, 44}));
  EXPECT_EQ(at(OverlayPosition::kTopRight), (OverlayPoint{956, 44}));
  EXPECT_EQ(at(OverlayPosition::kBottomLeft), (OverlayPoint{24, 664}));
  EXPECT_EQ(at(OverlayPosition::kBottomCenter), (OverlayPoint{490, 664}));
  EXPECT_EQ(at(OverlayPosition::kBottomRight), (OverlayPoint{956, 664}));
  EXPECT_FALSE(ParseOverlayPosition("top_left").has_value());
}

TEST(ServerInfoTest, KeepsTheHudInsideASmallWindow) {
  EXPECT_EQ(PlaceOverlay(OverlayPosition::kTopRight, 200, 20, 300, 30, 44, 24),
            (OverlayPoint{0, 0}));
}

TEST(ServerInfoTest, CentersThePopupAndATopCenterHudAsOneRow) {
  const OverlayLayout layout = LayOutOverlay(
      OverlayPosition::kTopCenter, 1000, 600, OverlaySize{200, 44},
      OverlaySize{120, 44}, 1.0F);
  EXPECT_EQ(layout.popup, (OverlayRect{336, 12, 200, 44}));
  EXPECT_EQ(layout.hud, (OverlayRect{544, 12, 120, 44}));
  EXPECT_EQ(layout.bounds, (OverlayRect{336, 12, 328, 44}));

  const OverlayLayout hud_only = LayOutOverlay(
      OverlayPosition::kTopCenter, 1000, 600, OverlaySize{},
      OverlaySize{120, 44}, 1.0F);
  EXPECT_EQ(hud_only.hud, (OverlayRect{440, 12, 120, 44}));
}

TEST(ServerInfoTest, SlidesTheHudBackToTheCenterAsThePopupLeaves) {
  const OverlayLayout half = LayOutOverlay(
      OverlayPosition::kTopCenter, 1000, 600, OverlaySize{200, 44},
      OverlaySize{120, 44}, 1.0F, 0.5F);
  EXPECT_EQ(half.hud, (OverlayRect{492, 12, 120, 44}));
  EXPECT_EQ(half.popup, (OverlayRect{284, 12, 200, 44}));

  const OverlayLayout gone = LayOutOverlay(
      OverlayPosition::kTopCenter, 1000, 600, OverlaySize{200, 44},
      OverlaySize{120, 44}, 1.0F, 0.0F);
  EXPECT_EQ(gone.hud, (OverlayRect{440, 12, 120, 44}));
}

class ConfigFile {
 public:
  ConfigFile() {
    char pattern[] = "/tmp/mocktail_server_info_XXXXXX";
    directory_ = mkdtemp(pattern);
    path_ = directory_ / "config.yaml";
  }
  ~ConfigFile() { std::filesystem::remove_all(directory_); }

  void Write(const std::string& overlay) {
    stamp_ += std::chrono::seconds(1);
    WriteInSameSecond(overlay);
  }
  void WriteInSameSecond(const std::string& overlay) {
    std::ofstream(path_, std::ios::binary) << "version: 1\noverlay:\n"
                                           << overlay;
    std::filesystem::last_write_time(path_, stamp_);
  }
  const std::filesystem::path& path() const { return path_; }

 private:
  std::filesystem::path directory_;
  std::filesystem::path path_;
  std::filesystem::file_time_type stamp_ =
      std::filesystem::file_time_type::clock::now();
};

TEST(ServerInfoTest, ReloadAppliesASaveMadeBeforeTheOverlayStarted) {
  ConfigFile file;
  file.Write("  fps: false\n  position: bottom_left\n");
  const OverlayConfigReloader::Baseline baseline =
      OverlayConfigReloader::Snapshot(file.path());
  // What this launch runs with, including a one-off environment override.
  OverlayConfig launched = baseline.seen;
  launched.ping = true;

  // Saved while Roblox was still updating or loading.
  file.Write("  fps: true\n  position: bottom_left\n");

  OverlayConfigReloader reloader(file.path(), baseline);
  std::string error;
  const std::optional<OverlayConfig> changed =
      reloader.Reload(launched, &error);
  ASSERT_TRUE(changed.has_value());
  EXPECT_TRUE(changed->fps);
  EXPECT_TRUE(changed->ping);
}

TEST(ServerInfoTest, ReloadAppliesOnlyTheOverlaySettingsTheFileChanged) {
  ConfigFile file;
  file.Write("  fps: false\n  position: bottom_left\n");
  OverlayConfig launched;
  launched.ping = true;
  OverlayConfigReloader reloader(file.path(), launched);
  std::string error;
  EXPECT_FALSE(reloader.Reload(launched, &error).has_value());

  file.Write("  fps: false\n  position: top_right\n");
  const std::optional<OverlayConfig> moved = reloader.Reload(launched, &error);
  ASSERT_TRUE(moved.has_value());
  EXPECT_EQ(moved->position, OverlayPosition::kTopRight);
  EXPECT_TRUE(moved->ping);
  EXPECT_FALSE(moved->fps);
  EXPECT_FALSE(reloader.Reload(*moved, &error).has_value());
  EXPECT_TRUE(error.empty());

  file.Write("  fps: banana\n  position: top_right\n");
  EXPECT_FALSE(reloader.Reload(*moved, &error).has_value());
  EXPECT_NE(error.find("overlay.fps"), std::string::npos);

  file.Write("  fps: true\n  position: top_right\n");
  const std::optional<OverlayConfig> shown = reloader.Reload(*moved, &error);
  ASSERT_TRUE(shown.has_value());
  EXPECT_TRUE(error.empty());
  EXPECT_TRUE(shown->fps);
  EXPECT_TRUE(shown->ping);
  EXPECT_EQ(shown->position, OverlayPosition::kTopRight);

  file.WriteInSameSecond("  fps: true\n  position: top_center\n");
  const std::optional<OverlayConfig> same_second =
      reloader.Reload(*shown, &error);
  ASSERT_TRUE(same_second.has_value());
  EXPECT_EQ(same_second->position, OverlayPosition::kTopCenter);

  file.Write("  fps: true\n  position: top_center\n  location_offset: 30\n");
  const std::optional<OverlayConfig> lowered =
      reloader.Reload(*same_second, &error);
  ASSERT_TRUE(lowered.has_value());
  EXPECT_EQ(lowered->location_offset, 30);

  file.Write("  fps: true\n  position: top_center\n  location_offset: 30\n"
             "  location_flag: true\n");
  const std::optional<OverlayConfig> flagged =
      reloader.Reload(*lowered, &error);
  ASSERT_TRUE(flagged.has_value());
  EXPECT_TRUE(flagged->location_flag);

  // An overlay key only a newer build knows does not stop reloading.
  file.Write("  fps: false\n  position: top_center\n  location_offset: 30\n"
             "  future_widget: true\n");
  const std::optional<OverlayConfig> newer =
      reloader.Reload(*lowered, &error);
  ASSERT_TRUE(newer.has_value()) << error;
  EXPECT_FALSE(newer->fps);
}

TEST(ServerInfoTest, DropsThePopupWhenTheCombinedImageIsTooLarge) {
  const OverlayLayout layout = LayOutOverlay(
      OverlayPosition::kBottomRight, 7680, 4320, OverlaySize{400, 88},
      OverlaySize{240, 88}, 2.0F);
  EXPECT_EQ(layout.popup, OverlayRect{});
  EXPECT_EQ(layout.hud, (OverlayRect{7392, 4184, 240, 88}));
  EXPECT_EQ(layout.bounds, layout.hud);

  const OverlayLayout uhd = LayOutOverlay(
      OverlayPosition::kBottomRight, 3840, 2160, OverlaySize{400, 88},
      OverlaySize{240, 88}, 2.0F);
  EXPECT_FALSE(uhd.popup == OverlayRect{});
}

TEST(ServerInfoTest, LowersThePopupRowByTheLocationOffset) {
  const OverlayLayout layout = LayOutOverlay(
      OverlayPosition::kTopCenter, 2000, 1200, OverlaySize{400, 88},
      OverlaySize{240, 88}, 2.0F, 1.0F, 40);
  EXPECT_EQ(layout.popup.y, 80);
  EXPECT_EQ(layout.hud.y, 80);

  const OverlayLayout corner = LayOutOverlay(
      OverlayPosition::kTopRight, 2000, 1200, OverlaySize{400, 88},
      OverlaySize{240, 88}, 2.0F, 1.0F, 40);
  EXPECT_EQ(corner.popup.y, 80);
  EXPECT_EQ(corner.hud.y, 128);
}

TEST(ServerInfoTest, PutsATopRightHudBelowTheTopBarButtons) {
  const OverlayLayout layout = LayOutOverlay(
      OverlayPosition::kTopRight, 1000, 600, OverlaySize{200, 44},
      OverlaySize{120, 44}, 1.0F);
  EXPECT_EQ(layout.popup, (OverlayRect{400, 12, 200, 44}));
  EXPECT_EQ(layout.hud, (OverlayRect{856, 64, 120, 44}));
}

TEST(ServerInfoTest, BoundsCoverThePopupAndAHudInACorner) {
  const OverlayLayout layout = LayOutOverlay(
      OverlayPosition::kBottomRight, 1000, 600, OverlaySize{200, 44},
      OverlaySize{120, 44}, 2.0F);
  EXPECT_EQ(layout.popup, (OverlayRect{400, 24, 200, 44}));
  EXPECT_EQ(layout.hud, (OverlayRect{832, 508, 120, 44}));
  EXPECT_EQ(layout.bounds, (OverlayRect{400, 24, 552, 528}));
}

TEST(ServerInfoTest, LaysOutOnlyWhatIsShown) {
  const OverlayLayout hud_only = LayOutOverlay(
      OverlayPosition::kBottomLeft, 1000, 600, OverlaySize{},
      OverlaySize{120, 44}, 1.0F);
  EXPECT_EQ(hud_only.popup, (OverlayRect{}));
  EXPECT_EQ(hud_only.hud, (OverlayRect{24, 532, 120, 44}));
  EXPECT_EQ(hud_only.bounds, hud_only.hud);

  const OverlayLayout popup_only = LayOutOverlay(
      OverlayPosition::kBottomLeft, 1000, 600, OverlaySize{200, 44},
      OverlaySize{}, 1.0F);
  EXPECT_EQ(popup_only.hud, (OverlayRect{}));
  EXPECT_EQ(popup_only.bounds, popup_only.popup);
}

TEST(ServerInfoTest, FadesOverTheFadeTime) {
  EXPECT_FLOAT_EQ(StepFade(0.0F, true, 50000, 200000), 0.25F);
  EXPECT_FLOAT_EQ(StepFade(0.25F, true, 200000, 200000), 1.0F);
  EXPECT_FLOAT_EQ(StepFade(1.0F, false, 100000, 200000), 0.5F);
  EXPECT_FLOAT_EQ(StepFade(0.1F, false, 50000, 200000), 0.0F);
  EXPECT_FLOAT_EQ(StepFade(0.5F, true, -10, 200000), 0.5F);
}

}
}
