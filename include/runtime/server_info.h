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

// Ping from the QUIC spin bit (RFC 9000 17.4) in the game's own packets: the
// client's spin flips once per round trip. Connections that turn it off send
// a random or fixed bit, which fails the agreement check and gives nothing.
class SpinPingEstimator {
 public:
  void OnPacket(bool outgoing, int first_byte, std::int64_t now_us);
  std::optional<int> EstimateMs(std::int64_t now_us) const;
  // How often our spin was the inverse of the server's last, of the recent
  // short-header packets sent; -1 before any.
  int AgreementPercent() const;
  void Reset();

 private:
  static constexpr std::size_t kAgreementWindow = 64;
  static constexpr std::size_t kMinimumAgreementPackets = 32;
  static constexpr int kMinimumAgreementPercent = 90;
  static constexpr std::size_t kSamples = 7;
  static constexpr std::int64_t kShortestUs = 1000;
  static constexpr std::int64_t kLongestUs = 2000000;
  static constexpr std::int64_t kStaleUs = 3000000;

  int AgreementPercentLocked() const;

  mutable std::mutex mutex_;
  int server_spin_ = -1;
  int client_spin_ = -1;
  std::int64_t edge_us_ = 0;
  std::array<bool, kAgreementWindow> agreed_{};
  std::size_t agreed_count_ = 0;
  std::size_t agreed_next_ = 0;
  std::array<std::int64_t, kSamples> samples_{};
  std::size_t sample_count_ = 0;
  std::size_t sample_next_ = 0;
  std::int64_t sampled_at_us_ = 0;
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
