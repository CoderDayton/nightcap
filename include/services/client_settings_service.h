#ifndef MOCKTAIL_SERVICES_CLIENT_SETTINGS_SERVICE_H_
#define MOCKTAIL_SERVICES_CLIENT_SETTINGS_SERVICE_H_

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <future>
#include <string>
#include <string_view>

#include "runtime/environment.h"
#include "services/http_client.h"

namespace mocktail {
namespace services {

enum class ClientSettingsSource {
  kExplicitJson,
  kExplicitFile,
  kBundledFile,
  kSafeDefaults,
  kDownloaded,
  // The server confirmed the cached flags are current.
  kNotModified,
  kCache,
  kEmptyDefaults,
};

struct ClientSettingsOptions {
  std::string explicit_json;
  std::filesystem::path explicit_file;
  std::filesystem::path bundled_file = "rbx_bin/client_settings_android.json";
  std::filesystem::path cache_file;
  std::string application = "GoogleAndroidApp";
  std::string url;
  bool use_bundled = false;
  bool sober_mode = true;
  bool fetch = false;
  bool auto_update = true;
  // Abandons the download once set. Must outlive the Resolve() call.
  const std::atomic<bool>* cancel = nullptr;
};

ClientSettingsOptions ClientSettingsOptionsFromEnvironment(
    const runtime::Environment& environment,
    const std::filesystem::path& cache_root);

struct ClientSettingsResult {
  std::string json;
  ClientSettingsSource source = ClientSettingsSource::kEmptyDefaults;
  bool valid_json = false;
  bool cache_updated = false;
  std::string error;
};

// How long a start waits for the settings download before dropping it.
inline constexpr std::chrono::seconds kNightcapSettingsWait{25};

// Waits for a Resolve() running on another thread. Past `limit` it sets
// `cancel`, the flag that call watches, and returns true.
bool CancelLateClientSettings(const std::future<ClientSettingsResult>& fetch,
                              std::atomic<bool>& cancel,
                              std::chrono::milliseconds limit);

struct FflagsMergeResult {
  std::string json;
  bool loaded = false;
  std::size_t count = 0;
  std::string error;
};

// Loads a flat, optional fflags JSON file underneath caller-provided values.
// count is the number of file entries added after caller values take
// precedence.
FflagsMergeResult LoadAndMergeFflagsFile(const std::filesystem::path& path,
                                         std::string_view base_json);

class ClientSettingsService {
 public:
  explicit ClientSettingsService(HttpClient& http_client)
      : http_client_(http_client) {}

  ClientSettingsResult Resolve(const ClientSettingsOptions& options);

  static std::string SafeDefaultsJson();
  static std::string DefaultUrl(const std::string& application);
  static bool IsValidJson(const std::string& content);

 private:
  HttpClient& http_client_;
};

}  // namespace services
}  // namespace mocktail

#endif  // MOCKTAIL_SERVICES_CLIENT_SETTINGS_SERVICE_H_
