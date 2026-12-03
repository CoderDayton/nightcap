#ifndef NIGHTCAP_PLUGINS_NIGHTCAP_GAME_PHASE_FEED_H_
#define NIGHTCAP_PLUGINS_NIGHTCAP_GAME_PHASE_FEED_H_

#include <atomic>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>

#include <nlohmann/json.hpp>

#include "plugins/host/work_queue.h"

namespace nightcap::plugins {

// game.phase payloads, each with its place's universe ID. Lookups run on the
// feed's thread: Roblox's thread never waits, and events keep their order.
class GamePhaseFeed {
 public:
  // Expected to cache: it runs on every phase change with a place.
  using LookUp = std::function<std::optional<std::int64_t>(
      std::int64_t place_id, const std::atomic<bool>* cancel)>;
  using Publish = std::function<void(const nlohmann::json& payload)>;

  GamePhaseFeed(LookUp look_up, Publish publish);
  // Cancels a lookup in progress; nothing is published after.
  ~GamePhaseFeed();
  GamePhaseFeed(const GamePhaseFeed&) = delete;
  GamePhaseFeed& operator=(const GamePhaseFeed&) = delete;

  void Notify(std::string phase, std::int64_t place_id, std::string job_id);

 private:
  LookUp look_up_;
  Publish publish_;
  std::atomic<bool> cancel_{false};
  host::WorkQueue queue_;
};

}

#endif
