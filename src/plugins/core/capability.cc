#include "plugins/capability.h"

namespace nightcap::plugins {

// In enum order: Describe() indexes it by the enum's value.
const std::vector<CapabilityInfo>& Capabilities() {
  static const std::vector<CapabilityInfo> table = {
      {Capability::kLog, "log",
       "Writes lines to Nightcap's session log. Nothing leaves your computer.",
       Applies::kNow},
      {Capability::kGameRead, "game.read",
       "Knows when you browse, join or play, and which place and server. Not "
       "your account or what you type.",
       Applies::kNow},
      {Capability::kPresenceSet, "presence.set",
       "Sets your Discord status. Other people can see it. Works only while "
       "Nightcap's own Discord status is off.",
       Applies::kNow},
      {Capability::kNotifySend, "notify.send", "Shows desktop notifications.",
       Applies::kNow},
      {Capability::kUrlOpen, "url.open", "Opens https links in your browser.",
       Applies::kNow},
      {Capability::kPanels, "panels",
       "Shows panels over the game, labelled with this plugin's name. An open "
       "panel takes your mouse and keyboard until you close it. It can't open "
       "one by itself.",
       Applies::kNow},
      {Capability::kFlagsRead, "flags.read",
       "Sees which FastFlags are set and where each came from.", Applies::kNow},
      {Capability::kFlagsWrite, "flags.write",
       "Changes FastFlags at the next launch. Your own flags always win.",
       Applies::kNextLaunch},
      {Capability::kData, "data", "Keeps its own small data file.",
       Applies::kNow},
      {Capability::kEventsPublish, "events.publish",
       "Announces events under its own name.", Applies::kNow},
      {Capability::kEventsSubscribe, "events.subscribe",
       "Hears other plugins' events.", Applies::kNow},
  };
  return table;
}

const std::vector<MethodInfo>& Methods() {
  static const std::vector<MethodInfo> table = {
      {"log.write", Capability::kLog},
      {"game.state", Capability::kGameRead},
      {"presence.set", Capability::kPresenceSet},
      {"presence.clear", Capability::kPresenceSet},
      {"notify.send", Capability::kNotifySend},
      {"url.open", Capability::kUrlOpen},
      {"panel.hud", Capability::kPanels},
      {"panel.define", Capability::kPanels},
      {"panel.update", Capability::kPanels},
      {"panel.close", Capability::kPanels},
      {"flags.list", Capability::kFlagsRead},
      {"flags.get", Capability::kFlagsRead},
      {"flags.set", Capability::kFlagsWrite},
      {"data.get", Capability::kData},
      {"data.set", Capability::kData},
      {"events.declare", Capability::kEventsPublish},
      {"events.publish", Capability::kEventsPublish},
      {"events.subscribe", Capability::kEventsSubscribe},
  };
  return table;
}

const std::vector<EventInfo>& Events() {
  static const std::vector<EventInfo> table = {
      {"session.start", std::nullopt},
      {"session.stop", std::nullopt},
      {"prefs.change", std::nullopt},
      {"game.phase", Capability::kGameRead},
      {"panel.action", Capability::kPanels},
      {"panel.key", Capability::kPanels},
      {"panel.open", Capability::kPanels},
      {"panel.close", Capability::kPanels},
  };
  return table;
}

const CapabilityInfo& Describe(Capability capability) {
  return Capabilities()[static_cast<std::size_t>(capability)];
}

std::optional<Capability> CapabilityNamed(std::string_view name) {
  for (const CapabilityInfo& info : Capabilities()) {
    if (info.name == name) return info.capability;
  }
  return std::nullopt;
}

std::optional<Capability> CapabilityForMethod(std::string_view method) {
  for (const MethodInfo& info : Methods()) {
    if (info.method == method) return info.capability;
  }
  return std::nullopt;
}

}  // namespace nightcap::plugins
