#include "services/client_settings_service.h"

#include <gtest/gtest.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <future>
#include <iterator>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace mocktail {
namespace services {
namespace {

class FakeHttpClient final : public HttpClient {
 public:
  HttpResponse response;
  // Answers a request that sends a date, when set.
  std::optional<HttpResponse> dated_response;
  int requests = 0;

  HttpResponse Get(const HttpRequest& request) override {
    ++requests;
    last_request = request;
    for (const std::string& header : request.headers) {
      if (dated_response.has_value() &&
          header.rfind("If-Modified-Since: ", 0) == 0) {
        return *dated_response;
      }
    }
    return response;
  }

  HttpRequest last_request;
};

// Answers only once cancelled, like a download that never ends.
class StuckHttpClient final : public HttpClient {
 public:
  HttpResponse Get(const HttpRequest& request) override {
    // Bounded, so a missing cancel fails the test instead of hanging it.
    const auto give_up =
        std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (std::chrono::steady_clock::now() < give_up) {
      if (request.cancel != nullptr && request.cancel->load()) {
        return {false, 0, "", "cancelled"};
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return {false, 0, "", "never cancelled"};
  }
};

class FakeEnvironment final : public runtime::Environment {
 public:
  std::optional<std::string> Get(std::string_view name) const override {
    const auto found = values.find(std::string(name));
    if (found == values.end()) return std::nullopt;
    return found->second;
  }

  std::map<std::string, std::string> values;
};

class TemporaryDirectory {
 public:
  TemporaryDirectory() {
    char pattern[] = "/tmp/mocktail_client_settings_XXXXXX";
    char* created = mkdtemp(pattern);
    if (created != nullptr) {
      path_ = created;
    }
  }
  ~TemporaryDirectory() {
    std::error_code error;
    std::filesystem::remove_all(path_, error);
  }
  const std::filesystem::path& path() const { return path_; }

 private:
  std::filesystem::path path_;
};

void WriteFile(const std::filesystem::path& path, const std::string& content) {
  std::error_code error;
  std::filesystem::create_directories(path.parent_path(), error);
  ASSERT_FALSE(error);
  std::ofstream output(path, std::ios::binary | std::ios::trunc);
  output << content;
}

std::string ReadFile(const std::filesystem::path& path) {
  std::ifstream input(path, std::ios::binary);
  return std::string((std::istreambuf_iterator<char>(input)),
                     std::istreambuf_iterator<char>());
}

TEST(ClientSettingsServiceTest, DropsAStuckDownloadAndUsesTheSavedCopy) {
  TemporaryDirectory temporary;
  StuckHttpClient http;
  std::atomic<bool> cancel{false};
  const std::string saved = "{\"applicationSettings\":{\"A\":\"B\"}}";
  ClientSettingsOptions options;
  options.fetch = true;
  options.cache_file = temporary.path() / "settings.json";
  options.cancel = &cancel;
  WriteFile(options.cache_file, saved);

  std::future<ClientSettingsResult> fetch = std::async(
      std::launch::async,
      [&] { return ClientSettingsService(http).Resolve(options); });
  EXPECT_TRUE(CancelLateClientSettings(fetch, cancel,
                                       std::chrono::milliseconds(10)));
  const ClientSettingsResult result = fetch.get();
  EXPECT_EQ(result.source, ClientSettingsSource::kCache);
  EXPECT_EQ(result.json, saved);
  EXPECT_EQ(result.error, "cancelled");
}

TEST(ClientSettingsServiceTest, LeavesAFinishedDownloadAlone) {
  std::promise<ClientSettingsResult> done;
  done.set_value({});
  std::atomic<bool> cancel{false};
  EXPECT_FALSE(CancelLateClientSettings(done.get_future(), cancel,
                                        std::chrono::milliseconds(10)));
  EXPECT_FALSE(cancel.load());
}

TEST(ClientSettingsServiceTest, ExplicitJsonHasHighestPrecedence) {
  FakeHttpClient http;
  ClientSettingsService service(http);
  ClientSettingsOptions options;
  options.explicit_json = "{\"applicationSettings\":{\"A\":\"B\"}}";
  options.fetch = true;
  options.auto_update = true;

  const ClientSettingsResult result = service.Resolve(options);

  EXPECT_EQ(result.source, ClientSettingsSource::kExplicitJson);
  EXPECT_EQ(result.json, options.explicit_json);
  EXPECT_TRUE(result.valid_json);
  EXPECT_EQ(http.requests, 0);
}

TEST(ClientSettingsServiceTest, UsesSafeOfflineDefaults) {
  FakeHttpClient http;
  ClientSettingsService service(http);
  ClientSettingsOptions options;
  options.sober_mode = true;
  options.fetch = false;

  const ClientSettingsResult result = service.Resolve(options);

  EXPECT_EQ(result.source, ClientSettingsSource::kSafeDefaults);
  EXPECT_TRUE(result.valid_json);
  EXPECT_EQ(http.requests, 0);
}

TEST(ClientSettingsServiceTest, DownloadsAndAtomicallyCachesValidJson) {
  TemporaryDirectory temporary;
  ASSERT_FALSE(temporary.path().empty());
  FakeHttpClient http;
  http.response = {true, 200, "{\"applicationSettings\":{\"Flag\":true}}", {}};
  ClientSettingsService service(http);
  ClientSettingsOptions options;
  options.sober_mode = false;
  options.fetch = true;
  options.auto_update = true;
  options.cache_file = temporary.path() / "nested/settings.json";

  const ClientSettingsResult result = service.Resolve(options);

  EXPECT_EQ(result.source, ClientSettingsSource::kDownloaded);
  EXPECT_TRUE(result.cache_updated);
  EXPECT_EQ(ReadFile(options.cache_file), http.response.body);
  EXPECT_EQ(http.requests, 1);
}

TEST(ClientSettingsServiceTest, RetainsCacheOnInvalidDownload) {
  TemporaryDirectory temporary;
  ASSERT_FALSE(temporary.path().empty());
  const std::filesystem::path cache = temporary.path() / "settings.json";
  const std::string cached_json = "{\"applicationSettings\":{\"Old\":1}}";
  WriteFile(cache, cached_json);

  FakeHttpClient http;
  http.response = {true, 200, "not-json", {}};
  ClientSettingsService service(http);
  ClientSettingsOptions options;
  options.sober_mode = false;
  options.fetch = true;
  options.auto_update = true;
  options.cache_file = cache;

  const ClientSettingsResult result = service.Resolve(options);

  EXPECT_EQ(result.source, ClientSettingsSource::kCache);
  EXPECT_EQ(result.json, cached_json);
  EXPECT_FALSE(result.error.empty());
  EXPECT_EQ(ReadFile(cache), cached_json);
}

TEST(ClientSettingsServiceTest, UsesCacheWhenNetworkIsUnavailable) {
  TemporaryDirectory temporary;
  ASSERT_FALSE(temporary.path().empty());
  const std::filesystem::path cache = temporary.path() / "settings.json";
  const std::string cached_json = "{\"applicationSettings\":{}}";
  WriteFile(cache, cached_json);

  FakeHttpClient http;
  http.response = {false, 0, "", "offline"};
  ClientSettingsService service(http);
  ClientSettingsOptions options;
  options.sober_mode = false;
  options.fetch = true;
  options.auto_update = true;
  options.cache_file = cache;

  const ClientSettingsResult result = service.Resolve(options);

  EXPECT_EQ(result.source, ClientSettingsSource::kCache);
  EXPECT_EQ(result.json, cached_json);
  EXPECT_EQ(result.error, "offline");
}

class ClientSettingsRevalidationTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_FALSE(temporary_.path().empty());
    options_.sober_mode = false;
    options_.fetch = true;
    options_.cache_file = temporary_.path() / "settings.json";
    http_.response = {
        true, 200, kFlags, {}, {"last-modified: " + kDate, kSignature}};
    ASSERT_EQ(service_.Resolve(options_).source,
              ClientSettingsSource::kDownloaded);
    ASSERT_EQ(AskedSince(), "");
  }

