#ifndef MOCKTAIL_RUNTIME_SERVER_INFO_H_
#define MOCKTAIL_RUNTIME_SERVER_INFO_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <mutex>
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

std::string ParseIpInfoPlace(const nlohmann::json& document);

// The server's acknowledgments are its most common small packet; their size
// differs between Roblox's transports, so it is learned.
class AckPingEstimator {
 public:
  void OnSend(std::int64_t now_us);
  void OnReceive(std::int64_t now_us, std::size_t bytes);
  std::optional<int> EstimateMs(std::int64_t now_us) const;
  std::optional<std::size_t> AckBytes() const;
  void Reset();

 private:
  static constexpr int kBinMs = 2;
  static constexpr int kBins = 500;
  static constexpr int kWindowSeconds = 3;
  static constexpr std::size_t kSendHistory = 512;
  static constexpr int kMinimumPeak = 12;
  static constexpr std::size_t kLargestAck = 128;
  static constexpr std::uint32_t kMinimumAckCount = 8;
  static constexpr std::uint32_t kSizesBeforeHalving = 1024;

  struct Second {
    std::int64_t index = -1;
    std::array<std::uint16_t, kBins> bins{};
  };

  mutable std::mutex mutex_;
  std::array<std::int64_t, kSendHistory> sends_{};
  std::size_t send_count_ = 0;
  std::size_t send_next_ = 0;
  std::array<Second, kWindowSeconds> seconds_{};
  std::array<std::uint32_t, kLargestAck + 1> sizes_{};
  std::uint32_t sized_ = 0;
};

// Steadies a noisy estimate: the median of about the last 2 s of readings,
// held through a gap of up to 5 s.
class SteadyPing {
 public:
  static constexpr std::size_t kWindow = 8;
  static constexpr std::int64_t kStepUs = 250000;
  static constexpr std::int64_t kHoldUs = 5000000;

  std::optional<int> Feed(std::int64_t now_us, std::optional<int> ms);
  void Reset();

 private:
  struct Reading {
    std::int64_t at_us = 0;
    int ms = 0;
  };

  std::array<Reading, kWindow> readings_{};
  std::size_t count_ = 0;
  std::size_t next_ = 0;
  std::int64_t last_at_us_ = 0;
};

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
