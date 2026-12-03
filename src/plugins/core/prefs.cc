#include "plugins/prefs.h"

#include <set>

namespace nightcap::plugins {
namespace {

constexpr std::size_t kMaxKeyLength = 64;
constexpr std::size_t kMaxTitleLength = 80;
constexpr std::size_t kMaxDescriptionLength = 300;
constexpr std::size_t kMaxGroupLength = 40;
constexpr std::size_t kMaxOptions = 64;

bool IsKey(const std::string& key) {
  if (key.empty() || key.size() > kMaxKeyLength) return false;
  for (const char c : key) {
    const bool ok = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
                    c == '_' || c == '-' || c == '.';
    if (!ok) return false;
  }
  return true;
}

// Drawn as plain text: no control characters.
bool IsPlain(const std::string& text) {
  for (const unsigned char c : text) {
    if (c < 0x20 || c == 0x7f) return false;
  }
  return true;
}

std::string Name(const std::string& key) { return "preference \"" + key + "\""; }

bool ReadText(const nlohmann::json& in, const char* name, std::size_t limit,
              bool required, std::string* out, const std::string& key,
              std::string* error) {
  const auto found = in.find(name);
  if (found == in.end()) {
    if (!required) return true;
    *error = Name(key) + " needs a \"" + name + "\"";
    return false;
  }
  if (!found->is_string() || found->get_ref<const std::string&>().size() > limit ||
      !IsPlain(found->get_ref<const std::string&>())) {
    *error = Name(key) + ": \"" + name + "\" must be plain text of at most " +
             std::to_string(limit) + " characters";
    return false;
  }
  *out = found->get<std::string>();
  return true;
}

bool ReadInt(const nlohmann::json& in, const char* name, std::int64_t* out,
             const std::string& key, std::string* error) {
  const auto found = in.find(name);
  if (found == in.end()) return true;
  if (!found->is_number_integer()) {
    *error = Name(key) + ": \"" + name + "\" must be a whole number";
    return false;
  }
  *out = found->get<std::int64_t>();
  return true;
}

bool ParseField(const nlohmann::json& in, PrefField* field, std::string* error) {
  if (!in.is_object()) {
    *error = "every preference must be an object";
    return false;
  }
  const auto key = in.find("key");
  if (key == in.end() || !key->is_string() ||
      !IsKey(key->get_ref<const std::string&>())) {
    *error = "a preference \"key\" must be 1 to 64 lowercase letters, digits, "
             "\"_\", \"-\" or \".\"";
    if (key != in.end() && key->is_string()) {
      *error += "; got \"" + key->get<std::string>() + "\"";
    }
    return false;
  }
  field->key = key->get<std::string>();
  const auto type = in.find("type");
  const std::string type_name =
      type != in.end() && type->is_string() ? type->get<std::string>() : "";
  if (type_name == "bool") {
    field->type = PrefType::kBool;
  } else if (type_name == "int") {
    field->type = PrefType::kInt;
  } else if (type_name == "choice") {
    field->type = PrefType::kChoice;
  } else if (type_name == "text") {
    field->type = PrefType::kText;
  } else {
    *error = Name(field->key) +
             ": \"type\" must be \"bool\", \"int\", \"choice\" or \"text\"";
    return false;
  }
  if (!ReadText(in, "title", kMaxTitleLength, true, &field->title, field->key,
                error) ||
      !ReadText(in, "description", kMaxDescriptionLength, false,
                &field->description, field->key, error) ||
      !ReadText(in, "group", kMaxGroupLength, false, &field->group, field->key,
                error)) {
    return false;
  }
  if (field->title.empty()) {
    *error = Name(field->key) + ": \"title\" must not be empty";
    return false;
  }
  if (field->type == PrefType::kInt) {
    if (!ReadInt(in, "minimum", &field->minimum, field->key, error) ||
        !ReadInt(in, "maximum", &field->maximum, field->key, error) ||
        !ReadInt(in, "step", &field->step, field->key, error)) {
      return false;
    }
    if (field->minimum > field->maximum) {
      *error = Name(field->key) + ": \"minimum\" is above \"maximum\"";
      return false;
    }
    if (field->step <= 0) {
      *error = Name(field->key) + ": \"step\" must be above 0";
      return false;
    }
  } else if (field->type == PrefType::kChoice) {
    const auto options = in.find("options");
    if (options == in.end() || !options->is_array() || options->empty() ||
        options->size() > kMaxOptions) {
      *error = Name(field->key) + ": \"options\" must list 1 to 64 choices";
      return false;
    }
    std::set<std::string> values;
    for (const auto& option : *options) {
      std::string value;
      std::string label;
      if (!option.is_object() ||
          !ReadText(option, "value", kMaxKeyLength, true, &value, field->key,
                    error) ||
          !ReadText(option, "label", kMaxTitleLength, true, &label, field->key,
                    error)) {
        if (error->empty() || !option.is_object()) {
          *error = Name(field->key) +
                   ": each of \"options\" needs a \"value\" and a \"label\"";
        }
        return false;
      }
      if (!values.insert(value).second) {
        *error = Name(field->key) + ": \"options\" lists \"" + value + "\" twice";
        return false;
      }
      field->options.emplace_back(std::move(value), std::move(label));
    }
  } else if (field->type == PrefType::kText) {
    std::int64_t max_length = static_cast<std::int64_t>(field->max_length);
    if (!ReadInt(in, "maxLength", &max_length, field->key, error)) return false;
    if (max_length < 1 ||
        max_length > static_cast<std::int64_t>(kMaxPrefTextLength)) {
      *error = Name(field->key) + ": \"maxLength\" must be 1 to 4096";
      return false;
    }
    field->max_length = static_cast<std::size_t>(max_length);
  }
  const auto default_value = in.find("default");
  if (default_value == in.end()) {
    *error = Name(field->key) + " needs a \"default\"";
    return false;
  }
  field->default_value = *default_value;
  if (!FitsPreference(*field, field->default_value)) {
    *error = Name(field->key) + ": \"default\" does not fit its own declaration";
    return false;
  }
  return true;
}

}

bool FitsPreference(const PrefField& field, const nlohmann::json& value) {
  switch (field.type) {
    case PrefType::kBool:
      return value.is_boolean();
    case PrefType::kInt: {
      if (!value.is_number_integer()) return false;
      if (value.is_number_unsigned() &&
          value.get<std::uint64_t>() > static_cast<std::uint64_t>(INT64_MAX)) {
        return false;
      }
      const std::int64_t number = value.get<std::int64_t>();
      if (number < field.minimum || number > field.maximum) return false;
      if (field.step == 1) return true;
      if (field.minimum == INT64_MIN) return number % field.step == 0;
      // number >= minimum, so the distance fits unsigned.
      const std::uint64_t distance = static_cast<std::uint64_t>(number) -
                                     static_cast<std::uint64_t>(field.minimum);
      return distance % static_cast<std::uint64_t>(field.step) == 0;
    }
    case PrefType::kChoice:
      if (!value.is_string()) return false;
      for (const auto& [option, label] : field.options) {
        if (option == value.get_ref<const std::string&>()) return true;
      }
      return false;
    case PrefType::kText:
      return value.is_string() &&
             value.get_ref<const std::string&>().size() <= field.max_length &&
             IsPlain(value.get_ref<const std::string&>());
  }
  return false;
}

bool ParsePreferences(const nlohmann::json& declared,
                      std::vector<PrefField>* fields, std::string* error) {
  fields->clear();
  if (!declared.is_array()) {
    *error = "\"preferences\" must be an array";
    return false;
  }
  if (declared.size() > kMaxPrefFields) {
    *error = "\"preferences\" declares " + std::to_string(declared.size()) +
             " fields; the limit is 64";
    return false;
  }
  std::set<std::string> keys;
  for (const auto& item : declared) {
    PrefField field;
    error->clear();
    if (!ParseField(item, &field, error)) return false;
    if (!keys.insert(field.key).second) {
      *error = "\"preferences\" declares \"" + field.key + "\" twice";
      return false;
    }
    fields->push_back(std::move(field));
  }
  return true;
}

nlohmann::json ResolvePreferences(const std::vector<PrefField>& fields,
                                  const nlohmann::json& stored,
                                  std::vector<std::string>* fallbacks) {
  nlohmann::json resolved = nlohmann::json::object();
  for (const PrefField& field : fields) {
    const auto found =
        stored.is_object() ? stored.find(field.key) : stored.end();
    if (stored.is_object() && found != stored.end()) {
      if (FitsPreference(field, *found)) {
        resolved[field.key] = *found;
        continue;
      }
      if (fallbacks) fallbacks->push_back(field.key);
    }
    resolved[field.key] = field.default_value;
  }
  return resolved;
}

}
