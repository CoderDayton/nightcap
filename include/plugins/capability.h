#ifndef NIGHTCAP_PLUGINS_CAPABILITY_H_
#define NIGHTCAP_PLUGINS_CAPABILITY_H_

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>
#include <vector>

// The one table of what a plugin may ask for. The method gate, the consent
// sentences and the Settings switches all read it.
namespace nightcap::plugins {

enum class Capability : std::uint8_t {
  kGameRead,
  kPresenceSet,
  kNotifySend,
  kPanels,
  kFlagsRead,
  kFlagsWrite,
  kData,
  kEventsPublish,
  kEventsSubscribe,
  kStorage,
  kNetFetch,
  kAccountRead,
  kMediaRead,
  kServerRead,
  kConfigRead,
  kConfigWrite,
};

inline constexpr std::size_t kCapabilityCount = 16;

enum class Applies : std::uint8_t { kNow, kNextLaunch };

struct CapabilityInfo {
  Capability capability;
  std::string_view name;
  std::string_view sentence;
  Applies applies;
};

struct MethodInfo {
  std::string_view method;
  // nullopt: any plugin may call it.
  std::optional<Capability> capability;
};

struct EventInfo {
  std::string_view event;
  // nullopt: every running plugin receives it.
  std::optional<Capability> capability;
};

const std::vector<CapabilityInfo>& Capabilities();
const std::vector<MethodInfo>& Methods();
const std::vector<EventInfo>& Events();

const CapabilityInfo& Describe(Capability capability);
std::optional<Capability> CapabilityNamed(std::string_view name);
// nullptr for a method that does not exist.
const MethodInfo* FindMethod(std::string_view method);

}

#endif
