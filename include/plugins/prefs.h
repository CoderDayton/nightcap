#ifndef NIGHTCAP_PLUGINS_PREFS_H_
#define NIGHTCAP_PLUGINS_PREFS_H_

#include <cstdint>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

namespace nightcap::plugins {

inline constexpr std::size_t kMaxPrefFields = 64;
inline constexpr std::size_t kMaxPrefTextLength = 4096;

enum class PrefType { kBool, kInt, kChoice, kText };

struct PrefField {
  std::string key;
  PrefType type = PrefType::kBool;
  std::string title;
  std::string description;
  std::string group;
  nlohmann::json default_value;
  std::int64_t minimum = INT64_MIN;
  std::int64_t maximum = INT64_MAX;
  std::int64_t step = 1;
  // kChoice: value and label of each option.
  std::vector<std::pair<std::string, std::string>> options;
  std::size_t max_length = 256;
};

// Checks a "preferences" array. On failure `error` names the field.
bool ParsePreferences(const nlohmann::json& declared,
                      std::vector<PrefField>* fields, std::string* error);

bool FitsPreference(const PrefField& field, const nlohmann::json& value);

// Every field, with the stored value where it still fits and the default
// otherwise. `fallbacks` gets the keys whose stored value did not fit.
nlohmann::json ResolvePreferences(const std::vector<PrefField>& fields,
                                  const nlohmann::json& stored,
                                  std::vector<std::string>* fallbacks);

}

#endif
