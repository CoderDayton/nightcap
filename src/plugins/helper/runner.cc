#include "plugins/helper/runner.h"

#include <malloc.h>
#include <time.h>
#include <sys/socket.h>

#include <cerrno>
#include <cstring>
#include <utility>
#include <vector>

#include "plugins/helper/sdk_source.h"

namespace nightcap::plugins::helper {
namespace {

constexpr char kBootName[] = "<boot>";
constexpr char kNativeName[] = "nightcap:native";
constexpr char kInternalName[] = "nightcap:internal";
constexpr char kPluginName[] = "nightcap:plugin";
constexpr std::size_t kMaxTimers = 1000;
constexpr std::size_t kMaxStackBytes = 1024 * 1024;

PluginRunner* Self(JSContext* context) {
  return static_cast<PluginRunner*>(JS_GetContextOpaque(context));
}

bool IsSdkModule(std::string_view name) {
  return name == kInternalName || name == kPluginName;
}

// Resolves `name` against the folder of `base`. Empty when it leaves the
// plugin folder.
std::string Resolve(std::string_view base, std::string_view name) {
  std::vector<std::string> parts;
  if (name.rfind("./", 0) == 0 || name.rfind("../", 0) == 0) {
    const std::size_t slash = base.rfind('/');
    std::string_view folder =
        slash == std::string_view::npos ? "" : base.substr(0, slash);
    std::size_t start = 0;
    while (!folder.empty() && start <= folder.size()) {
      const std::size_t end = folder.find('/', start);
      parts.emplace_back(folder.substr(start, end - start));
      if (end == std::string_view::npos) break;
      start = end + 1;
    }
  }
  std::size_t start = 0;
  for (;;) {
    const std::size_t end = name.find('/', start);
    const std::string_view part = name.substr(start, end - start);
    if (part == "..") {
      if (parts.empty()) return {};
      parts.pop_back();
    } else if (!part.empty() && part != ".") {
      parts.emplace_back(part);
    }
    if (end == std::string_view::npos) break;
    start = end + 1;
  }
  std::string out;
  for (const std::string& part : parts) {
    if (!out.empty()) out += '/';
    out += part;
  }
  return out;
}

std::string RunLimitText(std::uint32_t run_limit_ms) {
  return "a call ran longer than " + std::to_string(run_limit_ms) +
         " ms. Split long work into steps with await or setTimeout.";
}

// QuickJS's own message; a plugin's Error that merely mentions memory is not.
bool IsOutOfMemory(const std::string& text) {
  return text.rfind("InternalError: out of memory", 0) == 0;
}

// The memory limit lives here, not in JS_SetMemoryLimit, so a refusal is
// known even when QuickJS can't allocate the text of its error.
bool Admit(MemoryBudget* budget, std::size_t used, std::size_t size) {
  if (budget->limit != 0 && used + size > budget->limit) {
    budget->refused = true;
    return false;
  }
  return true;
}

void* BudgetMalloc(void* opaque, std::size_t size) {
  auto* budget = static_cast<MemoryBudget*>(opaque);
  if (!Admit(budget, budget->used, size)) return nullptr;
  void* block = std::malloc(size);
  if (block != nullptr) budget->used += malloc_usable_size(block);
  return block;
}

void* BudgetCalloc(void* opaque, std::size_t count, std::size_t size) {
  if (size != 0 && count > SIZE_MAX / size) return nullptr;
  auto* budget = static_cast<MemoryBudget*>(opaque);
  if (!Admit(budget, budget->used, count * size)) return nullptr;
  void* block = std::calloc(count, size);
  if (block != nullptr) budget->used += malloc_usable_size(block);
  return block;
}

void BudgetFree(void* opaque, void* block) {
  if (block == nullptr) return;
  static_cast<MemoryBudget*>(opaque)->used -= malloc_usable_size(block);
  std::free(block);
}

void* BudgetRealloc(void* opaque, void* block, std::size_t size) {
  if (block == nullptr) return BudgetMalloc(opaque, size);
  if (size == 0) {
    BudgetFree(opaque, block);
    return nullptr;
  }
  auto* budget = static_cast<MemoryBudget*>(opaque);
  const std::size_t old_size = malloc_usable_size(block);
  if (!Admit(budget, budget->used - old_size, size)) return nullptr;
  void* moved = std::realloc(block, size);
  if (moved == nullptr) return nullptr;
  budget->used = budget->used - old_size + malloc_usable_size(moved);
  return moved;
}

std::size_t BudgetUsableSize(const void* block) {
  return malloc_usable_size(const_cast<void*>(block));
}

constexpr JSMallocFunctions kBudgetFunctions = {
    BudgetCalloc, BudgetMalloc, BudgetFree, BudgetRealloc, BudgetUsableSize};

JSValue FromJson(JSContext* context, const nlohmann::json& value) {
  const std::string text =
      value.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
  return JS_ParseJSON(context, text.c_str(), text.size(), "<host>");
}

}

bool Outbox::Send(const Message& message) {
  const std::string frame = EncodeFrame(message);
  if (frame.empty()) return false;
  std::lock_guard<std::mutex> lock(mutex_);
  if (broken_) return false;
  std::size_t sent = 0;
  while (sent < frame.size()) {
    const ssize_t n = ::send(descriptor_, frame.data() + sent,
                             frame.size() - sent, MSG_NOSIGNAL);
    if (n < 0 && errno == EINTR) continue;
    if (n <= 0) {
      broken_ = true;
      return false;
    }
    sent += static_cast<std::size_t>(n);
  }
  return true;
}

PluginRunner::PluginRunner(Start start, Outbox& outbox)
    : start_(std::move(start)), outbox_(outbox) {
  thread_ = std::thread([this] { Run(); });
}

PluginRunner::~PluginRunner() {
  RequestStop();
  if (thread_.joinable()) thread_.join();
}

void PluginRunner::Deliver(Event event) {
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (events_.size() >= kInboxEvents) {
      ++dropped_;
      return;
    }
    events_.push_back(std::move(event));
  }
  wake_.notify_one();
}

