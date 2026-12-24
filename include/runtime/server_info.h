#ifndef MOCKTAIL_RUNTIME_SERVER_INFO_H_
#define MOCKTAIL_RUNTIME_SERVER_INFO_H_

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

#include <nlohmann/json_fwd.hpp>

#include "runtime/runtime_config.h"

namespace mocktail::runtime {

struct GameServerEndpoint {
  std::string address;
  std::uint16_t port = 0;
};

std::optional<GameServerEndpoint> ParseGameServerLog(std::string_view message);
// The DatacenterId on Roblox's "Transport selection" line, logged just
// before its join line.
std::optional<std::uint32_t> ParseDatacenterIdLog(std::string_view message);

std::string ParseIpInfoPlace(const nlohmann::json& document);

// "Ashburn, US" as "Ashburn" and the emoji that draws as the US flag. A place
// that does not end in a two-letter code keeps its text and has no flag.
struct FlaggedPlace {
  std::string name;
  std::string flag;
};
FlaggedPlace SplitCountryFlag(std::string_view place);

bool StatsHaveSomethingToShow(bool fps_on, bool ping_on, std::optional<int> ping_ms);
enum class PingRating { kGood, kFair, kPoor };
PingRating RatePing(int ping_ms);

struct OverlayPoint {
  int x = 0;
  int y = 0;
  bool operator==(const OverlayPoint& other) const {
    return x == other.x && y == other.y;
  }
};

OverlayPoint PlaceOverlay(OverlayPosition position, int view_width,
                          int view_height, int width, int height,
                          int top_margin, int margin);

struct OverlaySize {
  int width = 0;
  int height = 0;
};

struct OverlayRect {
  int x = 0;
  int y = 0;
  int width = 0;
  int height = 0;
  bool operator==(const OverlayRect& other) const {
    return x == other.x && y == other.y && width == other.width &&
           height == other.height;
  }
};

struct OverlayLayout {
  OverlayRect popup;
  OverlayRect hud;
  OverlayRect bounds;
};

OverlayLayout LayOutOverlay(OverlayPosition hud_position, int view_width,
                            int view_height, OverlaySize popup,
                            OverlaySize hud, float scale,
                            float popup_presence = 1.0F, int popup_top = 12);

// Moves a bubble's opacity toward 1 when it should show and toward 0 when it
// should not, covering the full range in fade_us.
float StepFade(float opacity, bool shown, std::int64_t elapsed_us,
               std::int64_t fade_us);

class OverlayConfigReloader final {
 public:
  struct Stamp {
    std::int64_t seconds = 0;
    std::int64_t nanoseconds = 0;
    std::int64_t size = -1;
    std::uint64_t inode = 0;
    bool operator==(const Stamp& other) const {
      return seconds == other.seconds && nanoseconds == other.nanoseconds &&
             size == other.size && inode == other.inode;
    }
  };

  // The file as it was when the launch settings were read from it.
  struct Baseline {
    Stamp written;
    OverlayConfig seen;
  };
  static Baseline Snapshot(const std::filesystem::path& file);
  // One stat(), without reading the file.
  static Stamp StampOf(const std::filesystem::path& file);

  OverlayConfigReloader(std::filesystem::path file,
                        const OverlayConfig& launched);
  OverlayConfigReloader(std::filesystem::path file, const Baseline& baseline);

  std::optional<OverlayConfig> Reload(const OverlayConfig& current,
                                      std::string* error);

 private:
  static std::optional<OverlayConfig> Read(const std::filesystem::path& file,
                                           std::string* error);

  std::filesystem::path file_;
  Stamp written_;
  OverlayConfig seen_;
};

}

#endif
