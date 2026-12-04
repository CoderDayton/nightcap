#include "plugins/capability.h"

namespace nightcap::plugins {

// In enum order: Describe() indexes it by the enum's value.
const std::vector<CapabilityInfo>& Capabilities() {
  static const std::vector<CapabilityInfo> table = {
      {Capability::kGameRead, "game.read",
       "Sees when you join or play, and which game and server.",
       Applies::kNow},
      {Capability::kPresenceSet, "presence.set",
       "Sets your Discord status, which others see, while Nightcap's own is "
       "off.",
       Applies::kNow},
      {Capability::kNotifySend, "notify.send", "Shows desktop notifications.",
       Applies::kNow},
      {Capability::kPanels, "panels",
       "Shows panels over the game, styled as it likes. An open panel takes "
       "your mouse and keyboard until you close it.",
       Applies::kNow},
      {Capability::kFlagsRead, "flags.read",
       "Sees your FastFlags and where each came from.", Applies::kNow},
      {Capability::kFlagsWrite, "flags.write",
       "Sets FastFlags at the next launch. Yours always win.",
       Applies::kNextLaunch},
      {Capability::kData, "data", "Keeps a small data file.",
       Applies::kNow},
      {Capability::kEventsPublish, "events.publish",
       "Sends events to other plugins.", Applies::kNow},
      {Capability::kEventsSubscribe, "events.subscribe",
       "Hears other plugins' events.", Applies::kNow},
      {Capability::kStorage, "storage",
       "Keeps its own files, up to 50 MiB.",
       Applies::kNow},
      {Capability::kNetFetch, "net.fetch",
       "Reads Roblox's and Discord's public APIs, never as you.",
       Applies::kNow},
      {Capability::kAccountRead, "account.read",
       "Sees your Roblox user ID.",
       Applies::kNow},
      {Capability::kMediaRead, "media.read",
       "Sees what song or video is playing.",
       Applies::kNow},
      {Capability::kServerRead, "server.read",
       "Sees the server's address and location, your ping and FPS.",
       Applies::kNow},
      {Capability::kConfigRead, "config.read",
       "Sees the Nightcap settings that apply while Roblox runs.",
       Applies::kNow},
      {Capability::kConfigWrite, "config.write",
       "Changes and saves those settings, including what your Discord status "
       "shows.",
       Applies::kNow},
  };
  return table;
}

const std::vector<MethodInfo>& Methods() {
  static const std::vector<MethodInfo> table = {
      {"game.state", Capability::kGameRead},
      {"presence.set", Capability::kPresenceSet},
      {"presence.clear", Capability::kPresenceSet},
      {"config.get", Capability::kConfigRead},
      {"config.all", Capability::kConfigRead},
      {"config.set", Capability::kConfigWrite},
      {"notify.send", Capability::kNotifySend},
      {"panel.hud", Capability::kPanels},
      {"panel.define", Capability::kPanels},
      {"panel.update", Capability::kPanels},
      {"panel.close", Capability::kPanels},
      {"flags.list", Capability::kFlagsRead},
      {"flags.get", Capability::kFlagsRead},
      {"flags.set", Capability::kFlagsWrite},
      {"data.get", Capability::kData},
      {"data.set", Capability::kData},
      {"data.delete", Capability::kData},
      {"data.all", Capability::kData},
      {"files.read", std::nullopt},
      {"storage.read", Capability::kStorage},
      {"storage.write", Capability::kStorage},
      {"storage.delete", Capability::kStorage},
      {"storage.list", Capability::kStorage},
      {"net.fetch", Capability::kNetFetch},
      {"account.get", Capability::kAccountRead},
      {"media.now", Capability::kMediaRead},
      {"events.publish", Capability::kEventsPublish},
      {"events.subscribe", Capability::kEventsSubscribe},
  };
  return table;
}

const std::vector<EventInfo>& Events() {
  static const std::vector<EventInfo> table = {
      {"session.stop", std::nullopt},
      {"session.roblox", std::nullopt},
      {"session.ready", std::nullopt},
      {"prefs.change", std::nullopt},
      {"game.phase", Capability::kGameRead},
      {"media.track", Capability::kMediaRead},
      {"server.info", Capability::kServerRead},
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

const MethodInfo* FindMethod(std::string_view method) {
  for (const MethodInfo& info : Methods()) {
    if (info.method == method) return &info;
  }
  return nullptr;
}

}
