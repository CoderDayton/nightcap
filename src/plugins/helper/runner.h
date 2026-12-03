#ifndef NIGHTCAP_PLUGINS_HELPER_RUNNER_H_
#define NIGHTCAP_PLUGINS_HELPER_RUNNER_H_

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <map>
#include <mutex>
#include <string>
#include <thread>

#include <quickjs.h>

#include "plugins/wire.h"

namespace nightcap::plugins::helper {

// Writes frames to the game. Shared by every plugin thread.
class Outbox {
 public:
  explicit Outbox(int descriptor) : descriptor_(descriptor) {}
  bool Send(const Message& message);

 private:
  int descriptor_;
  std::mutex mutex_;
  bool broken_ = false;
};

inline constexpr std::size_t kInboxEvents = 256;
inline constexpr std::chrono::nanoseconds kCpuBurst = std::chrono::milliseconds(2500);
// Refills at 1/4 of wall time: a quarter of one core.
inline constexpr int kCpuShareDivisor = 4;

// Bytes the runtime holds, touched only on the runner's thread.
struct MemoryBudget {
  std::size_t used = 0;
  std::size_t limit = 0;
  bool refused = false;
};

// One plugin: its own QuickJS runtime on its own thread.
class PluginRunner {
 public:
  PluginRunner(Start start, Outbox& outbox);
  ~PluginRunner();
  PluginRunner(const PluginRunner&) = delete;
  PluginRunner& operator=(const PluginRunner&) = delete;

  // Called from the socket thread; never blocks. A full inbox drops the event.
  void Deliver(Event event);
  void Deliver(Response response);
  void RequestStop();
  bool finished() const { return finished_; }

 private:
  struct Timer {
    std::chrono::steady_clock::time_point due;
    std::uint32_t interval_ms = 0;
    bool repeat = false;
  };

  void Run();
  bool Boot();
  void Loop();
  void Finish(ExitReason reason, std::string detail);

  // Runs `call` with the run-time limit armed, then the promise jobs it
  // queued. False once the plugin must stop; Finish() has been called.
  template <typename Call>
  bool Guarded(Call call);
  bool RunJobs();
  bool CheckException(JSValue value);
  bool Dispatch(const char* kind, JSValue data);

  std::string ExceptionText(JSValue exception);
  bool IsMemoryLimit(const std::string& text);
  static std::chrono::nanoseconds ThreadCpuTime();
  void ChargeCpu(std::chrono::nanoseconds used);

  static int Interrupt(JSContext* context, void* opaque);
  static char* Normalize(JSContext* context, const char* base, const char* name,
                         void* opaque);
  static JSModuleDef* Load(JSContext* context, const char* name, void* opaque);
  static void Rejection(JSContext* context, JSValueConst promise,
                        JSValueConst reason, bool handled, void* opaque);
  static int InitNative(JSContext* context, JSModuleDef* module);
  static JSValue NativeSend(JSContext* context, JSValueConst self, int argc,
                            JSValueConst* argv);
  static JSValue NativeConsole(JSContext* context, JSValueConst self, int argc,
                               JSValueConst* argv);
  static JSValue NativeSetTimer(JSContext* context, JSValueConst self, int argc,
                                JSValueConst* argv);
  static JSValue NativeClearTimer(JSContext* context, JSValueConst self,
                                  int argc, JSValueConst* argv);
  static JSValue NativeInfo(JSContext* context, JSValueConst self, int argc,
                            JSValueConst* argv);
  static JSValue NativeUtf8Encode(JSContext* context, JSValueConst self,
                                  int argc, JSValueConst* argv);
  static JSValue NativeUtf8Decode(JSContext* context, JSValueConst self,
                                  int argc, JSValueConst* argv);
  static JSValue NativeSetDispatcher(JSContext* context, JSValueConst self,
                                     int argc, JSValueConst* argv);

  const Start start_;
  Outbox& outbox_;

  std::mutex mutex_;
  std::condition_variable wake_;
  std::deque<Event> events_;
  std::deque<Response> responses_;
  bool stop_requested_ = false;
  std::uint64_t dropped_ = 0;

  JSRuntime* runtime_ = nullptr;
  JSContext* context_ = nullptr;
  JSValue dispatcher_ = JS_UNDEFINED;
  std::map<std::uint32_t, Timer> timers_;
  std::uint32_t next_request_ = 1;
  std::chrono::steady_clock::time_point deadline_{};
  bool armed_ = false;
  bool run_limit_hit_ = false;
  MemoryBudget budget_;
  std::chrono::nanoseconds cpu_left_ = kCpuBurst;
  std::chrono::steady_clock::time_point cpu_refilled_at_;
  bool exited_ = false;
  bool booted_ = false;

  std::atomic<bool> finished_{false};
  std::thread thread_;
};

}

#endif
