#include "plugins/wire.h"

#include <string>

#include <gtest/gtest.h>

namespace nightcap::plugins {
namespace {

std::string Body(const std::string& frame) { return frame.substr(4); }

TEST(PluginWireTest, RoundTripsARequest) {
  Request request;
  request.id = 7;
  request.plugin = "snake";
  request.method = "data.set";
  request.params = {{"value", {{"best", 12}}}};
  const std::string frame = EncodeFrame(request);
  ASSERT_GT(frame.size(), 4u);

  std::string error;
  const auto decoded = DecodeMessage(Body(frame), &error);
  ASSERT_TRUE(decoded.has_value()) << error;
  const auto* back = std::get_if<Request>(&*decoded);
  ASSERT_NE(back, nullptr);
  EXPECT_EQ(back->id, 7u);
  EXPECT_EQ(back->plugin, "snake");
  EXPECT_EQ(back->method, "data.set");
  EXPECT_EQ(back->params, request.params);
}

TEST(PluginWireTest, RoundTripsEachResponseStatus) {
  Response ok;
  ok.id = 1;
  ok.plugin = "snake";
  ok.result = {{"best", 3}};
  Response denied;
  denied.id = 2;
  denied.plugin = "snake";
  denied.status = ResponseStatus::kDenied;
  denied.capability = Capability::kPresenceSet;
  Response failed;
  failed.id = 3;
  failed.plugin = "snake";
  failed.status = ResponseStatus::kError;
  failed.message = "too big";

  for (const Response& response : {ok, denied, failed}) {
    std::string error;
    const auto decoded = DecodeMessage(Body(EncodeFrame(response)), &error);
    ASSERT_TRUE(decoded.has_value()) << error;
    const auto* back = std::get_if<Response>(&*decoded);
    ASSERT_NE(back, nullptr);
    EXPECT_EQ(back->id, response.id);
    EXPECT_EQ(back->status, response.status);
    EXPECT_EQ(back->result, response.result);
    EXPECT_EQ(back->capability, response.capability);
    EXPECT_EQ(back->message, response.message);
  }
}

TEST(PluginWireTest, RoundTripsAnEvent) {
  Event event;
  event.plugin = "snake";
  event.event = "game.phase";
  event.sequence = 42;
  event.payload = {{"phase", "playing"}};
  std::string error;
  const auto decoded = DecodeMessage(Body(EncodeFrame(event)), &error);
  ASSERT_TRUE(decoded.has_value()) << error;
  const auto* back = std::get_if<Event>(&*decoded);
  ASSERT_NE(back, nullptr);
  EXPECT_EQ(back->event, "game.phase");
  EXPECT_EQ(back->sequence, 42u);
  EXPECT_EQ(back->payload, event.payload);
}

TEST(PluginWireTest, RefusesOversizedMessages) {
  Event event;
  event.plugin = "snake";
  event.event = "snake/score";
  event.payload = std::string(kMaxEventPayloadBytes, 'x');
  EXPECT_TRUE(EncodeFrame(event).empty());

  Request request;
  request.plugin = "snake";
  request.method = "data.set";
  request.params = {{"value", std::string(kMaxFrameBytes, 'x')}};
  EXPECT_TRUE(EncodeFrame(request).empty());
}

TEST(PluginWireTest, RefusesMalformedMessagesWithoutAborting) {
  for (const char* json :
       {"", "{", "[]", R"({"type":"request"})",
        R"({"type":"request","id":"1","plugin":"a","method":"b","params":{}})",
        R"({"type":"request","id":-1,"plugin":"a","method":"b","params":{}})",
        R"({"type":"request","id":1,"plugin":"a","method":"b","params":[]})",
        R"({"type":"response","id":1,"plugin":"a","status":"maybe"})",
        R"({"type":"response","id":1,"plugin":"a","status":"denied","capability":"fs.read"})",
        R"({"type":"event","plugin":"a","event":"b","seq":"x","payload":null})",
        R"({"type":"gossip"})"}) {
    std::string error;
    EXPECT_FALSE(DecodeMessage(json, &error).has_value()) << json;
    EXPECT_FALSE(error.empty()) << json;
  }
}

template <typename T>
T RoundTrip(const T& message) {
  const std::string frame = EncodeFrame(message);
  EXPECT_GT(frame.size(), 4u);
  std::string error;
  const auto decoded = DecodeMessage(frame.substr(4), &error);
  EXPECT_TRUE(decoded.has_value()) << error;
  if (!decoded) return T{};
  const T* back = std::get_if<T>(&*decoded);
  EXPECT_NE(back, nullptr);
  return back ? *back : T{};
}

TEST(PluginWireTest, RoundTripsTheHelperControlMessages) {
  Start start;
  start.plugin = "snake";
  start.entry = "main.js";
  start.modules = {{"main.js", "import './lib/a.js';"}, {"lib/a.js", ""}};
  start.memory_limit_bytes = 32u << 20;
  start.run_limit_ms = 250;
  start.edition = "nightcap";
  start.version = "0.6.0";
  start.dev = true;
  start.prefs = {{"position", "top_right"}, {"size", 3}};
  const Start start_back = RoundTrip(start);
  EXPECT_EQ(start_back.prefs, start.prefs);
  EXPECT_EQ(start_back.edition, "nightcap");
  EXPECT_EQ(start_back.version, "0.6.0");
  EXPECT_TRUE(start_back.dev);
  EXPECT_EQ(start_back.plugin, "snake");
  EXPECT_EQ(start_back.entry, "main.js");
  EXPECT_EQ(start_back.modules, start.modules);
  EXPECT_EQ(start_back.memory_limit_bytes, 32u << 20);
  EXPECT_EQ(start_back.run_limit_ms, 250u);

  Stop stop;
  stop.plugin = "snake";
  EXPECT_EQ(RoundTrip(stop).plugin, "snake");

  Started started;
  started.plugin = "snake";
  started.memory_bytes = 123456;
  EXPECT_EQ(RoundTrip(started).memory_bytes, 123456u);

  for (ExitReason reason : {ExitReason::kStopped, ExitReason::kError,
                            ExitReason::kMemoryLimit, ExitReason::kRunLimit}) {
    Exited exited;
    exited.plugin = "snake";
    exited.reason = reason;
    exited.detail = "why";
    const Exited back = RoundTrip(exited);
    EXPECT_EQ(back.reason, reason) << ExitReasonName(reason);
    EXPECT_EQ(back.detail, "why");
  }

  for (ConsoleLevel level :
       {ConsoleLevel::kLog, ConsoleLevel::kWarn, ConsoleLevel::kError}) {
    Console console;
    console.plugin = "snake";
    console.level = level;
    console.text = "hello";
    const Console back = RoundTrip(console);
    EXPECT_EQ(back.level, level);
    EXPECT_EQ(back.text, "hello");
  }
}

TEST(PluginWireTest, RefusesBadControlMessages) {
  for (const char* json :
       {R"({"type":"start","plugin":"snake","entry":"main.js","modules":{},"memory":1,"run_ms":1})",
        R"({"type":"start","plugin":"snake","entry":"main.js","modules":{"main.js":"","../x.js":""},"memory":1,"run_ms":1})",
        R"({"type":"start","plugin":"snake","entry":"main.js","modules":{"main.js":3},"memory":1,"run_ms":1})",
        R"({"type":"start","plugin":"snake","entry":"main.js","modules":{"main.js":""},"memory":0,"run_ms":1})",
        R"({"type":"exited","plugin":"snake","reason":"bored"})",
        R"({"type":"console","plugin":"snake","level":"shout","text":"x"})",
        R"({"type":"console","plugin":"snake","level":"log"})",
        R"({"type":"stop"})"}) {
    std::string error;
    EXPECT_FALSE(DecodeMessage(json, &error).has_value()) << json;
    EXPECT_FALSE(error.empty()) << json;
  }
}

TEST(PluginWireTest, ConsoleLinesAreCutToTheLimit) {
  Console console;
  console.plugin = "snake";
  console.text = std::string(kMaxConsoleLineBytes + 100, 'x');
  const Console back = RoundTrip(console);
  EXPECT_LE(back.text.size(), kMaxConsoleLineBytes);
}

TEST(PluginWireTest, ReaderReassemblesFramesSplitAnywhere) {
  Event first;
  first.plugin = "snake";
  first.event = "session.start";
  Event second = first;
  second.event = "session.stop";
  const std::string stream = EncodeFrame(first) + EncodeFrame(second);

  FrameReader reader;
  std::vector<std::string> frames;
  for (char byte : stream) {
    reader.Append(&byte, 1);
    while (auto frame = reader.Next()) frames.push_back(*frame);
  }
  ASSERT_EQ(frames.size(), 2u);
  EXPECT_EQ(frames[0], Body(EncodeFrame(first)));
  EXPECT_EQ(frames[1], Body(EncodeFrame(second)));
  EXPECT_FALSE(reader.failed());
}

TEST(PluginWireTest, ReaderStopsAtAnOversizedLength) {
  FrameReader reader;
  const unsigned char header[4] = {0xff, 0xff, 0xff, 0x7f};
  reader.Append(reinterpret_cast<const char*>(header), sizeof(header));
  EXPECT_FALSE(reader.Next().has_value());
  EXPECT_TRUE(reader.failed());
  reader.Append("{}", 2);
  EXPECT_FALSE(reader.Next().has_value());
}

}  // namespace
}  // namespace nightcap::plugins
