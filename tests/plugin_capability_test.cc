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
    EXPECT_EQ(CapabilityForMethod(method.method), method.capability)
        << method.method;
  }
  EXPECT_EQ(CapabilityForMethod("presence.set"), Capability::kPresenceSet);
  // console is the log, and publishing declares: neither needs a method.
  EXPECT_FALSE(CapabilityForMethod("log.write").has_value());
  EXPECT_FALSE(CapabilityForMethod("events.declare").has_value());
  EXPECT_FALSE(CapabilityForMethod("fs.read").has_value());
  EXPECT_FALSE(CapabilityForMethod("").has_value());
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
