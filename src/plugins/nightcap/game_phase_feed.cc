#include "plugins/nightcap/game_phase_feed.h"

#include <utility>

namespace nightcap::plugins {

GamePhaseFeed::GamePhaseFeed(LookUp look_up, Publish publish)
    : look_up_(std::move(look_up)), publish_(std::move(publish)) {
  queue_.Start(1);
}

GamePhaseFeed::~GamePhaseFeed() {
  cancel_ = true;
  queue_.Stop();
}

void GamePhaseFeed::Notify(std::string phase, std::int64_t place_id,
                           std::string job_id) {
  queue_.Post([this, phase = std::move(phase), place_id, job_id = std::move(job_id)] {
    if (cancel_) return;
    nlohmann::json payload = {{"phase", phase}};
    if (place_id > 0) {
      payload["placeId"] = place_id;
      if (const auto universe = look_up_(place_id, &cancel_)) {
        payload["universeId"] = *universe;
      }
    }
    if (!job_id.empty()) payload["jobId"] = job_id;
    if (!cancel_) publish_(payload);
  });
}

}
