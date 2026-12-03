#include "plugins/capability.h"

#include <set>
#include <string>

#include <gtest/gtest.h>

namespace nightcap::plugins {
namespace {

TEST(PluginCapabilityTest, EveryCapabilityIsDescribedOnce) {
  ASSERT_EQ(Capabilities().size(), kCapabilityCount);
  std::set<std::string_view> names;
  for (std::size_t index = 0; index < kCapabilityCount; ++index) {
    const auto capability = static_cast<Capability>(index);
    const CapabilityInfo& info = Describe(capability);
    EXPECT_EQ(info.capability, capability) << index;
    EXPECT_FALSE(info.name.empty()) << index;
    EXPECT_FALSE(info.sentence.empty()) << info.name;
    EXPECT_TRUE(names.insert(info.name).second) << info.name;
    EXPECT_EQ(CapabilityNamed(info.name), capability) << info.name;
  }
}

TEST(PluginCapabilityTest, EveryCapabilityHasAMethodOrEvent) {
  for (const CapabilityInfo& info : Capabilities()) {
    bool used = false;
    for (const MethodInfo& method : Methods()) {
      used = used || method.capability == info.capability;
    }
    for (const EventInfo& event : Events()) {
      used = used || event.capability == info.capability;
    }
    EXPECT_TRUE(used) << info.name << " grants nothing";
  }
}

TEST(PluginCapabilityTest, MethodsAreUniqueAndResolve) {
  std::set<std::string_view> methods;
  for (const MethodInfo& method : Methods()) {
    EXPECT_TRUE(methods.insert(method.method).second) << method.method;
    const MethodInfo* found = FindMethod(method.method);
    ASSERT_NE(found, nullptr) << method.method;
    EXPECT_EQ(found->capability, method.capability) << method.method;
  }
  EXPECT_EQ(FindMethod("presence.set")->capability, Capability::kPresenceSet);
  EXPECT_EQ(FindMethod("net.fetch")->capability, Capability::kNetFetch);
  EXPECT_EQ(FindMethod("storage.write")->capability, Capability::kStorage);
  EXPECT_EQ(FindMethod("data.delete")->capability, Capability::kData);
  EXPECT_EQ(FindMethod("data.all")->capability, Capability::kData);
  // A plugin's own shipped files need no capability.
  ASSERT_NE(FindMethod("files.read"), nullptr);
  EXPECT_FALSE(FindMethod("files.read")->capability.has_value());
  // console is the log, and publishing declares: neither needs a method.
  EXPECT_EQ(FindMethod("log.write"), nullptr);
  EXPECT_EQ(FindMethod("events.declare"), nullptr);
  EXPECT_EQ(FindMethod("fs.read"), nullptr);
  EXPECT_EQ(FindMethod(""), nullptr);
}

TEST(PluginCapabilityTest, EventsAreUnique) {
  std::set<std::string_view> events;
  for (const EventInfo& event : Events()) {
    EXPECT_TRUE(events.insert(event.event).second) << event.event;
  }
  EXPECT_TRUE(events.count("session.stop"));
  EXPECT_TRUE(events.count("game.phase"));
  // Top-level code is the start.
  EXPECT_FALSE(events.count("session.start"));
}

TEST(PluginCapabilityTest, FlagsWriteAppliesAtNextLaunch) {
  EXPECT_EQ(Describe(Capability::kFlagsWrite).applies, Applies::kNextLaunch);
  EXPECT_EQ(Describe(Capability::kPanels).applies, Applies::kNow);
}

TEST(PluginCapabilityTest, UnknownNamesResolveToNothing) {
  EXPECT_FALSE(CapabilityNamed("flags.write.dynamic").has_value());
  EXPECT_FALSE(CapabilityNamed("log").has_value());
}

}
}
