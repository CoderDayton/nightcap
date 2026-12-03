#ifndef NIGHTCAP_PLUGINS_HOST_FETCH_H_
#define NIGHTCAP_PLUGINS_HOST_FETCH_H_

#include <atomic>
#include <chrono>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

// net.fetch: the host makes every request, so the helper never touches the
// network.
namespace nightcap::plugins::host {

inline constexpr std::size_t kMaxFetchBodyBytes = 1024 * 1024;
inline constexpr std::size_t kMaxFetchResponseBytes = 4 * 1024 * 1024;

using Headers = std::vector<std::pair<std::string, std::string>>;

struct FetchRequest {
  std::string url;
  std::string method = "GET";
  Headers headers;
  std::string body;
};

struct FetchResponse {
  bool ok = false;
  std::string error;
  long status = 0;
  // Lowercase names. Set-Cookie is never passed on.
  Headers headers;
  std::string body;
};

struct FetchOptions {
  std::string user_agent = "Nightcap-plugin";
  std::chrono::milliseconds timeout{15000};
  std::size_t max_response_bytes = kMaxFetchResponseBytes;
  int max_redirects = 5;
  // Tests only.
  bool allow_loopback = false;
  bool allow_any_port = false;
  // curl CONNECT_TO entries: "host:port:connect-host:connect-port".
  std::vector<std::string> connect_to;
  std::string ca_file;
  const std::atomic<bool>* cancel = nullptr;
};

// Checks the params of a net.fetch call: url, method, headers, and a body of
// {text} or {base64}.
std::optional<FetchRequest> ParseFetchRequest(const nlohmann::json& params,
                                              std::string* error);

// False for loopback, private, link-local, shared, multicast and reserved
// addresses, IPv4 or IPv6.
bool IsPublicAddress(std::string_view address);

// https only, to hosts in `network`, following redirects only to them. The
// connected address is checked after DNS, so rebinding can't reach the LAN.
FetchResponse Fetch(FetchRequest request,
                    const std::vector<std::string>& network,
                    const FetchOptions& options);

}

#endif
