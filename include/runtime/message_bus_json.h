#ifndef MOCKTAIL_RUNTIME_MESSAGE_BUS_JSON_H_
#define MOCKTAIL_RUNTIME_MESSAGE_BUS_JSON_H_

#include <jni.h>

#include <cstddef>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>

namespace mocktail {
namespace runtime {

inline bool HasBoundedDepth(const std::string& json) {
  int depth = 0;
  bool quoted = false;
  bool escaped = false;
  for (const char ch : json) {
    if (quoted) {
      if (escaped)
        escaped = false;
      else if (ch == '\\')
        escaped = true;
      else if (ch == '"')
        quoted = false;
    } else if (ch == '"') {
      quoted = true;
    } else if (ch == '{' || ch == '[') {
      if (++depth > 8)
        return false;
    } else if (ch == '}' || ch == ']') {
      --depth;
    }
  }
  return true;
}

// A MessageBus request payload as a JSON object, bounded to 64 KiB and eight
// levels of nesting.
inline std::optional<nlohmann::json> ParseJsonMessage(JNIEnv* env,
                                                      jstring message) {
  constexpr std::size_t kMaximumJsonBytes = 64 * 1024;
  if (!message)
    return std::nullopt;
  const jsize size = env->GetStringUTFLength(message);
  if (size <= 0 || static_cast<std::size_t>(size) > kMaximumJsonBytes)
    return std::nullopt;
  const char* bytes = env->GetStringUTFChars(message, nullptr);
  if (!bytes)
    return std::nullopt;
  const std::string owned(bytes, static_cast<std::size_t>(size));
  env->ReleaseStringUTFChars(message, bytes);
  if (!HasBoundedDepth(owned))
    return std::nullopt;
  auto parsed = nlohmann::json::parse(owned, nullptr, false);
  if (parsed.is_discarded() || !parsed.is_object())
    return std::nullopt;
  return parsed;
}

}  // namespace runtime
}  // namespace mocktail

#endif  // MOCKTAIL_RUNTIME_MESSAGE_BUS_JSON_H_
