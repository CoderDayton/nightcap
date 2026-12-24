#include "runtime/server_history.h"

#include <errno.h>
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <charconv>
#include <chrono>
#include <cstring>
#include <iterator>
#include <system_error>
#include <thread>
#include <utility>

#include "runtime/discord_rpc.h"
#include "runtime/json_file.h"

namespace nightcap::session {
namespace {

namespace fs = std::filesystem;
using json = nlohmann::json;

constexpr std::size_t kJobIdMax = 64;
constexpr std::size_t kTextMax = 512;

bool LinkSafe(std::string_view code) {
  return code.size() <= 128 &&
         std::all_of(code.begin(), code.end(), [](unsigned char c) {
           return std::isalnum(c) != 0 || c == '-' || c == '_';
         });
}

bool ValidJobId(std::string_view id) {
  return id.size() <= kJobIdMax &&
         std::all_of(id.begin(), id.end(), [](unsigned char c) {
           return std::isxdigit(c) != 0 || c == '-';
         });
}

std::string Text(const json& entry, const char* key) {
  const auto found = entry.find(key);
  if (found == entry.end() || !found->is_string()) return {};
  std::string value = found->get<std::string>();
  return value.size() <= kTextMax ? value : std::string();
}

json ToJson(const PastServer& server) {
  json entry = {{"place_id", server.place_id},
                {"job_id", server.job_id},
                {"public", server.public_server},
                {"last_played", server.last_played}};
  if (!server.place_name.empty()) entry["name"] = server.place_name;
  if (!server.icon_url.empty()) entry["icon"] = server.icon_url;
  if (!server.region.empty()) entry["region"] = server.region;
  if (!server.join_type.empty()) entry["join"] = server.join_type;
  // The reader drops codes that are not link-safe, so they are not written.
  if (!server.access_code.empty() && LinkSafe(server.access_code)) {
    entry["access_code"] = server.access_code;
  }
  if (!server.link_code.empty() && LinkSafe(server.link_code)) {
    entry["link_code"] = server.link_code;
  }
  return entry;
}

bool SameServer(const PastServer& a, const PastServer& b) {
  return a.place_id == b.place_id && a.job_id == b.job_id;
}

class FileLock {
 public:
  explicit FileLock(const fs::path& file) {
    const std::string lock = file.native() + ".lock";
    fd_ = ::open(lock.c_str(), O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd_ < 0) return;
    // Bounded, so a stuck instance holding the lock cannot hang shutdown.
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (::flock(fd_, LOCK_EX | LOCK_NB) != 0) {
      const int lock_errno = errno;
      if (lock_errno == EINTR) continue;
      if (lock_errno == EWOULDBLOCK && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        continue;
      }
      ::close(fd_);
      fd_ = -1;
      errno = lock_errno;
      return;
    }
  }
  ~FileLock() {
    if (fd_ >= 0) ::close(fd_);
  }
  FileLock(const FileLock&) = delete;
  FileLock& operator=(const FileLock&) = delete;
  explicit operator bool() const { return fd_ >= 0; }