  // The date the last request sent, or empty when it asked for everything.
  std::string AskedSince() const {
    const std::string prefix = "If-Modified-Since: ";
    for (const std::string& header : http_.last_request.headers) {
      if (header.rfind(prefix, 0) == 0) return header.substr(prefix.size());
    }
    return {};
  }

  const std::string kFlags = "{\"applicationSettings\":{\"Flag\":\"1\"}}";
  const std::string kDate = "Sat, 19 Dec 2026 07:02:42 GMT";
  const std::string kSignature = "x-signature-ed25519: first==";
  TemporaryDirectory temporary_;
  FakeHttpClient http_;
  ClientSettingsService service_{http_};
  ClientSettingsOptions options_;
};

TEST_F(ClientSettingsRevalidationTest, KeepsTheCacheWhenNothingChanged) {
  http_.response = {true, 304, {}, {}, {kSignature}};

  const ClientSettingsResult result = service_.Resolve(options_);

  EXPECT_EQ(AskedSince(), kDate);
  EXPECT_EQ(result.source, ClientSettingsSource::kNotModified);
  EXPECT_EQ(result.json, kFlags);
  EXPECT_TRUE(result.valid_json);
  EXPECT_FALSE(result.cache_updated);
  EXPECT_TRUE(result.error.empty());
}

// The server answers 304 for any date at or after its own, so flags rolled
// back to an older file look unchanged. Only their signature differs.
TEST_F(ClientSettingsRevalidationTest, TakesFlagsRolledBackToAnOlderFile) {
  const std::string older = "{\"applicationSettings\":{\"Flag\":\"0\"}}";
  const std::string older_date = "Fri, 18 Dec 2026 07:00:00 GMT";
  const std::string older_signature = "x-signature-ed25519: older==";
  http_.dated_response = {true, 304, {}, {}, {older_signature}};
  http_.response = {
      true, 200, older, {}, {"last-modified: " + older_date, older_signature}};

  const ClientSettingsResult rolled_back = service_.Resolve(options_);

  EXPECT_EQ(rolled_back.source, ClientSettingsSource::kDownloaded);
  EXPECT_EQ(rolled_back.json, older);
  EXPECT_EQ(ReadFile(options_.cache_file), older);
  EXPECT_EQ(service_.Resolve(options_).source,
            ClientSettingsSource::kNotModified);
  EXPECT_EQ(AskedSince(), older_date);
}

// Roblox's Akamai edge leaves the signature out of a 304 and sends the date.
TEST_F(ClientSettingsRevalidationTest, ComparesTheDateWhenUnsigned) {
  http_.dated_response = {true, 304, {}, {}, {"Last-Modified: " + kDate}};
  EXPECT_EQ(service_.Resolve(options_).source,
            ClientSettingsSource::kNotModified);

  http_.dated_response->headers = {
      "Last-Modified: Fri, 18 Dec 2026 07:00:00 GMT"};
  EXPECT_EQ(service_.Resolve(options_).source,
            ClientSettingsSource::kDownloaded);
}

TEST_F(ClientSettingsRevalidationTest, DownloadsWhenNotModifiedNamesNoFile) {
  http_.dated_response = {true, 304, {}, {}};

  const ClientSettingsResult result = service_.Resolve(options_);

  EXPECT_EQ(result.source, ClientSettingsSource::kDownloaded);
  EXPECT_EQ(result.json, kFlags);
}

TEST_F(ClientSettingsRevalidationTest, TakesChangedFlagsAndTheirDate) {
  const std::string changed = "{\"applicationSettings\":{\"Flag\":\"22\"}}";
  const std::string changed_date = "Sun, 20 Dec 2026 10:00:00 GMT";
  http_.response = {true,
                    200,
                    changed,
                    {},
                    {"Last-Modified: " + changed_date,
                     "X-Signature-Ed25519: second=="}};

  const ClientSettingsResult result = service_.Resolve(options_);

  EXPECT_EQ(result.source, ClientSettingsSource::kDownloaded);
  EXPECT_TRUE(result.cache_updated);
  EXPECT_EQ(result.json, changed);
  (void)service_.Resolve(options_);
  EXPECT_EQ(AskedSince(), changed_date);
}

TEST_F(ClientSettingsRevalidationTest, DownloadsAgainAfterTheCacheWasEdited) {
  WriteFile(options_.cache_file, "{\"applicationSettings\":{\"Mine\":\"yes\"}}");

  const ClientSettingsResult result = service_.Resolve(options_);

  EXPECT_EQ(AskedSince(), "");
  EXPECT_EQ(result.json, kFlags);
  EXPECT_EQ(ReadFile(options_.cache_file), kFlags);
}

TEST_F(ClientSettingsRevalidationTest, DownloadsAgainAfterTheCacheWasDeleted) {
  std::filesystem::remove(options_.cache_file);

  EXPECT_EQ(service_.Resolve(options_).json, kFlags);
  EXPECT_EQ(AskedSince(), "");
}

TEST_F(ClientSettingsRevalidationTest, DownloadsAgainFromAnotherUrl) {
  options_.url = "https://example.invalid/flags";

  (void)service_.Resolve(options_);

  EXPECT_EQ(AskedSince(), "");
}

TEST(ClientSettingsServiceTest, IgnoresNotModifiedItDidNotAskFor) {
  TemporaryDirectory temporary;
  ASSERT_FALSE(temporary.path().empty());
  FakeHttpClient http;
  http.response = {true, 304, {}, {}};
  ClientSettingsService service(http);
  ClientSettingsOptions options;
  options.fetch = true;
  options.cache_file = temporary.path() / "settings.json";

  const ClientSettingsResult result = service.Resolve(options);

  EXPECT_EQ(result.source, ClientSettingsSource::kEmptyDefaults);
  EXPECT_FALSE(result.error.empty());
}

TEST(ClientSettingsOptionsTest, DefaultsMatchAnUnsetEnvironment) {
  const ClientSettingsOptions options =
      ClientSettingsOptionsFromEnvironment(FakeEnvironment{}, "/cache");

  EXPECT_TRUE(options.explicit_json.empty());
  EXPECT_TRUE(options.explicit_file.empty());
  EXPECT_FALSE(options.use_bundled);
  EXPECT_TRUE(options.sober_mode);
  EXPECT_FALSE(options.fetch);
  EXPECT_TRUE(options.auto_update);
  EXPECT_EQ(options.application, "GoogleAndroidApp");
  EXPECT_TRUE(options.url.empty());
  EXPECT_EQ(options.cache_file, "/cache/clientsettings/GoogleAndroidApp.json");
}

TEST(ClientSettingsOptionsTest, ReadsEveryVariable) {
  FakeEnvironment environment;
  environment.values = {{"MOCKTAIL_CLIENT_SETTINGS_JSON", "{}"},
                        {"MOCKTAIL_CLIENT_SETTINGS_JSON_FILE", "/flags.json"},
                        {"MOCKTAIL_USE_BUNDLED_CLIENT_SETTINGS", "1"},
                        {"MOCKTAIL_SOBER_MODE", "0"},
                        {"MOCKTAIL_FETCH_CLIENT_SETTINGS", "1"},
                        {"MOCKTAIL_CLIENT_SETTINGS_AUTO_UPDATE", "0"},
                        {"MOCKTAIL_CLIENT_SETTINGS_APP", "OtherApp"},
                        {"MOCKTAIL_CLIENT_SETTINGS_URL", "https://x.invalid"}};

  ClientSettingsOptions options =
      ClientSettingsOptionsFromEnvironment(environment, "/cache");

  EXPECT_EQ(options.explicit_json, "{}");
  EXPECT_EQ(options.explicit_file, "/flags.json");
  EXPECT_TRUE(options.use_bundled);
  EXPECT_FALSE(options.sober_mode);
  EXPECT_TRUE(options.fetch);
  EXPECT_FALSE(options.auto_update);
  EXPECT_EQ(options.url, "https://x.invalid");
  EXPECT_EQ(options.cache_file, "/cache/clientsettings/OtherApp.json");

  environment.values["MOCKTAIL_CLIENT_SETTINGS_CACHE_FILE"] = "/mine.json";
  options = ClientSettingsOptionsFromEnvironment(environment, "/cache");
  EXPECT_EQ(options.cache_file, "/mine.json");
}

}  // namespace
}  // namespace services
}  // namespace mocktail
