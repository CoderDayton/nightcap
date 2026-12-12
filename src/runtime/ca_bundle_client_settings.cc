#include "runtime/ca_bundle_client_settings.h"

#include <nlohmann/json.hpp>

namespace mocktail::runtime {

bool MergeCaBundleClientSettingsOverrides(std::string_view base_json,
                                          std::string* merged_json,
                                          std::string* error) {
  nlohmann::json overrides = nlohmann::json::parse(
      base_json.empty() ? std::string_view("{}") : base_json, nullptr, false,
      true);
  if (overrides.is_discarded() || !overrides.is_object()) {
    *error = "client-settings overrides must be a JSON object";
    return false;
  }
  overrides.emplace("DFFlagHttpUseEmbeddedCaCerts", "False");
  *merged_json = overrides.dump();
  return true;
}

}  // namespace mocktail::runtime
