#include "runtime/server_history_recorder.h"

#include <chrono>
#include <iostream>
#include <utility>

#include "mocktail/platform/android_log_observer.h"

namespace nightcap::session {
namespace {

using mocktail::runtime::RobloxExperienceLaunchRequest;
using mocktail::runtime::RobloxExperiencePresenceObserver;
using mocktail::runtime::RobloxExperiencePresencePhase;

// The log hook takes no context. Removing it doesn't wait for a call already
// running, so the recorder is reached only under this lock.
std::mutex g_hook_mutex;
ServerHistoryRecorder* g_hooked = nullptr;

void ObserveLog(int, const char*, const char* message) {
  if (message == nullptr) return;
  const std::string_view text(message);
  if (text.find("! Joining game '") == std::string_view::npos) return;
  std::lock_guard<std::mutex> lock(g_hook_mutex);
  if (g_hooked != nullptr) g_hooked->NoteLog(text);
}

std::int64_t SecondsNow() {
  return std::chrono::duration_cast<std::chrono::seconds>(
             std::chrono::system_clock::now().time_since_epoch())
      .count();
}

}  // namespace

ServerHistoryRecorder::ServerHistoryRecorder(Options options)
    : options_(std::move(options)) {
  if (!options_.now) options_.now = SecondsNow;
}

ServerHistoryRecorder::~ServerHistoryRecorder() { Stop(); }

void ServerHistoryRecorder::Start() {
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (started_) return;
    started_ = true;
    stopping_ = false;
  }
  worker_ = std::thread(&ServerHistoryRecorder::Run, this);
  if (options_.keep == 0) {
    Post([](ServerList& list) { list.clear(); });
  }
  if (options_.hook) {
    bool owner = false;
    {
      std::lock_guard<std::mutex> lock(g_hook_mutex);
      if (g_hooked == nullptr) {
        g_hooked = this;
        owner = true;
      }
    }
    // Only the owner registers, since only the owner removes it in Stop.
    if (owner && !mocktail_android_log_add_observer(&ObserveLog)) {
      std::cerr << "  [server-history] no log observer slot; joins not saved\n";
    }
  }
}

void ServerHistoryRecorder::Stop() {
  if (options_.hook) {
    std::lock_guard<std::mutex> lock(g_hook_mutex);
    if (g_hooked == this) {
      g_hooked = nullptr;
      mocktail_android_log_remove_observer(&ObserveLog);
    }
  }
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!started_) return;
    stopping_ = true;
  }
  wake_.notify_all();
  if (worker_.joinable()) worker_.join();
  std::lock_guard<std::mutex> lock(mutex_);
  started_ = false;
}

RobloxExperiencePresenceObserver ServerHistoryRecorder::observer(
    RobloxExperiencePresenceObserver next) {
  next_ = next;
  return {this, &ServerHistoryRecorder::Notify};
}

void ServerHistoryRecorder::Notify(void* context,
                                   RobloxExperiencePresencePhase phase,
                                   const RobloxExperienceLaunchRequest* request) {
  auto* self = static_cast<ServerHistoryRecorder*>(context);
  {
    std::lock_guard<std::mutex> lock(self->mutex_);
    if (phase == RobloxExperiencePresencePhase::kJoining && request != nullptr) {
      self->request_ = Request{request->place_id, request->access_code,
                               request->reserved_server_access_code,
                               request->link_code};
    } else if (phase == RobloxExperiencePresencePhase::kBrowsing) {
      self->request_.reset();
    }
  }
  if (self->next_.valid()) self->next_.notify(self->next_.context, phase, request);
}

void ServerHistoryRecorder::NoteLog(std::string_view message) {
  if (options_.keep == 0) return;
  std::optional<GameJoinLine> line = ParseGameJoinLog(message);
  if (!line.has_value()) return;
  PastServer server;
  server.place_id = line->place_id;
  server.job_id = std::move(line->job_id);
  server.last_played = options_.now();
  {
    std::lock_guard<std::mutex> lock(mutex_);
    // The request is used once; a later join without one is a teleport.
    if (request_.has_value() && request_->place_id == server.place_id) {
      if (!request_->link_code.empty()) {
        server.join_type = "private";
        server.link_code = request_->link_code;
      } else if (!request_->reserved_server_access_code.empty()) {
        server.join_type = "reserved";
        server.access_code = request_->reserved_server_access_code;
      } else if (!request_->access_code.empty()) {
        server.join_type = "private";
        server.access_code = request_->access_code;
      } else {
        server.public_server = true;
      }
    } else {
      server.join_type = "teleport";
    }
    request_.reset();
  }
  const std::size_t keep = options_.keep;
  Post([server = std::move(server), keep](ServerList& list) mutable {
    AddServer(list, std::move(server), keep);
  });
}

void ServerHistoryRecorder::Post(std::function<void(ServerList&)> change) {
  {
    std::lock_guard<std::mutex> lock(mutex_);
    queue_.push_back(std::move(change));
  }
  wake_.notify_one();
}

void ServerHistoryRecorder::Flush() {
  std::unique_lock<std::mutex> lock(mutex_);
  idle_.wait(lock, [this] { return (queue_.empty() && !writing_) || !started_; });
}

void ServerHistoryRecorder::Run() {
  std::unique_lock<std::mutex> lock(mutex_);
  for (;;) {
    wake_.wait(lock, [this] { return stopping_ || !queue_.empty(); });
    if (queue_.empty()) break;
    std::function<void(ServerList&)> change = std::move(queue_.front());
    queue_.pop_front();
    writing_ = true;
    lock.unlock();
    std::string error;
    if (!UpdateServerHistory(options_.file, change, &error)) {
      std::cerr << "  [server-history] not saved: " << error << '\n';
    }
    lock.lock();
    writing_ = false;
    if (queue_.empty()) idle_.notify_all();
  }
  idle_.notify_all();
}

}  // namespace nightcap::session
