#ifndef MOCKTAIL_RUNTIME_CA_BUNDLE_CLIENT_SETTINGS_H_
#define MOCKTAIL_RUNTIME_CA_BUNDLE_CLIENT_SETTINGS_H_

#include <string>
#include <string_view>

namespace mocktail::runtime {

// Adds the flag that makes Roblox read network.ca_bundle in place of its
// built-in CAs, unless `base_json` already sets it.
bool MergeCaBundleClientSettingsOverrides(std::string_view base_json,
                                          std::string* merged_json,
                                          std::string* error);

}  // namespace mocktail::runtime

#endif