 private:
  int fd_ = -1;
};

ServerList ParseServers(const json& document) {
  ServerList list;
  const auto servers = document.find("servers");
  if (servers == document.end() || !servers->is_array()) return list;
  for (const json& entry : *servers) {
    if (!entry.is_object()) continue;
    const auto place = entry.find("place_id");
    if (place == entry.end() || !place->is_number_integer() ||
        place->get<std::int64_t>() <= 0) {
      continue;
    }
    PastServer server;
    server.place_id = place->get<std::int64_t>();
    server.job_id = Text(entry, "job_id");
    if (!ValidJobId(server.job_id)) continue;
    const auto is_public = entry.find("public");
    server.public_server = is_public != entry.end() && is_public->is_boolean() &&
                           is_public->get<bool>();
    const auto played = entry.find("last_played");
    if (played != entry.end() && played->is_number_integer()) {
      server.last_played = played->get<std::int64_t>();
    }
    server.place_name = Text(entry, "name");
    server.icon_url = Text(entry, "icon");
    server.region = Text(entry, "region");
    server.join_type = Text(entry, "join");
    server.access_code = Text(entry, "access_code");
    server.link_code = Text(entry, "link_code");
    if (!LinkSafe(server.access_code)) server.access_code.clear();
    if (!LinkSafe(server.link_code)) server.link_code.clear();
    if (std::none_of(list.begin(), list.end(), [&](const PastServer& seen) {
          return SameServer(seen, server);
        })) {
      list.push_back(std::move(server));
    }
  }
  return list;
}

// Writers rebuild the file from what they read, so one they cannot read is
// left alone and one that doesn't parse is kept beside it.
bool ReadyToRewrite(const fs::path& file, std::string* error) {
  std::error_code status_error;
  const fs::file_status status = fs::symlink_status(file, status_error);
  if (status.type() == fs::file_type::not_found) return true;
  if (status_error || status.type() != fs::file_type::regular) {
    *error = file.string() + " is not a regular file";
    return false;
  }
  const int readable = ::open(file.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
  if (readable < 0) {
    *error = "cannot read " + file.string() + ": " + std::strerror(errno);
    return false;
  }
  ::close(readable);
  const mocktail::runtime::JsonFileReadResult read =
      mocktail::runtime::ReadJsonObjectFile(file, "server history");
  if (read.status == mocktail::runtime::JsonFileStatus::kReady &&
      read.value.contains("servers") && read.value["servers"].is_array()) {
    return true;
  }
  // A failed read may pass; only a file whose contents are bad is set aside.
  if (read.status != mocktail::runtime::JsonFileStatus::kReady && !read.malformed) {
    *error = read.error;
    return false;
  }
  std::error_code rename_error;
  fs::rename(file, file.string() + ".bad", rename_error);
  if (rename_error) {
    *error = "set aside " + file.string() + ": " + rename_error.message();
    return false;
  }
  return true;
}

bool EnsurePrivateFolder(const fs::path& folder, std::string* error) {
  std::error_code ignored;
  if (fs::is_directory(folder, ignored)) return true;
  std::error_code created;
  fs::create_directories(folder, created);
  if (created) {
    *error = "create " + folder.string() + ": " + created.message();
    return false;
  }
  fs::permissions(folder, fs::perms::owner_all, ignored);
  return true;
}

}  // namespace

bool operator==(const PastServer& a, const PastServer& b) {
  return a.place_id == b.place_id && a.job_id == b.job_id &&
         a.public_server == b.public_server &&
         a.last_played == b.last_played && a.place_name == b.place_name &&
         a.icon_url == b.icon_url && a.region == b.region &&
         a.join_type == b.join_type && a.access_code == b.access_code &&
         a.link_code == b.link_code;
}

std::optional<int> ParseServerHistoryLimit(std::string_view value) {
  int parsed = -1;
  const auto [end, error] =
      std::from_chars(value.data(), value.data() + value.size(), parsed);
  if (error != std::errc() || end != value.data() + value.size() ||
      parsed < 0 || parsed > kServerHistoryMax) {
    return std::nullopt;
  }
  return parsed;
}

fs::path ServerHistoryFile(const fs::path& state_root) {
  return state_root / "servers.json";
}

ServerList ReadServerHistory(const fs::path& file) {
  const mocktail::runtime::JsonFileReadResult read =
      mocktail::runtime::ReadJsonObjectFile(file, "server history");
  if (read.status != mocktail::runtime::JsonFileStatus::kReady) return {};
  return ParseServers(read.value);
}

void AddServer(ServerList& list, PastServer server, std::size_t keep) {
  const auto old = std::find_if(list.begin(), list.end(),
                                [&](const PastServer& seen) {
                                  return SameServer(seen, server);
                                });
  if (old != list.end()) {
    if (server.place_name.empty()) server.place_name = old->place_name;
    if (server.icon_url.empty()) server.icon_url = old->icon_url;
    if (server.region.empty()) server.region = old->region;
    // A join without its own request is the same server's code still.
    if (!server.public_server && server.access_code.empty() &&
        server.link_code.empty()) {
      server.public_server = old->public_server;
      server.join_type = old->join_type;
      server.access_code = old->access_code;
      server.link_code = old->link_code;
    }
    list.erase(old);
  }
  if (server.place_name.empty() || server.icon_url.empty()) {
    for (const PastServer& seen : list) {
      if (seen.place_id != server.place_id) continue;
      if (server.place_name.empty()) server.place_name = seen.place_name;
      if (server.icon_url.empty()) server.icon_url = seen.icon_url;
      break;
    }
  }
  list.insert(list.begin(), std::move(server));
  // Teleports go first, so they cannot push out servers Home can rejoin.
  while (list.size() > keep) {
    const auto stale = std::find_if(
        list.rbegin(), list.rend(),
        [](const PastServer& seen) { return !CanRejoin(seen); });
    list.erase(stale == list.rend() ? std::prev(list.end())
                                    : std::next(stale).base());
  }
}

bool UpdateServerHistory(const fs::path& file,
                         const std::function<void(ServerList&)>& change,
                         std::string* error) {
  if (!EnsurePrivateFolder(file.parent_path(), error)) return false;
  const FileLock lock(file);
  if (!lock) {
    *error = "lock " + file.string() + ": " + std::strerror(errno);
    return false;
  }
  if (!ReadyToRewrite(file, error)) return false;
  ServerList list = ReadServerHistory(file);
  const ServerList before = list;
  change(list);
  std::error_code missing;
  if (list == before && (list.empty() || fs::exists(file, missing))) {
    return true;
  }
  json servers = json::array();
  for (const PastServer& server : list) servers.push_back(ToJson(server));
  return mocktail::runtime::WriteJsonFileAtomically(
      file, json{{"servers", servers}},
      {"server history", "servers.json", ".nightcap-servers.tmp."}, error);
}

std::string RejoinLink(const PastServer& server) {
  std::string link =
      "roblox://experiences/start?placeId=" + std::to_string(server.place_id);
  if (!server.link_code.empty()) {
    link += "&linkCode=" + server.link_code;
  } else if (!server.access_code.empty()) {
    link += (server.join_type == "reserved" ? "&reservedServerAccessCode="
                                            : "&accessCode=") +
            server.access_code;
  } else if (server.public_server && !server.job_id.empty()) {
    link += "&gameInstanceId=" + server.job_id;
  }
  return link;
}

bool CanRejoin(const PastServer& server) {
  return !server.link_code.empty() || !server.access_code.empty() ||
         (server.public_server && !server.job_id.empty());
}

std::string InviteLink(const PastServer& server) {
  if (!server.link_code.empty()) {
    return "https://www.roblox.com/games/" + std::to_string(server.place_id) +
           "?privateServerLinkCode=" + server.link_code;
  }
  if (!server.access_code.empty() || !server.public_server || server.job_id.empty()) {
    return {};
  }
  // Roblox's own /games/start links ignore gameInstanceId in a browser.
  mocktail::runtime::RobloxExperienceLaunchRequest request;
  request.place_id = server.place_id;
  request.game_instance_id = server.job_id;
  return mocktail::runtime::BuildDiscordJoinUrl(request);
}

std::optional<GameJoinLine> ParseGameJoinLog(std::string_view message) {
  constexpr std::string_view kJoining = "! Joining game '";
  constexpr std::string_view kPlace = "' place ";
  const std::size_t begin = message.find(kJoining);
  if (begin == std::string_view::npos) return std::nullopt;
  std::string_view rest = message.substr(begin + kJoining.size());
  const std::size_t end = rest.find(kPlace);
  if (end == std::string_view::npos || end == 0) return std::nullopt;
  GameJoinLine line;
  line.job_id = std::string(rest.substr(0, end));
  if (!ValidJobId(line.job_id)) return std::nullopt;
  rest.remove_prefix(end + kPlace.size());
  const auto [stop, parse_error] =
      std::from_chars(rest.data(), rest.data() + rest.size(), line.place_id);
  if (parse_error != std::errc() || stop == rest.data() || line.place_id <= 0) {
    return std::nullopt;
  }
  return line;
}

}  // namespace nightcap::session
