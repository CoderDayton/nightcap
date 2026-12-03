#ifndef NIGHTCAP_PLUGINS_WIRE_H_
#define NIGHTCAP_PLUGINS_WIRE_H_

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <variant>

#include <nlohmann/json.hpp>

#include "plugins/capability.h"

// Frames: a 4-byte little-endian length, then that many bytes of JSON.
namespace nightcap::plugins {

// Fits a 4 MiB file or response once base64-encoded.
inline constexpr std::size_t kMaxFrameBytes = 8 * 1024 * 1024;
inline constexpr std::size_t kMaxEventPayloadBytes = 16 * 1024;

struct Request {
  std::uint32_t id = 0;
  std::string plugin;
  std::string method;
  nlohmann::json params = nlohmann::json::object();
};

enum class ResponseStatus { kOk, kDenied, kError };

struct Response {
  std::uint32_t id = 0;
  std::string plugin;
  ResponseStatus status = ResponseStatus::kOk;
  nlohmann::json result;
  std::optional<Capability> capability;
  std::string message;
};

struct Event {
  std::string plugin;
  std::string event;
  // Counts per plugin, so a plugin can see that it missed events.
  std::uint64_t sequence = 0;
  nlohmann::json payload;
};

// The helper never reads plugin files: the game sends the source of every
// module, keyed by its path inside the plugin folder.
struct Start {
  std::string plugin;
  std::string entry;
  std::map<std::string, std::string> modules;
  std::uint64_t memory_limit_bytes = 0;
  std::uint32_t run_limit_ms = 0;
  std::string edition;
  std::string version;
  // Dev mode shows console.debug.
  bool dev = false;
  // The plugin's preferences, complete and valid.
  nlohmann::json prefs = nlohmann::json::object();
};

struct Stop {
  std::string plugin;
};

struct Started {
  std::string plugin;
  // The runtime's memory once the entry module has run.
  std::uint64_t memory_bytes = 0;
};

enum class ExitReason { kStopped, kError, kMemoryLimit, kRunLimit, kCpuLimit };

struct Exited {
  std::string plugin;
  ExitReason reason = ExitReason::kStopped;
  std::string detail;
};

enum class ConsoleLevel { kLog, kWarn, kError };

inline constexpr std::size_t kMaxConsoleLineBytes = 4096;

struct Console {
  std::string plugin;
  ConsoleLevel level = ConsoleLevel::kLog;
  std::string text;
};

using Message = std::variant<Request, Response, Event, Start, Stop, Started,
                             Exited, Console>;

std::string_view ExitReasonName(ExitReason reason);

// The whole frame, length prefix included. Empty when the message is too big.
std::string EncodeFrame(const Message& message);

std::optional<Message> DecodeMessage(std::string_view json, std::string* error);

class FrameReader {
 public:
  void Append(const char* data, std::size_t size);
  std::optional<std::string> Next();
  // Set when a frame claims more than kMaxFrameBytes. Nothing more is read.
  bool failed() const { return failed_; }

 private:
  std::string buffer_;
  std::size_t offset_ = 0;
  bool failed_ = false;
};

}

#endif