void PluginRunner::Deliver(Response response) {
  {
    std::lock_guard<std::mutex> lock(mutex_);
    responses_.push_back(std::move(response));
  }
  wake_.notify_one();
}

void PluginRunner::RequestStop() {
  {
    std::lock_guard<std::mutex> lock(mutex_);
    stop_requested_ = true;
  }
  wake_.notify_one();
}

void PluginRunner::Run() {
  if (Boot()) Loop();
  if (context_ != nullptr) {
    JS_FreeValue(context_, dispatcher_);
    dispatcher_ = JS_UNDEFINED;
    JS_FreeContext(context_);
  }
  if (runtime_ != nullptr) JS_FreeRuntime(runtime_);
  context_ = nullptr;
  runtime_ = nullptr;
  finished_ = true;
}

template <typename Call>
bool PluginRunner::Guarded(Call call) {
  run_limit_hit_ = false;
  budget_.refused = false;
  deadline_ = std::chrono::steady_clock::now() +
              std::chrono::milliseconds(start_.run_limit_ms);
  armed_ = true;
  const std::chrono::nanoseconds cpu_before = ThreadCpuTime();
  JSValue result = call();
  const bool ok = CheckException(result) && RunJobs();
  armed_ = false;
  ChargeCpu(ThreadCpuTime() - cpu_before);
  return ok && !exited_;
}

std::chrono::nanoseconds PluginRunner::ThreadCpuTime() {
  timespec now{};
  clock_gettime(CLOCK_THREAD_CPUTIME_ID, &now);
  return std::chrono::seconds(now.tv_sec) + std::chrono::nanoseconds(now.tv_nsec);
}

// A bucket of CPU time: a plugin may use a full core for a few seconds, but
// not more than a quarter of one for long. Mining or a runaway loop split
// into timers stays under the run limit and still ends here.
void PluginRunner::ChargeCpu(std::chrono::nanoseconds used) {
  const auto now = std::chrono::steady_clock::now();
  if (cpu_refilled_at_ == std::chrono::steady_clock::time_point{}) {
    cpu_refilled_at_ = now;
  }
  cpu_left_ += (now - cpu_refilled_at_) / kCpuShareDivisor;
  cpu_left_ = std::min<std::chrono::nanoseconds>(cpu_left_, kCpuBurst);
  cpu_refilled_at_ = now;
  cpu_left_ -= used;
  if (cpu_left_ < std::chrono::nanoseconds::zero()) {
    Finish(ExitReason::kCpuLimit,
           "kept the CPU busy: plugins may use a quarter of one core over "
           "time. Do less work per step, or wait longer between steps.");
  }
}

bool PluginRunner::RunJobs() {
  for (;;) {
    JSContext* job_context = nullptr;
    const int ran = JS_ExecutePendingJob(runtime_, &job_context);
    if (ran == 0) return true;
    if (ran < 0 && !CheckException(JS_EXCEPTION)) return false;
  }
}

