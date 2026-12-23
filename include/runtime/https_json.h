#ifndef MOCKTAIL_RUNTIME_HTTPS_JSON_H_
#define MOCKTAIL_RUNTIME_HTTPS_JSON_H_

#include <atomic>
#include <cstddef>
#include <optional>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

namespace mocktail::runtime {

void EnsureCurlInitialized();
// The body of a 200 answer, or nothing when it fails or passes `limit` bytes.
std::optional<std::string> GetHttpsBytes(const std::string& url,
                                        std::size_t limit,
                                        const std::atomic<bool>* cancel = nullptr);
std::optional<nlohmann::json> GetHttpsJson(
    const std::string& url, const std::atomic<bool>* cancel = nullptr);

struct HttpsReply {
  long status = 0;
  std::string body;
  // Roblox's x-csrf-token, sent with a 403 that asks for one.
  std::string csrf_token;
};
// POSTs `body` as JSON, signed in with `cookie` (.ROBLOSECURITY) when it is
// not empty. `headers` are added whole, and may replace the User-Agent.
// nullopt when the request does not complete.
std::optional<HttpsReply> PostHttpsJson(
    const std::string& url, const std::string& body, const std::string& cookie,
    const std::string& csrf_token, const std::vector<std::string>& headers = {},
    const std::atomic<bool>* cancel = nullptr);

}

#endif
