#include "plugins/nightcap/media_watcher.h"

#include <gio/gio.h>

#include <chrono>
#include <cstdio>

namespace nightcap::plugins {
namespace {

constexpr std::string_view kMprisPrefix = "org.mpris.MediaPlayer2.";
constexpr int kCallTimeoutMs = 500;
constexpr std::size_t kMaxPlayers = 16;
constexpr std::size_t kMaxTextBytes = 256;
constexpr auto kPollInterval = std::chrono::seconds(2);

std::string Text(const char* raw) {
  if (raw == nullptr) return {};
  gchar* valid = g_utf8_make_valid(raw, -1);
  std::string text(valid);
  g_free(valid);
  if (text.size() > kMaxTextBytes) {
    std::size_t cut = kMaxTextBytes;
    while (cut > 0 && (static_cast<unsigned char>(text[cut]) & 0xC0) == 0x80) --cut;
    text.resize(cut);
  }
  return text;
}

std::int64_t Microseconds(GVariant* metadata, const char* key) {
  GVariant* value = g_variant_lookup_value(metadata, key, nullptr);
  if (value == nullptr) return 0;
  std::int64_t out = 0;
  if (g_variant_is_of_type(value, G_VARIANT_TYPE_INT64)) {
    out = g_variant_get_int64(value);
  } else if (g_variant_is_of_type(value, G_VARIANT_TYPE_UINT64)) {
    out = static_cast<std::int64_t>(g_variant_get_uint64(value));
  }
  g_variant_unref(value);
  return out > 0 ? out : 0;
}

std::string Artists(GVariant* metadata) {
  GVariant* value = g_variant_lookup_value(metadata, "xesam:artist", nullptr);
  if (value == nullptr) return {};
  std::string joined;
  if (g_variant_is_of_type(value, G_VARIANT_TYPE_STRING_ARRAY)) {
    const gchar** names = g_variant_get_strv(value, nullptr);
    for (const gchar** name = names; *name != nullptr; ++name) {
      if (**name == '\0') continue;
      if (!joined.empty()) joined += ", ";
      joined += *name;
    }
    g_free(names);
  } else if (g_variant_is_of_type(value, G_VARIANT_TYPE_STRING)) {
    joined = g_variant_get_string(value, nullptr);
  }
  g_variant_unref(value);
  return Text(joined.c_str());
}

std::string PlayerName(std::string_view bus_name) {
  std::string name(bus_name.substr(kMprisPrefix.size()));
  if (const auto dot = name.find(".instance"); dot != std::string::npos) name.resize(dot);
  return name;
}

}

std::optional<MediaTrack> ParseMprisPlayer(std::string_view bus_name, GVariant* properties) {
  if (bus_name.substr(0, kMprisPrefix.size()) != kMprisPrefix) return std::nullopt;
  const gchar* status = nullptr;
  if (!g_variant_lookup(properties, "PlaybackStatus", "&s", &status) ||
      std::string_view(status) == "Stopped") {
    return std::nullopt;
  }
  GVariant* metadata = g_variant_lookup_value(properties, "Metadata", G_VARIANT_TYPE_VARDICT);
  if (metadata == nullptr) return std::nullopt;
  MediaTrack track;
  const gchar* title = nullptr;
  const gchar* album = nullptr;
  if (g_variant_lookup(metadata, "xesam:title", "&s", &title)) track.title = Text(title);
  if (g_variant_lookup(metadata, "xesam:album", "&s", &album)) track.album = Text(album);
  track.artist = Artists(metadata);
  track.length_ms = Microseconds(metadata, "mpris:length") / 1000;
  g_variant_unref(metadata);
  if (track.title.empty()) return std::nullopt;
  track.player = PlayerName(bus_name);
  track.playing = std::string_view(status) == "Playing";
  track.position_ms = Microseconds(properties, "Position") / 1000;
  return track;
}

std::optional<MediaTrack> PickTrack(const std::vector<MediaTrack>& tracks) {
  for (const MediaTrack& track : tracks) {
    if (track.player == "spotify") return track;
  }
  for (const MediaTrack& track : tracks) {
    if (track.playing) return track;
  }
  if (!tracks.empty()) return tracks.front();
  return std::nullopt;
}

bool TrackChanged(const std::optional<MediaTrack>& before,
                  const std::optional<MediaTrack>& after) {
  if (before.has_value() != after.has_value()) return true;
  if (!before) return false;
  return before->player != after->player || before->title != after->title ||
         before->artist != after->artist || before->album != after->album ||
         before->playing != after->playing;
}

nlohmann::json MediaJson(const std::optional<MediaTrack>& track) {
  if (!track) return nullptr;
  return {{"player", track->player},         {"title", track->title},
          {"artist", track->artist},         {"album", track->album},
          {"playing", track->playing},       {"positionMs", track->position_ms},
          {"lengthMs", track->length_ms}};
}

MediaWatcher::MediaWatcher(std::function<void(const nlohmann::json&)> on_change,
                           std::function<void(std::string_view)> log)
    : on_change_(std::move(on_change)), log_(std::move(log)) {}

MediaWatcher::~MediaWatcher() {
  {
    std::lock_guard<std::mutex> lock(mutex_);
    stopping_ = true;
  }
  wake_.notify_all();
  if (thread_.joinable()) thread_.join();
  if (bus_ != nullptr) g_object_unref(bus_);
}

nlohmann::json MediaWatcher::Now() {
  const std::optional<MediaTrack> track = Read();
  std::lock_guard<std::mutex> lock(mutex_);
  last_ = track;
  if (!thread_.joinable() && !stopping_) thread_ = std::thread([this] { Run(); });
  return MediaJson(track);
}

std::optional<MediaTrack> MediaWatcher::Read() {
  GDBusConnection* bus = nullptr;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!bus_tried_) {
      bus_tried_ = true;
      GError* error = nullptr;
      bus_ = g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, &error);
      if (bus_ == nullptr && log_) {
        log_(std::string("media: no session bus: ") +
             (error != nullptr ? error->message : "unknown"));
      }
      g_clear_error(&error);
    }
    bus = bus_;
  }
  if (bus == nullptr) return std::nullopt;
  const auto started = std::chrono::steady_clock::now();
  GVariant* names = g_dbus_connection_call_sync(
      bus, "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus",
      "ListNames", nullptr, G_VARIANT_TYPE("(as)"), G_DBUS_CALL_FLAGS_NONE,
      kCallTimeoutMs, nullptr, nullptr);
  if (names == nullptr) return std::nullopt;
  std::vector<MediaTrack> tracks;
  std::size_t players = 0;
  GVariantIter* iter = nullptr;
  const gchar* name = nullptr;
  g_variant_get(names, "(as)", &iter);
  while (g_variant_iter_loop(iter, "&s", &name) && players < kMaxPlayers) {
    const std::string_view bus_name(name);
    // playerctld only mirrors another player.
    if (bus_name.substr(0, kMprisPrefix.size()) != kMprisPrefix ||
        bus_name == "org.mpris.MediaPlayer2.playerctld") {
      continue;
    }
    ++players;
    GVariant* reply = g_dbus_connection_call_sync(
        bus, name, "/org/mpris/MediaPlayer2", "org.freedesktop.DBus.Properties", "GetAll",
        g_variant_new("(s)", "org.mpris.MediaPlayer2.Player"), G_VARIANT_TYPE("(a{sv})"),
        G_DBUS_CALL_FLAGS_NONE, kCallTimeoutMs, nullptr, nullptr);
    if (reply == nullptr) continue;
    GVariant* properties = g_variant_get_child_value(reply, 0);
    if (auto track = ParseMprisPlayer(bus_name, properties)) tracks.push_back(*track);
    g_variant_unref(properties);
    g_variant_unref(reply);
  }
  g_variant_iter_free(iter);
  g_variant_unref(names);
  const double cost_ms = std::chrono::duration<double, std::milli>(
                             std::chrono::steady_clock::now() - started)
                             .count();
  bool log_cost = false;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    log_cost = !cost_logged_;
    cost_logged_ = true;
  }
  if (log_cost && log_) {
    char line[96];
    std::snprintf(line, sizeof(line), "media: read %zu player(s) in %.2f ms, every 2 s",
                  players, cost_ms);
    log_(line);
  }
  return PickTrack(tracks);
}

void MediaWatcher::Run() {
  std::unique_lock<std::mutex> lock(mutex_);
  while (!wake_.wait_for(lock, kPollInterval, [this] { return stopping_; })) {
    lock.unlock();
    const std::optional<MediaTrack> track = Read();
    lock.lock();
    if (stopping_) break;
    if (!TrackChanged(last_, track)) {
      last_ = track;
      continue;
    }
    last_ = track;
    lock.unlock();
    if (on_change_) on_change_(MediaJson(track));
    lock.lock();
  }
}

}
