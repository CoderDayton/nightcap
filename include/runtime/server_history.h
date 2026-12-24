// The servers you played on, newest first, in <state>/servers.json (0600). The
// game adds one when it joins a server. Writers take a lock and replace the
// file whole.

#ifndef NIGHTCAP_RUNTIME_SERVER_HISTORY_H_
#define NIGHTCAP_RUNTIME_SERVER_HISTORY_H_

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace nightcap::session {

struct PastServer {
  std::int64_t place_id = 0;
  std::string job_id;
  bool public_server = false;
  std::int64_t last_played = 0;
  std::string place_name;
  std::string icon_url;
  std::string region;
  // The file is 0600 because of these codes.
  std::string join_type;
  std::string access_code;
  std::string link_code;
};

bool operator==(const PastServer& a, const PastServer& b);
inline bool operator!=(const PastServer& a, const PastServer& b) {
  return !(a == b);
}

using ServerList = std::vector<PastServer>;

inline constexpr int kServerHistoryDefault = 20;
inline constexpr int kServerHistoryMax = 100;

std::optional<int> ParseServerHistoryLimit(std::string_view value);

std::filesystem::path ServerHistoryFile(const std::filesystem::path& state_root);
ServerList ReadServerHistory(const std::filesystem::path& file);

// Replaces the entry with the same place and job id, keeping its name, icon and
// region when `server` has none, and its join and codes when `server` is
// neither public nor has a code; the list is cut to `keep`, oldest servers
// that cannot be rejoined first.
void AddServer(ServerList& list, PastServer server, std::size_t keep);

// Leaves a file it cannot read alone and returns false; one that doesn't parse
// is kept beside it as <file>.bad.
bool UpdateServerHistory(const std::filesystem::path& file,
                         const std::function<void(ServerList&)>& change,
                         std::string* error);

std::string RejoinLink(const PastServer& server);
bool CanRejoin(const PastServer& server);

// A web link others can join `server` with, or empty when there is none.
std::string InviteLink(const PastServer& server);

// Roblox's "! Joining game '<job>' place <id> at <address>" line.
struct GameJoinLine {
  std::string job_id;
  std::int64_t place_id = 0;
};
std::optional<GameJoinLine> ParseGameJoinLog(std::string_view message);

}  // namespace nightcap::session

#endif  // NIGHTCAP_RUNTIME_SERVER_HISTORY_H_