// False once the plugin has to stop.
bool PluginRunner::CheckException(JSValue value) {
  if (!JS_IsException(value)) {
    JS_FreeValue(context_, value);
    return true;
  }
  JSValue exception = JS_GetException(context_);
  const std::string text = ExceptionText(exception);
  const bool uncatchable = JS_IsUncatchableError(exception);
  JS_FreeValue(context_, exception);
  if (run_limit_hit_) {
    Finish(ExitReason::kRunLimit, RunLimitText(start_.run_limit_ms));
    return false;
  }
  if (IsMemoryLimit(text)) {
    Finish(ExitReason::kMemoryLimit,
           "used more than " +
               std::to_string(start_.memory_limit_bytes >> 20) + " MiB");
    return false;
  }
  if (uncatchable || !booted_) {
    Finish(ExitReason::kError, text);
    return false;
  }
  outbox_.Send(Console{start_.plugin, ConsoleLevel::kError, text});
  return true;
}

// At the limit QuickJS can fail to allocate the text of its own error, so
// the refusal is the signal; the text covers malloc itself failing.
bool PluginRunner::IsMemoryLimit(const std::string& text) {
  return budget_.refused || IsOutOfMemory(text);
}

std::string PluginRunner::ExceptionText(JSValue exception) {
  std::string text;
  const char* message = JS_ToCString(context_, exception);
  if (message != nullptr) {
    text = message;
    JS_FreeCString(context_, message);
  } else {
    JS_FreeValue(context_, JS_GetException(context_));
    text = "an error that cannot be shown";
  }
  if (JS_IsObject(exception)) {
    JSValue stack = JS_GetPropertyStr(context_, exception, "stack");
    const char* trace = JS_IsString(stack) ? JS_ToCString(context_, stack)
                                           : nullptr;
    if (trace != nullptr) {
      if (*trace != '\0') text += std::string("\n") + trace;
      JS_FreeCString(context_, trace);
    }
    JS_FreeValue(context_, stack);
  }
  while (!text.empty() && text.back() == '\n') text.pop_back();
  return text;
}

void PluginRunner::Finish(ExitReason reason, std::string detail) {
  if (exited_) return;
  exited_ = true;
  outbox_.Send(Exited{start_.plugin, reason, std::move(detail)});
}

bool PluginRunner::Dispatch(const char* kind, JSValue data) {
  // Building the payload can run out of memory.
  if (JS_IsException(data)) return CheckException(data) && !exited_;
  if (!JS_IsFunction(context_, dispatcher_)) {
    JS_FreeValue(context_, data);
    return true;
  }
  JSValue args[2] = {JS_NewString(context_, kind), data};
  const bool ok = Guarded([&] {
    return JS_Call(context_, dispatcher_, JS_UNDEFINED, 2, args);
  });
  JS_FreeValue(context_, args[0]);
  JS_FreeValue(context_, args[1]);
  return ok;
}

void PluginRunner::Loop() {
  using Clock = std::chrono::steady_clock;
  while (!exited_) {
    std::deque<Event> events;
    std::deque<Response> responses;
    bool stopping = false;
    {
      std::unique_lock<std::mutex> lock(mutex_);
      auto ready = [this] {
        return stop_requested_ || !events_.empty() || !responses_.empty();
      };
      if (timers_.empty()) {
        wake_.wait(lock, ready);
      } else {
        Clock::time_point due = Clock::time_point::max();
        for (const auto& [id, timer] : timers_) due = std::min(due, timer.due);
        wake_.wait_until(lock, due, ready);
      }
      // Events queued before the stop still run, so session.stop reaches
      // its handlers.
      stopping = stop_requested_;
      events.swap(events_);
      responses.swap(responses_);
    }
    for (const Response& response : responses) {
      nlohmann::json data = {{"id", response.id}, {"result", response.result}};
      data["status"] = response.status == ResponseStatus::kOk       ? "ok"
                       : response.status == ResponseStatus::kDenied ? "denied"
                                                                    : "error";
      if (response.capability) {
        data["capability"] = Describe(*response.capability).name;
      }
      data["message"] = response.message;
      if (!Dispatch("response", FromJson(context_, data))) return;
    }
    for (const Event& event : events) {
      const nlohmann::json data = {{"event", event.event},
                                   {"payload", event.payload},
                                   {"seq", event.sequence}};
      if (!Dispatch("event", FromJson(context_, data))) return;
    }
    if (stopping) {
      Finish(ExitReason::kStopped, {});
      return;
    }
    const Clock::time_point now = Clock::now();
    std::vector<std::uint32_t> due;
    for (auto it = timers_.begin(); it != timers_.end();) {
      if (it->second.due > now) {
        ++it;
        continue;
      }
      due.push_back(it->first);
      if (it->second.repeat) {
        it->second.due = std::max(
            it->second.due + std::chrono::milliseconds(it->second.interval_ms),
            now);
        ++it;
      } else {
        it = timers_.erase(it);
      }
    }
    for (std::uint32_t id : due) {
      if (!Dispatch("timer", JS_NewUint32(context_, id))) return;
    }
  }
}

