#ifndef NIGHTCAP_PLUGINS_WIRE_H_
#define NIGHTCAP_PLUGINS_WIRE_H_

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <variant>

#include <nlohmann/json.hpp>

#include "plugins/capability.h"

// Frames: a 4-byte little-endian length, then that many bytes of JSON.
namespace nightcap::plugins {

inline constexpr std::size_t kMaxFrameBytes = 1024 * 1024 + 64 * 1024;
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

using Message = std::variant<Request, Response, Event>;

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
