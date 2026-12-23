#ifndef NIGHTCAP_RUNTIME_SERVER_STATUS_H_
#define NIGHTCAP_RUNTIME_SERVER_STATUS_H_

#include <atomic>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "runtime/https_json.h"
#include "runtime/server_history.h"

namespace nightcap::session {

using PostJoin = std::function<std::optional<mocktail::runtime::HttpsReply>(
    const std::string& url, const std::string& body,
    const std::vector<std::string>& headers, const std::string& csrf_token)>;

bool NeedsServerCheck(const PastServer& server);

// Without the job id, so Roblox picks another server, unless this one answers.
std::string CheckedRejoinLink(PastServer server, const PostJoin& post,
                              std::string* answer);

// With the saved sign-in; without one nothing is asked.
std::string RejoinAfterCheck(const PastServer& server,
                             const std::atomic<bool>* cancel);

}  // namespace nightcap::session

#endif  // NIGHTCAP_RUNTIME_SERVER_STATUS_H_