int PluginRunner::Interrupt(JSContext*, void* opaque) {
  auto* self = static_cast<PluginRunner*>(opaque);
  if (!self->armed_ ||
      std::chrono::steady_clock::now() < self->deadline_) {
    return 0;
  }
  self->run_limit_hit_ = true;
  return 1;
}

char* PluginRunner::Normalize(JSContext* context, const char* base,
                              const char* name, void*) {
  const std::string_view requested(name);
  const std::string_view from(base);
  if (requested.rfind("nightcap:", 0) == 0) {
    // Only the SDK reaches its internals.
    const bool internal = requested == kNativeName || requested == kInternalName;
    const bool allowed = requested == kPluginName ||
                         (requested == kInternalName && from == kBootName) ||
                         (internal && IsSdkModule(from));
    if (!allowed) {
      JS_ThrowReferenceError(context, "no module named \"%s\"", name);
      return nullptr;
    }
    return js_strdup(context, name);
  }
  const bool relative = requested.rfind("./", 0) == 0 ||
                        requested.rfind("../", 0) == 0;
  if (!relative && from != kBootName) {
    JS_ThrowReferenceError(
        context,
        "\"%s\": a plugin imports only its own files, with ./ or ../. "
        "Bundle packages into the plugin with a bundler such as esbuild.",
        name);
    return nullptr;
  }
  const std::string path = Resolve(from == kBootName ? "" : from, requested);
  if (path.empty() || Self(context)->start_.modules.count(path) == 0) {
    JS_ThrowReferenceError(context, "no module \"%s\" in this plugin", name);
    return nullptr;
  }
  return js_strdup(context, path.c_str());
}

JSModuleDef* PluginRunner::Load(JSContext* context, const char* name,
                                void*) {
  const std::string_view module(name);
  if (module == kNativeName) {
    JSModuleDef* native =
        JS_NewCModule(context, name, &PluginRunner::InitNative);
    if (native == nullptr) return nullptr;
    for (const char* exported :
         {"send", "console", "setTimer", "clearTimer", "setDispatcher",
          "info", "utf8Encode", "utf8Decode"}) {
      if (JS_AddModuleExport(context, native, exported) < 0) return nullptr;
    }
    return native;
  }
  const char* source = nullptr;
  std::size_t size = 0;
  if (module == kInternalName) {
    source = kInternalModule;
    size = std::strlen(kInternalModule);
  } else if (module == kPluginName) {
    source = kPluginModule;
    size = std::strlen(kPluginModule);
  } else {
    const auto& modules = Self(context)->start_.modules;
    const auto found = modules.find(std::string(module));
    if (found == modules.end()) {
      JS_ThrowReferenceError(context, "no module \"%s\"", name);
      return nullptr;
    }
    source = found->second.c_str();
    size = found->second.size();
  }
  JSValue compiled = JS_Eval(context, source, size, name,
                             JS_EVAL_TYPE_MODULE | JS_EVAL_FLAG_COMPILE_ONLY);
  if (JS_IsException(compiled)) return nullptr;
  auto* loaded = static_cast<JSModuleDef*>(JS_VALUE_GET_PTR(compiled));
  JS_FreeValue(context, compiled);
  return loaded;
}

void PluginRunner::Rejection(JSContext* context, JSValueConst,
                             JSValueConst reason, bool handled, void*) {
  PluginRunner* self = Self(context);
  if (handled || !self->booted_) return;
  self->outbox_.Send(Console{self->start_.plugin, ConsoleLevel::kError,
                             "unhandled rejection: " +
                                 self->ExceptionText(reason)});
}

