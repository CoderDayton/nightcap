#include "plugins/host/fetch.h"

#include <arpa/inet.h>
#include <curl/curl.h>

#include <algorithm>
#include <cstring>
#include <mutex>

#include "plugins/host/base64.h"
#include "plugins/manifest.h"

namespace nightcap::plugins::host {
namespace {

using Clock = std::chrono::steady_clock;

constexpr std::size_t kMaxHeaders = 32;
constexpr std::size_t kMaxHeaderBytes = 8 * 1024;
constexpr std::size_t kMaxUrlBytes = 4096;


bool IsToken(std::string_view name) {
  if (name.empty()) return false;
  for (const char c : name) {
    const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                    (c >= '0' && c <= '9') ||
                    std::strchr("!#$%&'*+-.^_`|~", c) != nullptr;
    if (!ok) return false;
  }
  return true;
}

// Set by curl or the transport, never by a plugin.
void InitCurl() {
  static std::once_flag once;
  std::call_once(once, [] { curl_global_init(CURL_GLOBAL_DEFAULT); });
}

struct Checked {
  std::string url;
  std::string host;
};

std::optional<Checked> CheckUrl(const std::string& url,
                                const std::vector<std::string>& network,
                                const FetchOptions& options, std::string* error) {
  if (url.size() > kMaxUrlBytes) {
    *error = "the url is over 4096 bytes";
    return std::nullopt;
  }
  CURLU* parsed = curl_url();
  auto part = [&](CURLUPart which) -> std::optional<std::string> {
    char* value = nullptr;
    if (curl_url_get(parsed, which, &value, 0) != CURLUE_OK || value == nullptr) {
      return std::nullopt;
    }
    std::string out(value);
    curl_free(value);
    return out;
  };
  std::optional<Checked> result;
  if (curl_url_set(parsed, CURLUPART_URL, url.c_str(), 0) != CURLUE_OK) {
    *error = "\"" + url + "\" is not a url";
  } else if (Lowercase(part(CURLUPART_SCHEME).value_or("")) != "https") {
    *error = "only https urls can be fetched";
  } else if (part(CURLUPART_USER) || part(CURLUPART_PASSWORD)) {
    *error = "urls with a user or password are not allowed";
  } else if (const auto port = part(CURLUPART_PORT);
             port && *port != "443" && !options.allow_any_port) {
    *error = "only the https port, 443, can be used";
  } else {
    const std::string host = Lowercase(part(CURLUPART_HOST).value_or(""));
    // Checked here, under every request and redirect, so no list passed in
    // can widen it.
    if (!IsAllowedHost(host)) {
      *error = host + " is not a host plugins can reach";
    } else if (!NetworkAllows(network, host)) {
      *error = host + " is not in \"network\" in plugin.json";
    } else if (const auto full = part(CURLUPART_URL)) {
      result = Checked{*full, host};
    } else {
      *error = "\"" + url + "\" is not a url";
    }
  }
  curl_url_cleanup(parsed);
  return result;
}

std::optional<std::string> ResolveLocation(const std::string& base,
                                           const std::string& location) {
  CURLU* parsed = curl_url();
  std::optional<std::string> out;
  char* value = nullptr;
  if (curl_url_set(parsed, CURLUPART_URL, base.c_str(), 0) == CURLUE_OK &&
      curl_url_set(parsed, CURLUPART_URL, location.c_str(), 0) == CURLUE_OK &&
      curl_url_get(parsed, CURLUPART_URL, &value, 0) == CURLUE_OK) {
    out = value;
  }
  curl_free(value);
  curl_url_cleanup(parsed);
  return out;
}

struct Transfer {
  const FetchOptions* options = nullptr;
  std::string body;
  Headers headers;
  bool too_large = false;
  bool blocked_address = false;
  std::string address;
};

size_t OnBody(char* data, size_t size, size_t count, void* context) {
  auto* transfer = static_cast<Transfer*>(context);
  const std::size_t bytes = size * count;
  if (transfer->body.size() + bytes > transfer->options->max_response_bytes) {
    transfer->too_large = true;
    return 0;
  }
  transfer->body.append(data, bytes);
  return bytes;
}

size_t OnHeader(char* data, size_t size, size_t count, void* context) {
  auto* transfer = static_cast<Transfer*>(context);
  const std::size_t bytes = size * count;
  std::string line(data, bytes);
  while (!line.empty() && (line.back() == '\n' || line.back() == '\r')) {
    line.pop_back();
  }
  // Each response in a redirect or 100-continue chain starts again.
  if (line.rfind("HTTP/", 0) == 0) {
    transfer->headers.clear();
    return bytes;
  }
  const std::size_t colon = line.find(':');
  if (colon == std::string::npos) return bytes;
  std::string name = Lowercase(line.substr(0, colon));
  std::string value = line.substr(colon + 1);
  value.erase(0, value.find_first_not_of(" \t"));
  if (name == "set-cookie" || name == "set-cookie2") return bytes;
  for (auto& [existing, joined] : transfer->headers) {
    if (existing == name) {
      joined += ", " + value;
      return bytes;
    }
  }
  transfer->headers.emplace_back(std::move(name), std::move(value));
  return bytes;
}

int OnConnected(void* context, char* address, char*, int, int) {
  auto* transfer = static_cast<Transfer*>(context);
  transfer->address = address != nullptr ? address : "";
  if (!transfer->options->allow_loopback && !IsPublicAddress(transfer->address)) {
    transfer->blocked_address = true;
    return CURL_PREREQFUNC_ABORT;
  }
  return CURL_PREREQFUNC_OK;
}

int OnProgress(void* context, curl_off_t, curl_off_t, curl_off_t, curl_off_t) {
  const auto* cancel = static_cast<const std::atomic<bool>*>(context);
  return cancel != nullptr && cancel->load(std::memory_order_relaxed) ? 1 : 0;
}

}

std::optional<FetchRequest> ParseFetchRequest(const nlohmann::json& params,
                                              std::string* error) {
  if (!params.is_object()) {
    *error = "net.fetch takes a url and options";
    return std::nullopt;
  }
  FetchRequest request;
  const auto url = params.find("url");
  if (url == params.end() || !url->is_string()) {
    *error = "net.fetch: the url must be a string";
    return std::nullopt;
  }
  request.url = url->get<std::string>();
  if (const auto method = params.find("method"); method != params.end()) {
    std::string name = method->is_string() ? method->get<std::string>() : "";
    for (char& c : name) {
      if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
    }
    static constexpr std::string_view kMethods[] = {"GET",   "HEAD",  "POST",
                                                    "PUT",   "PATCH", "DELETE"};
    if (std::find(std::begin(kMethods), std::end(kMethods), name) ==
        std::end(kMethods)) {
      *error = "net.fetch: method must be GET, HEAD, POST, PUT, PATCH or DELETE";
      return std::nullopt;
    }
    request.method = name;
  }
  if (const auto headers = params.find("headers"); headers != params.end()) {
    if (!headers->is_object()) {
      *error = "net.fetch: headers must be an object of strings";
      return std::nullopt;
    }
    if (headers->size() > kMaxHeaders) {
      *error = "net.fetch: at most 32 headers";
      return std::nullopt;
    }
    std::size_t total = 0;
    for (const auto& item : headers->items()) {
      const std::string& name = item.key();
      if (!IsToken(name)) {
        *error = "net.fetch: \"" + name + "\" is not a header name";
        return std::nullopt;
      }
      // Roblox's write endpoints need a credential; with none, a plugin can't
      // use Roblox to store what it knows for someone else to read.
      if (const std::string lower = Lowercase(name);
          lower != "accept" && lower != "content-type") {
        *error = "net.fetch: plugins can send only the Accept and Content-Type "
                 "headers, not " + name;
        return std::nullopt;
      }
      if (!item.value().is_string()) {
        *error = "net.fetch: header " + name + " must be a string";
        return std::nullopt;
      }
      const std::string& value = item.value().get_ref<const std::string&>();
      if (value.find_first_of(std::string("\r\n\0", 3)) != std::string::npos) {
        *error = "net.fetch: header " + name + " has a line break";
        return std::nullopt;
      }
      total += name.size() + value.size();
      request.headers.emplace_back(name, value);
    }
    if (total > kMaxHeaderBytes) {
      *error = "net.fetch: the headers are over 8 KiB";
      return std::nullopt;
    }
  }
  if (const auto body = params.find("body"); body != params.end() && !body->is_null()) {
    const auto text = body->is_object() ? body->find("text") : body->end();
    const auto base64 = body->is_object() ? body->find("base64") : body->end();
    if (text != body->end() && text->is_string()) {
      request.body = text->get<std::string>();
    } else if (base64 != body->end() && base64->is_string()) {
      auto decoded = DecodeBase64(base64->get_ref<const std::string&>());
      if (!decoded) {
        *error = "net.fetch: the body is not valid base64";
        return std::nullopt;
      }
      request.body = std::move(*decoded);
    } else {
      *error = "net.fetch: body must be a string or bytes";
      return std::nullopt;
    }
    if (request.body.size() > kMaxFetchBodyBytes) {
      *error = "net.fetch: the body is over 1 MiB";
      return std::nullopt;
    }
    if (request.method == "GET" || request.method == "HEAD") {
      *error = "net.fetch: a " + request.method +
               " request can't have a body; use POST or PUT";
      return std::nullopt;
    }
  }
  return request;
}

bool IsPublicAddress(std::string_view address) {
  const std::string text(address);
  unsigned char bytes[16] = {};
  auto v4_public = [](const unsigned char* a) {
    const unsigned b0 = a[0];
    const unsigned b1 = a[1];
    if (b0 == 0 || b0 == 10 || b0 == 127 || b0 >= 224) return false;
    if (b0 == 100 && (b1 & 0xc0) == 64) return false;   // 100.64/10
    if (b0 == 169 && b1 == 254) return false;
    if (b0 == 172 && (b1 & 0xf0) == 16) return false;   // 172.16/12
    if (b0 == 192 && b1 == 168) return false;
    if (b0 == 192 && b1 == 0 && a[2] == 0) return false;
    if (b0 == 198 && (b1 & 0xfe) == 18) return false;   // 198.18/15
    return true;
  };
  if (inet_pton(AF_INET, text.c_str(), bytes) == 1) return v4_public(bytes);
  if (inet_pton(AF_INET6, text.c_str(), bytes) != 1) return false;
  static const unsigned char kMapped[12] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff};
  static const unsigned char kNat64[12] = {0, 0x64, 0xff, 0x9b, 0, 0, 0, 0, 0, 0, 0, 0};
  if (std::memcmp(bytes, kMapped, 12) == 0 || std::memcmp(bytes, kNat64, 12) == 0) {
    return v4_public(bytes + 12);
  }
  bool zero_prefix = true;
  for (int i = 0; i < 15; ++i) zero_prefix = zero_prefix && bytes[i] == 0;
  if (zero_prefix) return false;                       // :: and ::1
  if ((bytes[0] & 0xfe) == 0xfc) return false;         // fc00::/7
  if (bytes[0] == 0xfe && (bytes[1] & 0xc0) == 0x80) return false;  // fe80::/10
  if (bytes[0] == 0xff) return false;                  // multicast
  return true;
}

