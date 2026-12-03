#include "plugins/wire.h"

#include <limits>

#include "plugins/manifest.h"

namespace nightcap::plugins {
namespace {

// A plugin can put invalid UTF-8 in a string; with exceptions off a plain
// dump() would abort the process.
std::string Dump(const nlohmann::json& value) {
  return value.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
}

std::string_view StatusName(ResponseStatus status) {
  switch (status) {
    case ResponseStatus::kOk: return "ok";
    case ResponseStatus::kDenied: return "denied";
    case ResponseStatus::kError: return "error";
  }
  return "error";
}

nlohmann::json ToJson(const Request& request) {
  return {{"type", "request"},
          {"id", request.id},
          {"plugin", request.plugin},
          {"method", request.method},
          {"params", request.params}};
}

nlohmann::json ToJson(const Response& response) {
  nlohmann::json out = {{"type", "response"},
                        {"id", response.id},
                        {"plugin", response.plugin},
                        {"status", StatusName(response.status)}};
  if (!response.result.is_null()) out["result"] = response.result;
  if (response.capability) {
    out["capability"] = std::string(Describe(*response.capability).name);
  }
  if (!response.message.empty()) out["message"] = response.message;
  return out;
}

nlohmann::json ToJson(const Event& event) {
  return {{"type", "event"},
          {"plugin", event.plugin},
          {"event", event.event},
          {"seq", event.sequence},
          {"payload", event.payload}};
}

bool Fail(std::string* error, std::string message) {
  *error = std::move(message);
  return false;
}

bool ReadString(const nlohmann::json& object, const char* key, std::string* out,
                std::string* error) {
  const auto found = object.find(key);
  if (found == object.end() || !found->is_string()) {
    return Fail(error, std::string("\"") + key + "\" must be a string");
  }
  *out = found->get<std::string>();
  return true;
}

bool ReadPlugin(const nlohmann::json& object, std::string* out,
                std::string* error) {
  if (!ReadString(object, "plugin", out, error)) return false;
  if (!IsValidPluginId(*out)) return Fail(error, "\"plugin\" is not a plugin id");
  return true;
}

bool ReadUnsigned(const nlohmann::json& object, const char* key,
                  std::uint64_t limit, std::uint64_t* out, std::string* error) {
  const auto found = object.find(key);
  if (found == object.end() || !found->is_number_unsigned() ||
      found->get<std::uint64_t>() > limit) {
    return Fail(error, std::string("\"") + key + "\" must be a whole number from 0");
  }
  *out = found->get<std::uint64_t>();
  return true;
}

std::optional<Message> DecodeRequest(const nlohmann::json& in,
                                     std::string* error) {
  Request request;
  std::uint64_t id = 0;
  if (!ReadUnsigned(in, "id", std::numeric_limits<std::uint32_t>::max(), &id,
                    error) ||
      !ReadPlugin(in, &request.plugin, error) ||
      !ReadString(in, "method", &request.method, error)) {
    return std::nullopt;
  }
  request.id = static_cast<std::uint32_t>(id);
  if (const auto params = in.find("params"); params != in.end()) {
    if (!params->is_object()) {
      Fail(error, "\"params\" must be an object");
      return std::nullopt;
    }
    request.params = *params;
  }
  return request;
}

std::optional<Message> DecodeResponse(const nlohmann::json& in,
                                      std::string* error) {
  Response response;
  std::uint64_t id = 0;
  std::string status;
  if (!ReadUnsigned(in, "id", std::numeric_limits<std::uint32_t>::max(), &id,
                    error) ||
      !ReadPlugin(in, &response.plugin, error) ||
      !ReadString(in, "status", &status, error)) {
    return std::nullopt;
  }
  response.id = static_cast<std::uint32_t>(id);
  if (status == "ok") {
    response.status = ResponseStatus::kOk;
  } else if (status == "denied") {
    response.status = ResponseStatus::kDenied;
    std::string name;
    if (!ReadString(in, "capability", &name, error)) return std::nullopt;
    response.capability = CapabilityNamed(name);
    if (!response.capability) {
      Fail(error, "\"capability\" names no capability");
      return std::nullopt;
    }
  } else if (status == "error") {
    response.status = ResponseStatus::kError;
  } else {
    Fail(error, "\"status\" must be ok, denied or error");
    return std::nullopt;
  }
  if (const auto result = in.find("result"); result != in.end()) {
    response.result = *result;
  }
  if (in.contains("message") &&
      !ReadString(in, "message", &response.message, error)) {
    return std::nullopt;
  }
  return response;
}

std::optional<Message> DecodeEvent(const nlohmann::json& in,
                                   std::string* error) {
  Event event;
  if (!ReadPlugin(in, &event.plugin, error) ||
      !ReadString(in, "event", &event.event, error) ||
      !ReadUnsigned(in, "seq", std::numeric_limits<std::uint64_t>::max(),
                    &event.sequence, error)) {
    return std::nullopt;
  }
  if (const auto payload = in.find("payload"); payload != in.end()) {
    event.payload = *payload;
  }
  return event;
}

}  // namespace

std::string EncodeFrame(const Message& message) {
  if (const auto* event = std::get_if<Event>(&message)) {
    if (Dump(event->payload).size() > kMaxEventPayloadBytes) return {};
  }
  const std::string body =
      Dump(std::visit([](const auto& value) { return ToJson(value); }, message));
  if (body.size() > kMaxFrameBytes) return {};
  const auto size = static_cast<std::uint32_t>(body.size());
  std::string frame;
  frame.reserve(4 + body.size());
  for (int shift = 0; shift < 32; shift += 8) {
    frame.push_back(static_cast<char>((size >> shift) & 0xff));
  }
  frame += body;
  return frame;
}

std::optional<Message> DecodeMessage(std::string_view json, std::string* error) {
  const nlohmann::json in =
      nlohmann::json::parse(json.begin(), json.end(), nullptr, false);
  if (in.is_discarded() || !in.is_object()) {
    Fail(error, "not a JSON object");
    return std::nullopt;
  }
  std::string type;
  if (!ReadString(in, "type", &type, error)) return std::nullopt;
  if (type == "request") return DecodeRequest(in, error);
  if (type == "response") return DecodeResponse(in, error);
  if (type == "event") return DecodeEvent(in, error);
  Fail(error, "unknown message type \"" + type + "\"");
  return std::nullopt;
}

void FrameReader::Append(const char* data, std::size_t size) {
  if (failed_) return;
  if (offset_ > 0 && offset_ * 2 > buffer_.size()) {
    buffer_.erase(0, offset_);
    offset_ = 0;
  }
  buffer_.append(data, size);
}

std::optional<std::string> FrameReader::Next() {
  if (failed_ || buffer_.size() - offset_ < 4) return std::nullopt;
  std::uint32_t size = 0;
  for (int index = 3; index >= 0; --index) {
    size = (size << 8) | static_cast<unsigned char>(buffer_[offset_ + index]);
  }
  if (size > kMaxFrameBytes) {
    failed_ = true;
    buffer_.clear();
    offset_ = 0;
    return std::nullopt;
  }
  if (buffer_.size() - offset_ - 4 < size) return std::nullopt;
  std::string frame = buffer_.substr(offset_ + 4, size);
  offset_ += 4 + size;
  return frame;
}

}  // namespace nightcap::plugins
