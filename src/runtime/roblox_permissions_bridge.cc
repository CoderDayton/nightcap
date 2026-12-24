#include "runtime/roblox_permissions_bridge.h"

#include <nlohmann/json.hpp>

#include "runtime/message_bus_json.h"

namespace mocktail {
namespace runtime {
namespace {
constexpr std::size_t kMaximumFeatures = 64;
constexpr char kMicrophone[] = "MICROPHONE_ACCESS";
constexpr char kLocalNetwork[] = "LOCAL_NETWORK";

struct Response {
  nlohmann::json body;
  jint code = 0;
  const char* outcome = "DENIED";
};

Response Answer(JNIEnv* env, jstring message, std::size_t method,
                bool microphone_enabled) {
  const bool support = method == 0;
  const bool upsell = method >= 3;
  Response rejected{
      support  ? nlohmann::json{{"permissions", nlohmann::json::array()}}
      : upsell ? nlohmann::json{{"upsellStatus", "HIDE"},
                                {"hiddenUpsellPermissions", {kMicrophone}}}
               : nlohmann::json{{"status", "DENIED"},
                                {"missingPermissions", {kMicrophone}}},
      13, "invalid_request"};
  const auto request = ParseJsonMessage(env, message);
  if (!request)
    return rejected;
  if (support) {
    return {{{"permissions", {kMicrophone, kLocalNetwork}}}, 0, "supported"};
  }
  const auto features = request->find("permissions");
  if (features == request->end() || !features->is_array() ||
      features->size() > kMaximumFeatures) {
    return rejected;
  }
  auto missing = nlohmann::json::array();
  for (const auto& feature : *features) {
    if (!feature.is_string())
      return rejected;
    const auto& name = feature.get_ref<const std::string&>();
    if (name.empty() || name.size() > 128 ||
        name.find_first_of("\r\n\t") != std::string::npos ||
        name.find('\0') != std::string::npos) {
      return rejected;
    }
    // The APK maps LOCAL_NETWORK to no Android runtime permissions. The
    // existing host network implementation remains subject to OS policy.
    if (name != kLocalNetwork && (name != kMicrophone || !microphone_enabled)) {
      missing.push_back(name);
    }
  }
  if (upsell) {
    // The host has no Android runtime-permission dialog. Do not invite a UI
    // request that cannot grant access, especially for camera/contacts.
    return {{{"upsellStatus", "HIDE"}, {"hiddenUpsellPermissions", *features}},
            0,
            "HIDE"};
  }
  const char* status = missing.empty() ? "AUTHORIZED" : "DENIED";
  return {{{"status", status}, {"missingPermissions", std::move(missing)}},
          0,
          status};
}

}  // namespace

std::unique_ptr<RobloxMessageBusRequestBridge> MakeRobloxPermissionsBridge(
    JniEnvironmentProvider environment,
    RobloxPermissionsMessageBusSymbols symbols,
    RobloxPermissionsMessageBusObjects objects, bool microphone_enabled) {
  return std::make_unique<RobloxMessageBusRequestBridge>(
      environment, symbols, objects, "PermissionsProtocol",
      std::vector<std::string>{"SupportsPermissions", "HasPermissions",
                               "PermissionsRequest",
                               "ShouldShowPermissionUpsell",
                               "ShouldShowRequestPermissionRationale"},
      [microphone_enabled](JNIEnv* env, jstring message, std::size_t method) {
        auto response = Answer(env, message, method, microphone_enabled);
        return RobloxMessageBusReply{response.body.dump(), response.code,
                                     response.outcome};
      });
}
}  // namespace runtime
}  // namespace mocktail
