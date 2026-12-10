#ifndef MOCKTAIL_RUNTIME_HTTPS_JSON_H_
#define MOCKTAIL_RUNTIME_HTTPS_JSON_H_

#include <atomic>
#include <cstddef>
#include <optional>
#include <string>

#include <nlohmann/json.hpp>

namespace mocktail::runtime {

void EnsureCurlInitialized();
// The body of a 200 answer, or nothing when it fails or passes `limit` bytes.
std::optional<std::string> GetHttpsBytes(const std::string& url,
                                        std::size_t limit,
                                        const std::atomic<bool>* cancel = nullptr);
std::optional<nlohmann::json> GetHttpsJson(
    const std::string& url, const std::atomic<bool>* cancel = nullptr);

}

#endif
