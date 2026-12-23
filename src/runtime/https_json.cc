#include "runtime/https_json.h"

#include <curl/curl.h>

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <limits>
#include <mutex>
#include <string_view>
#include <utility>

#include "compat/host_ca_bundle.h"
#include "runtime/curl_perform.h"
#include "runtime/environment.h"
#include "runtime/runtime_config.h"

namespace mocktail::runtime {
namespace {

constexpr std::size_t kMaximumResponseBytes = 512U * 1024U;

struct BoundedResponse {
  std::string body;
  std::size_t limit = kMaximumResponseBytes;
  bool exceeded = false;
};

std::once_flag g_curl_init_once;
CURLcode g_curl_init_status = CURLE_FAILED_INIT;

void InitializeCurl() {
  g_curl_init_status = curl_global_init(CURL_GLOBAL_DEFAULT);
}

size_t WriteHttpResponse(char* data, size_t size, size_t count,
                         void* user_data) {
  auto* response = static_cast<BoundedResponse*>(user_data);
  if (response == nullptr || data == nullptr ||
      (count != 0 && size > std::numeric_limits<size_t>::max() / count)) {
    return 0;
  }
  const std::size_t bytes = size * count;
  if (bytes > response->limit ||
      response->body.size() > response->limit - bytes) {
    response->exceeded = true;
    return 0;
  }
  response->body.append(data, bytes);
  return bytes;
}

bool Cancelled(const std::atomic<bool>* cancel) {
  return cancel != nullptr && cancel->load(std::memory_order_relaxed);
}

size_t ReadCsrfToken(char* data, size_t size, size_t count, void* user_data) {
  const std::size_t bytes = size * count;
  constexpr std::string_view kName = "x-csrf-token:";
  std::string_view line(data, bytes);
  if (line.size() > kName.size() &&
      std::equal(kName.begin(), kName.end(), line.begin(), [](char a, char b) {
        return a == std::tolower(static_cast<unsigned char>(b));
      })) {
    line.remove_prefix(kName.size());
    while (!line.empty() && std::isspace(static_cast<unsigned char>(line.front()))) {
      line.remove_prefix(1);
    }
    while (!line.empty() && std::isspace(static_cast<unsigned char>(line.back()))) {
      line.remove_suffix(1);
    }
    static_cast<std::string*>(user_data)->assign(line);
  }
  return bytes;
}

// A request with the shared limits, proxy and CA bundle, or null.
CURL* NewRequest(const std::string& url, BoundedResponse* response) {
  EnsureCurlInitialized();
  if (g_curl_init_status != CURLE_OK) {
    return nullptr;
  }
  CURL* curl = curl_easy_init();
  if (curl == nullptr) {
    return nullptr;
  }
  curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
  curl_easy_setopt(curl, CURLOPT_PROTOCOLS_STR, "https");
  curl_easy_setopt(curl, CURLOPT_REDIR_PROTOCOLS_STR, "https");
  curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 0L);
  curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
  curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT_MS, 2000L);
  curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS, 3500L);
  curl_easy_setopt(curl, CURLOPT_USERAGENT, "Mocktail/0.1");
  curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, WriteHttpResponse);
  curl_easy_setopt(curl, CURLOPT_WRITEDATA, response);
  const auto proxy = ReadNetworkProxy(ProcessEnvironment());
  if (proxy.has_value()) {
    const std::string proxy_url = BuildNetworkProxyUrl(*proxy);
    curl_easy_setopt(curl, CURLOPT_PROXY, proxy_url.c_str());
    if (!proxy->username.empty()) {
      curl_easy_setopt(curl, CURLOPT_PROXYUSERNAME, proxy->username.c_str());
      curl_easy_setopt(curl, CURLOPT_PROXYPASSWORD, proxy->password.c_str());
    }
    curl_easy_setopt(curl, CURLOPT_NOPROXY, "");
  }
  const char* ca_override = std::getenv("MOCKTAIL_CA_BUNDLE");
  const std::string ca_bundle =
      ca_override != nullptr ? ca_override : compat::FindHostCaBundle();
  if (!ca_bundle.empty()) {
    curl_easy_setopt(curl, CURLOPT_CAINFO, ca_bundle.c_str());
  }
  return curl;
}

}  // namespace

