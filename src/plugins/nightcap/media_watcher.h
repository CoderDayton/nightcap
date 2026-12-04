#ifndef NIGHTCAP_PLUGINS_NIGHTCAP_MEDIA_WATCHER_H_
#define NIGHTCAP_PLUGINS_NIGHTCAP_MEDIA_WATCHER_H_

#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include <nlohmann/json.hpp>

typedef struct _GVariant GVariant;
typedef struct _GDBusConnection GDBusConnection;

namespace nightcap::plugins {

struct MediaTrack {
  std::string player;
  std::string title;
  std::string artist;
  std::string album;
  bool playing = false;
  std::int64_t position_ms = 0;
  std::int64_t length_ms = 0;
};

// Stopped or untitled players give nothing.
std::optional<MediaTrack> ParseMprisPlayer(std::string_view bus_name, GVariant* properties);

// Spotify first, then a playing player, then any.
std::optional<MediaTrack> PickTrack(const std::vector<MediaTrack>& tracks);

// Position alone is not a change.
bool TrackChanged(const std::optional<MediaTrack>& before,
                  const std::optional<MediaTrack>& after);

nlohmann::json MediaJson(const std::optional<MediaTrack>& track);

// Reads MPRIS players on the session bus. Polling starts on the first Now()
// and runs every 2 s; `on_change` gets each new track or play state.
class MediaWatcher {
 public:
  MediaWatcher(std::function<void(const nlohmann::json&)> on_change,
               std::function<void(std::string_view)> log);
  ~MediaWatcher();
  MediaWatcher(const MediaWatcher&) = delete;
  MediaWatcher& operator=(const MediaWatcher&) = delete;

  nlohmann::json Now();

 private:
  std::optional<MediaTrack> Read();
  void Run();

  std::function<void(const nlohmann::json&)> on_change_;
  std::function<void(std::string_view)> log_;
  std::mutex mutex_;
  std::condition_variable wake_;
  std::optional<MediaTrack> last_;
  GDBusConnection* bus_ = nullptr;
  bool bus_tried_ = false;
  bool cost_logged_ = false;
  bool stopping_ = false;
  std::thread thread_;
};

}

#endif