FetchResponse Fetch(FetchRequest request, const std::vector<std::string>& network,
                    const FetchOptions& options) {
  FetchResponse response;
  InitCurl();
  const Clock::time_point deadline = Clock::now() + options.timeout;
  for (int hop = 0;; ++hop) {
    const auto checked = CheckUrl(request.url, network, options, &response.error);
    if (!checked) return response;
    if (request.method != "GET" && request.method != "HEAD" &&
        std::find(std::begin(kReadOnlyHosts), std::end(kReadOnlyHosts), checked->host) !=
            std::end(kReadOnlyHosts)) {
      response.error = checked->host + " can only be read; use GET or HEAD";
      return response;
    }
    const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(
        deadline - Clock::now());
    if (left.count() <= 0) {
      response.error = "timed out";
      return response;
    }
    CURL* curl = curl_easy_init();
    if (curl == nullptr) {
      response.error = "could not start the request";
      return response;
    }
    Transfer transfer;
    transfer.options = &options;
    curl_slist* connect_to = nullptr;
    for (const std::string& entry : options.connect_to) {
      connect_to = curl_slist_append(connect_to, entry.c_str());
    }
    if (connect_to != nullptr) curl_easy_setopt(curl, CURLOPT_CONNECT_TO, connect_to);
    curl_slist* headers = curl_slist_append(nullptr, "Expect:");
    for (const auto& [name, value] : request.headers) {
      headers = curl_slist_append(headers, (name + ": " + value).c_str());
    }
    curl_easy_setopt(curl, CURLOPT_URL, checked->url.c_str());
    curl_easy_setopt(curl, CURLOPT_PROTOCOLS_STR, "https");
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 0L);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_NOPROXY, "*");
    curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS, static_cast<long>(left.count()));
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT_MS,
                     static_cast<long>(std::min<long long>(left.count(), 10000)));
    curl_easy_setopt(curl, CURLOPT_USERAGENT, options.user_agent.c_str());
    curl_easy_setopt(curl, CURLOPT_ACCEPT_ENCODING, "");
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, &OnBody);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &transfer);
    curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, &OnHeader);
    curl_easy_setopt(curl, CURLOPT_HEADERDATA, &transfer);
    curl_easy_setopt(curl, CURLOPT_PREREQFUNCTION, &OnConnected);
    curl_easy_setopt(curl, CURLOPT_PREREQDATA, &transfer);
    curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, &OnProgress);
    curl_easy_setopt(curl, CURLOPT_XFERINFODATA, options.cancel);
    if (!options.ca_file.empty()) {
      curl_easy_setopt(curl, CURLOPT_CAINFO, options.ca_file.c_str());
    }
    if (request.method == "HEAD") {
      curl_easy_setopt(curl, CURLOPT_NOBODY, 1L);
    } else if (request.method != "GET") {
      curl_easy_setopt(curl, CURLOPT_CUSTOMREQUEST, request.method.c_str());
      curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE_LARGE,
                       static_cast<curl_off_t>(request.body.size()));
      curl_easy_setopt(curl, CURLOPT_COPYPOSTFIELDS, request.body.c_str());
    }
    const CURLcode code = curl_easy_perform(curl);
    long status = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
    curl_easy_cleanup(curl);
    curl_slist_free_all(headers);
    curl_slist_free_all(connect_to);

    if (transfer.blocked_address) {
      response.error = checked->host + " resolves to " + transfer.address +
                       ", which is not a public address";
      return response;
    }
    if (transfer.too_large) {
      response.error = "the response is over " +
                       std::to_string(options.max_response_bytes) + " bytes";
      return response;
    }
    if (code != CURLE_OK) {
      response.error = code == CURLE_OPERATION_TIMEDOUT ? "timed out"
                                                        : curl_easy_strerror(code);
      return response;
    }
    const bool redirect = status == 301 || status == 302 || status == 303 ||
                          status == 307 || status == 308;
    std::string location;
    for (const auto& [name, value] : transfer.headers) {
      if (name == "location") location = value;
    }
    if (!redirect || location.empty()) {
      response.ok = true;
      response.status = status;
      response.headers = std::move(transfer.headers);
      response.body = std::move(transfer.body);
      return response;
    }
    if (hop >= options.max_redirects) {
      response.error = "too many redirects";
      return response;
    }
    const auto next = ResolveLocation(checked->url, location);
    if (!next) {
      response.error = "the server redirected to a bad url";
      return response;
    }
    request.url = *next;
    if ((status == 303 && request.method != "HEAD") ||
        ((status == 301 || status == 302) && request.method == "POST")) {
      request.method = "GET";
      request.body.clear();
      request.headers.erase(
          std::remove_if(request.headers.begin(), request.headers.end(),
                         [](const auto& header) {
                           return Lowercase(header.first) == "content-type";
                         }),
          request.headers.end());
    }
  }
}

}