int PluginRunner::InitNative(JSContext* context, JSModuleDef* module) {
  struct Native {
    const char* name;
    JSCFunction* function;
    int length;
  };
  const Native natives[] = {
      {"send", &PluginRunner::NativeSend, 2},
      {"console", &PluginRunner::NativeConsole, 2},
      {"setTimer", &PluginRunner::NativeSetTimer, 3},
      {"clearTimer", &PluginRunner::NativeClearTimer, 1},
      {"setDispatcher", &PluginRunner::NativeSetDispatcher, 1},
      {"info", &PluginRunner::NativeInfo, 0},
      {"utf8Encode", &PluginRunner::NativeUtf8Encode, 1},
      {"utf8Decode", &PluginRunner::NativeUtf8Decode, 1},
  };
  for (const Native& native : natives) {
    JSValue function =
        JS_NewCFunction(context, native.function, native.name, native.length);
    if (JS_SetModuleExport(context, module, native.name, function) < 0) {
      return -1;
    }
  }
  return 0;
}

JSValue PluginRunner::NativeSend(JSContext* context, JSValueConst, int argc,
                                 JSValueConst* argv) {
  PluginRunner* self = Self(context);
  if (argc < 2) return JS_ThrowTypeError(context, "send(method, params)");
  const char* method = JS_ToCString(context, argv[0]);
  if (method == nullptr) return JS_EXCEPTION;
  std::size_t params_size = 0;
  const char* params = JS_ToCStringLen(context, &params_size, argv[1]);
  if (params == nullptr) {
    JS_FreeCString(context, method);
    return JS_EXCEPTION;
  }
  Request request;
  request.id = self->next_request_++;
  request.plugin = self->start_.plugin;
  request.method = method;
  request.params = nlohmann::json::parse(params, params + params_size, nullptr,
                                         false);
  JS_FreeCString(context, method);
  JS_FreeCString(context, params);
  if (!request.params.is_object()) {
    return JS_ThrowTypeError(context, "params must be an object");
  }
  if (!self->outbox_.Send(request)) {
    return JS_ThrowRangeError(
        context, "the request is too large, or the game has closed");
  }
  return JS_NewUint32(context, request.id);
}

JSValue PluginRunner::NativeConsole(JSContext* context, JSValueConst,
                                    int argc, JSValueConst* argv) {
  PluginRunner* self = Self(context);
  int32_t level = 0;
  if (argc < 2 || JS_ToInt32(context, &level, argv[0]) < 0) {
    return JS_EXCEPTION;
  }
  const char* text = JS_ToCString(context, argv[1]);
  if (text == nullptr) return JS_EXCEPTION;
  Console line{self->start_.plugin,
               level == 2   ? ConsoleLevel::kError
               : level == 1 ? ConsoleLevel::kWarn
                            : ConsoleLevel::kLog,
               text};
  JS_FreeCString(context, text);
  self->outbox_.Send(line);
  return JS_UNDEFINED;
}

JSValue PluginRunner::NativeSetTimer(JSContext* context, JSValueConst,
                                     int argc, JSValueConst* argv) {
  PluginRunner* self = Self(context);
  uint32_t id = 0;
  double ms = 0;
  if (argc < 3 || JS_ToUint32(context, &id, argv[0]) < 0 ||
      JS_ToFloat64(context, &ms, argv[1]) < 0) {
    return JS_EXCEPTION;
  }
  if (self->timers_.size() >= kMaxTimers && self->timers_.count(id) == 0) {
    return JS_ThrowRangeError(context, "too many timers");
  }
  const auto interval = static_cast<std::uint32_t>(
      ms < 0 ? 0 : ms > 86400000.0 ? 86400000.0 : ms);
  Timer& timer = self->timers_[id];
  timer.interval_ms = interval;
  timer.repeat = JS_ToBool(context, argv[2]);
  timer.due = std::chrono::steady_clock::now() +
              std::chrono::milliseconds(interval);
  return JS_UNDEFINED;
}

JSValue PluginRunner::NativeClearTimer(JSContext* context, JSValueConst,
                                       int argc, JSValueConst* argv) {
  uint32_t id = 0;
  if (argc < 1 || JS_ToUint32(context, &id, argv[0]) < 0) return JS_EXCEPTION;
  Self(context)->timers_.erase(id);
  return JS_UNDEFINED;
}

JSValue PluginRunner::NativeInfo(JSContext* context, JSValueConst, int,
                                 JSValueConst*) {
  const Start& start = Self(context)->start_;
  return FromJson(context, {{"edition", start.edition},
                            {"version", start.version},
                            {"dev", start.dev},
                            {"prefs", start.prefs}});
}

