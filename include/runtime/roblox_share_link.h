// A server share link names no place, so Roblox is asked which server it is.
#ifndef NIGHTCAP_RUNTIME_ROBLOX_SHARE_LINK_H_
#define NIGHTCAP_RUNTIME_ROBLOX_SHARE_LINK_H_

#include <functional>
#include <optional>
#include <string>
#include <string_view>

#include <nlohmann/json.hpp>

#include "mocktail/status.h"
#include "runtime/https_json.h"

namespace nightcap::share_links {

std::optional<std::string> ServerShareLinkCode(std::string_view uri);

// nullopt when the request does not complete.
using PostSignedIn = std::function<std::optional<mocktail::runtime::HttpsReply>(
    const std::string& url, const std::string& body,
    const std::string& csrf_token)>;
using FetchJson =
    std::function<std::optional<nlohmann::json>(const std::string& url)>;

mocktail::Status ResolveServerShareLink(std::string_view code,
                                        const PostSignedIn& post,
                                        const FetchJson& fetch,
                                        std::string* link);
mocktail::Status ResolveServerShareLink(std::string_view code,
                                        std::string* link);

}  // namespace nightcap::share_links

#endif  // NIGHTCAP_RUNTIME_ROBLOX_SHARE_LINK_H_