CURLcode PerformCurl(CURL* curl, const std::atomic<bool>* cancel) {
  if (cancel == nullptr) {
    return curl_easy_perform(curl);
  }
  CURLM* multi = curl_multi_init();
  if (multi == nullptr) {
    return CURLE_OUT_OF_MEMORY;
  }
  // Otherwise a cancelled request still waits for a stuck DNS lookup.
  curl_easy_setopt(curl, CURLOPT_QUICK_EXIT, 1L);
#if CURL_AT_LEAST_VERSION(8, 20, 0)
  curl_multi_setopt(multi, CURLMOPT_QUICK_EXIT, 1L);
#endif
  CURLcode status = CURLE_ABORTED_BY_CALLBACK;
  if (curl_multi_add_handle(multi, curl) == CURLM_OK) {
    int running = 1;
    while (!Cancelled(cancel) &&
           curl_multi_perform(multi, &running) == CURLM_OK && running != 0) {
      curl_multi_poll(multi, nullptr, 0, 50, nullptr);
    }
    int queued = 0;
    while (CURLMsg* message = curl_multi_info_read(multi, &queued)) {
      if (message->msg == CURLMSG_DONE) {
        status = message->data.result;
      }
    }
    curl_multi_remove_handle(multi, curl);
  }
  curl_multi_cleanup(multi);
  return status;
}

void EnsureCurlInitialized() {
  std::call_once(g_curl_init_once, InitializeCurl);
}

std::optional<std::string> GetHttpsBytes(const std::string& url,
                                        std::size_t limit,
                                        const std::atomic<bool>* cancel) {
  if (Cancelled(cancel)) {
    return std::nullopt;
  }
  BoundedResponse response;
  response.limit = limit;
  CURL* curl = NewRequest(url, &response);
  if (curl == nullptr) {
    return std::nullopt;
  }
  curl_easy_setopt(curl, CURLOPT_HTTPGET, 1L);
  const CURLcode status = PerformCurl(curl, cancel);
  long http_status = 0;
  if (status == CURLE_OK) {
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &http_status);
  }
  curl_easy_cleanup(curl);
  if (status != CURLE_OK || http_status != 200 || response.exceeded) {
    return std::nullopt;
  }
  return std::move(response.body);
}

std::optional<nlohmann::json> GetHttpsJson(const std::string& url,
                                           const std::atomic<bool>* cancel) {
  const std::optional<std::string> body =
      GetHttpsBytes(url, kMaximumResponseBytes, cancel);
  if (!body) {
    return std::nullopt;
  }
  nlohmann::json parsed = nlohmann::json::parse(*body, nullptr, false);
  if (parsed.is_discarded()) {
    return std::nullopt;
  }
  return parsed;
}

std::optional<HttpsReply> PostHttpsJson(const std::string& url,
                                        const std::string& body,
                                        const std::string& cookie,
                                        const std::string& csrf_token,
                                        const std::vector<std::string>& extra_headers,
                                        const std::atomic<bool>* cancel) {
  BoundedResponse response;
  CURL* curl = NewRequest(url, &response);
  if (curl == nullptr) {
    return std::nullopt;
  }
  std::string cookie_header =
      cookie.empty() ? std::string() : "Cookie: .ROBLOSECURITY=" + cookie;
  const std::string csrf_header = "x-csrf-token: " + csrf_token;
  curl_slist* headers = curl_slist_append(nullptr, "Content-Type: application/json");
  headers = curl_slist_append(headers, "Accept: application/json");
  if (!cookie_header.empty()) {
    headers = curl_slist_append(headers, cookie_header.c_str());
  }
  if (!csrf_token.empty()) {
    headers = curl_slist_append(headers, csrf_header.c_str());
  }
  for (const std::string& header : extra_headers) {
    headers = curl_slist_append(headers, header.c_str());
  }
  HttpsReply reply;
  curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE, static_cast<long>(body.size()));
  curl_easy_setopt(curl, CURLOPT_COPYPOSTFIELDS, body.c_str());
  curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
  curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, ReadCsrfToken);
  curl_easy_setopt(curl, CURLOPT_HEADERDATA, &reply.csrf_token);
  const CURLcode status = PerformCurl(curl, cancel);
  if (status == CURLE_OK) {
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &reply.status);
  }
  curl_easy_cleanup(curl);
  // The list holds its own copy of the cookie header.
  for (curl_slist* item = headers; item != nullptr; item = item->next) {
    volatile char* copy = item->data;
    for (std::size_t i = 0; copy[i] != '\0'; ++i) copy[i] = '\0';
  }
  curl_slist_free_all(headers);
  volatile char* bytes = cookie_header.data();
  for (std::size_t i = 0; i < cookie_header.size(); ++i) bytes[i] = '\0';
  if (status != CURLE_OK || response.exceeded) {
    return std::nullopt;
  }
  reply.body = std::move(response.body);
  return reply;
}

}  // namespace mocktail::runtime