// String to UTF-8 bytes (a Uint8Array).
JSValue PluginRunner::NativeUtf8Encode(JSContext* context, JSValueConst, int argc,
                                       JSValueConst* argv) {
  std::size_t size = 0;
  const char* text =
      JS_ToCStringLen(context, &size, argc > 0 ? argv[0] : JS_UNDEFINED);
  if (text == nullptr) return JS_EXCEPTION;
  JSValue bytes = JS_NewUint8ArrayCopy(
      context, reinterpret_cast<const uint8_t*>(text), size);
  JS_FreeCString(context, text);
  return bytes;
}

// UTF-8 bytes (a Uint8Array or ArrayBuffer) to a string. Bad sequences
// become U+FFFD.
JSValue PluginRunner::NativeUtf8Decode(JSContext* context, JSValueConst, int argc,
                                       JSValueConst* argv) {
  if (argc < 1) return JS_NewString(context, "");
  std::size_t size = 0;
  const uint8_t* data = JS_GetUint8Array(context, &size, argv[0]);
  if (data == nullptr) {
    JS_FreeValue(context, JS_GetException(context));
    data = JS_GetArrayBuffer(context, &size, argv[0]);
  }
  if (data == nullptr) {
    return JS_ThrowTypeError(context, "expected a Uint8Array or ArrayBuffer");
  }
  return JS_NewStringLen(context, reinterpret_cast<const char*>(data), size);
}

JSValue PluginRunner::NativeSetDispatcher(JSContext* context, JSValueConst,
                                          int argc, JSValueConst* argv) {
  PluginRunner* self = Self(context);
  if (argc < 1 || !JS_IsFunction(context, argv[0])) {
    return JS_ThrowTypeError(context, "setDispatcher(function)");
  }
  JS_FreeValue(context, self->dispatcher_);
  self->dispatcher_ = JS_DupValue(context, argv[0]);
  return JS_UNDEFINED;
}

bool PluginRunner::Boot() {
  budget_.limit = start_.memory_limit_bytes;
  runtime_ = JS_NewRuntime2(&kBudgetFunctions, &budget_);
  if (runtime_ == nullptr) {
    Finish(ExitReason::kError, "could not create the JavaScript runtime");
    return false;
  }
  JS_SetMaxStackSize(runtime_, kMaxStackBytes);
  JS_SetInterruptHandler(runtime_, &PluginRunner::Interrupt, this);
  JS_SetModuleLoaderFunc(runtime_, &PluginRunner::Normalize,
                         &PluginRunner::Load, this);
  JS_SetHostPromiseRejectionTracker(runtime_, &PluginRunner::Rejection, this);
  context_ = JS_NewContext(runtime_);
  if (context_ == nullptr) {
    Finish(ExitReason::kMemoryLimit, "could not create the context");
    return false;
  }
  JS_SetContextOpaque(context_, this);

  // The SDK's setup runs before any plugin code.
  const std::string boot = std::string("import \"") + kInternalName +
                           "\";\nimport " +
                           nlohmann::json(start_.entry).dump() + ";\n";
  JSValue promise = JS_UNDEFINED;
  const bool ran = Guarded([&] {
    promise = JS_Eval(context_, boot.c_str(), boot.size(), kBootName,
                      JS_EVAL_TYPE_MODULE);
    return JS_IsException(promise) ? JS_EXCEPTION : JS_UNDEFINED;
  });
  if (!ran) {
    // Still held when a job failed; JS_FreeRuntime asserts on leaks.
    JS_FreeValue(context_, promise);
    return false;
  }
  if (JS_PromiseState(context_, promise) == JS_PROMISE_REJECTED) {
    JSValue reason = JS_PromiseResult(context_, promise);
    const std::string text = ExceptionText(reason);
    JS_FreeValue(context_, reason);
    JS_FreeValue(context_, promise);
    // A module that throws, even uncatchably, rejects its promise instead.
    if (run_limit_hit_) {
      Finish(ExitReason::kRunLimit, RunLimitText(start_.run_limit_ms));
    } else {
      Finish(IsMemoryLimit(text) ? ExitReason::kMemoryLimit
                                 : ExitReason::kError,
             text);
    }
    return false;
  }
  JS_FreeValue(context_, promise);
  JSMemoryUsage usage;
  JS_ComputeMemoryUsage(runtime_, &usage);
  booted_ = true;
  outbox_.Send(Started{start_.plugin,
                       static_cast<std::uint64_t>(usage.malloc_size)});
  return true;
}

}
