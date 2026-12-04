#include "plugins/capability.h"

namespace nightcap::plugins {

// In enum order: Describe() indexes it by the enum's value.
const std::vector<CapabilityInfo>& Capabilities() {
  static const std::vector<CapabilityInfo> table = {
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
      {Capability::kPanels, "panels",
       "Shows panels over the game, styled by the plugin, so they may not show "
       "its name. An open panel takes your mouse and keyboard until you close "
       "it. It can't open one by itself.",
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
      {Capability::kStorage, "storage",
       "Keeps its own files, up to 50 MiB. It can't see yours.",
       Applies::kNow},
      // Settings appends the plugin's "network" list to this sentence.
      {Capability::kNetFetch, "net.fetch",
       "Reads from Roblox's public APIs and Discord's. Nothing else, and never "
       "signed in as you.",
       Applies::kNow},
      {Capability::kAccountRead, "account.read",
       "Knows which Roblox account you're on, by its user ID.",
       Applies::kNow},
      {Capability::kMediaRead, "media.read",
       "Sees the title, artist and album of what's playing on your computer, "
       "in Spotify, a browser tab or any other player.",
       Applies::kNow},
      {Capability::kServerRead, "server.read",
       "Sees the game server's address and location, your ping and your frame "
       "rate.",
       Applies::kNow},
  };
  return table;
}

const std::vector<MethodInfo>& Methods() {
  static const std::vector<MethodInfo> table = {
      {"game.state", Capability::kGameRead},
      {"presence.set", Capability::kPresenceSet},
      {"presence.clear", Capability::kPresenceSet},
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
