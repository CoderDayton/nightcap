#ifndef NIGHTCAP_RUNTIME_SERVER_LOCATIONS_H_
#define NIGHTCAP_RUNTIME_SERVER_LOCATIONS_H_

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace nightcap::servers {

// The community list of Roblox server blocks and where each one is, matched
// locally so no address leaves the machine.
inline constexpr std::string_view kServerLocationListUrl =
    "https://raw.githubusercontent.com/Maneetbal/roblox-server-locations/main/database.json";
inline constexpr std::size_t kMaximumListBytes = 4U << 20;
inline constexpr std::size_t kMaximumRanges = 50000;
inline constexpr std::int64_t kListRefreshSeconds = 7 * 24 * 3600;
inline constexpr std::int64_t kListRetrySeconds = 3600;

struct ServerRange {
  std::uint32_t network = 0;  // Host byte order.
  int prefix = 0;
  std::string place;
};

// Accepts a JSON array of {cdir|cidr, city, country} objects, or the same
// objects one after another. Entries that are not IPv4 blocks are skipped.
std::vector<ServerRange> ParseServerLocationList(std::string_view text);
std::string FindServerPlace(const std::vector<ServerRange>& ranges,
                            std::string_view address);
// "United States" becomes "US"; a name it does not know stays as it is.
std::string CountryCode(std::string_view country);

class ServerLocationList {
 public:
  using Fetch = std::function<std::optional<std::string>(
      const std::string& url, const std::atomic<bool>* cancel)>;
  using Clock = std::function<std::int64_t()>;

  ServerLocationList(std::filesystem::path cache_file, Fetch fetch, Clock clock);

  std::string Find(std::string_view address, const std::atomic<bool>* cancel);

 private:
  void Load();
  void Refresh(std::int64_t now, const std::atomic<bool>* cancel);

  std::filesystem::path cache_file_;
  Fetch fetch_;
  Clock clock_;
  std::mutex mutex_;
  bool loaded_ = false;
  std::int64_t fetched_at_ = 0;
  std::int64_t tried_at_ = 0;
  std::vector<ServerRange> ranges_;
};

}

#endif
