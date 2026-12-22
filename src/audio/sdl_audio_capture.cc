#include "mocktail/audio/sdl_audio_capture.h"

#include <SDL3/SDL.h>
#include <pthread.h>

#include <algorithm>
#include <atomic>
#include <charconv>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <limits>
#include <memory>
#include <mutex>
#include <new>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace mocktail::audio {
namespace {

class SdlAudioCapture;

struct SdlRecordingSubsystemState {
  std::mutex mutex;
  std::uint32_t configured_device_id = 0;
  std::string configured_device_name = "default";
  std::vector<SdlAudioCapture *> live_captures;
};

SdlRecordingSubsystemState& RecordingSubsystemState() {
  static SdlRecordingSubsystemState state;
  return state;
}

Status SdlError(const char* operation) {
  std::string message(operation);
  message.append(": ");
  const char* detail = SDL_GetError();
  message.append(detail != nullptr && detail[0] != '\0' ? detail
                                                        : "unknown SDL error");
  return Status::Error(StatusCode::kPlatformError, std::move(message));
}

Status InvalidArgument(std::string message) {
  return Status::Error(StatusCode::kInvalidArgument, std::move(message));
}

Status FailedPrecondition(std::string message) {
  return Status::Error(StatusCode::kFailedPrecondition, std::move(message));
}

bool AudioSubsystemInitialized() {
  return (SDL_WasInit(SDL_INIT_AUDIO) & SDL_INIT_AUDIO) != 0;
}

SDL_AudioFormat ToSdlFormat(PcmSampleFormat format) {
  switch (format) {
    case PcmSampleFormat::kUnsigned8:
      return SDL_AUDIO_U8;
    case PcmSampleFormat::kSigned16LittleEndian:
      return SDL_AUDIO_S16LE;
    case PcmSampleFormat::kSigned32LittleEndian:
      return SDL_AUDIO_S32LE;
    case PcmSampleFormat::kFloat32LittleEndian:
      return SDL_AUDIO_F32LE;
  }
  return SDL_AUDIO_UNKNOWN;
}

SDL_AudioStream* OpenRecordingStream(SDL_AudioDeviceID device,
                                     const SDL_AudioSpec& spec,
                                     std::size_t frames_per_buffer,
                                     bool short_period,
                                     SDL_AudioStreamCallback callback,
                                     void* userdata) {
  std::lock_guard<std::mutex> open_lock(SdlAudioDeviceOpenMutex());
  const bool set_hint =
      short_period &&
      SDL_GetHint(SDL_HINT_AUDIO_DEVICE_SAMPLE_FRAMES) == nullptr;
  if (set_hint) {
    SDL_SetHint(SDL_HINT_AUDIO_DEVICE_SAMPLE_FRAMES,
                std::to_string(std::max<std::size_t>(frames_per_buffer, 1))
                    .c_str());
  }
  SDL_AudioStream* stream =
      SDL_OpenAudioDeviceStream(device, &spec, callback, userdata);
  if (set_hint) SDL_ResetHint(SDL_HINT_AUDIO_DEVICE_SAMPLE_FRAMES);
  return stream;
}

// Hands captured frames from SDL's audio thread to a thread of its own, which
// runs the data callback. The callback calls into the game over JNI, and a
// slow or re-entrant call there must not hold up SDL's thread, which
// Shutdown waits on while holding the capture locks.
class CaptureDelivery final {
 public:
  // 8 frames is 80 ms of 10 ms frames; older frames are dropped past that.
  static constexpr std::size_t kSlots = 8;

  CaptureDelivery(std::size_t frame_bytes, AudioCaptureDataCallback callback,
                  void* context)
      : frame_bytes_(frame_bytes),
        buffer_(frame_bytes),
        scratch_(frame_bytes),
        ring_(frame_bytes * kSlots),
        callback_(callback),
        context_(context) {}

  std::size_t frame_bytes() const { return frame_bytes_; }
  std::uint8_t* buffer() { return buffer_.data(); }
  // Only SDL's audio thread reads into it.
  std::uint8_t* scratch() { return scratch_.data(); }

  void Push() {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      if (count_ == kSlots) {
        head_ = (head_ + 1) % kSlots;
        --count_;
      }
      std::memcpy(ring_.data() + ((head_ + count_) % kSlots) * frame_bytes_,
                  scratch_.data(), frame_bytes_);
      ++count_;
    }
    ready_.notify_one();
  }

  void SetDelivering(bool delivering) {
    std::lock_guard<std::mutex> lock(mutex_);
    delivering_ = delivering;
    if (!delivering) {
      count_ = 0;
    }
  }

  void Stop() {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      stopping_ = true;
    }
    ready_.notify_all();
  }

  bool OnDeliveryThread() const { return t_running_delivery == this; }

  // Waits out a callback already running, so none arrives after Stop()
  // returns. A callback that stops its own capture does not wait on itself.
  void WaitIdle() {
    if (OnDeliveryThread()) {
      return;
    }
    std::unique_lock<std::mutex> lock(mutex_);
    idle_.wait(lock, [this] { return !in_callback_; });
  }

  void Run() {
    t_running_delivery = this;
    for (;;) {
      std::unique_lock<std::mutex> lock(mutex_);
      ready_.wait(lock, [this] { return stopping_ || count_ > 0; });
      if (stopping_) {
        return;
      }
      std::memcpy(buffer_.data(), ring_.data() + head_ * frame_bytes_,
                  frame_bytes_);
      head_ = (head_ + 1) % kSlots;
      --count_;
      if (!delivering_) {
        continue;
      }
      in_callback_ = true;
      lock.unlock();
      callback_(context_, frame_bytes_);
      lock.lock();
      in_callback_ = false;
      lock.unlock();
      idle_.notify_all();
    }
  }

  // Started with pthread_create so a failure is an error, not an abort:
  // this target builds without exceptions.
  static bool StartThread(const std::shared_ptr<CaptureDelivery>& delivery,
                          pthread_t* thread) {
    auto* owner = new (std::nothrow) std::shared_ptr<CaptureDelivery>(delivery);
    if (owner == nullptr) {
      return false;
    }
    if (pthread_create(thread, nullptr, &ThreadMain, owner) != 0) {
      delete owner;
      return false;
    }
    return true;
  }

 private:
  const std::size_t frame_bytes_;
  std::vector<std::uint8_t> buffer_;
  std::vector<std::uint8_t> scratch_;
  std::vector<std::uint8_t> ring_;
  AudioCaptureDataCallback callback_ = nullptr;
  void* context_ = nullptr;
  std::mutex mutex_;
  std::condition_variable ready_;
  std::size_t head_ = 0;
  std::size_t count_ = 0;
  bool delivering_ = false;
  bool stopping_ = false;
  bool in_callback_ = false;
  std::condition_variable idle_;

  static thread_local const CaptureDelivery* t_running_delivery;

  static void* ThreadMain(void* argument) {
    // The thread owns a reference, so a callback that destroys its capture
    // does not pull the delivery state out from under it.
    std::unique_ptr<std::shared_ptr<CaptureDelivery>> owner(
        static_cast<std::shared_ptr<CaptureDelivery>*>(argument));
    (*owner)->Run();
    return nullptr;
  }
};

thread_local const CaptureDelivery* CaptureDelivery::t_running_delivery =
    nullptr;

class SdlAudioCapture final : public AudioCapture {
 public:
  SdlAudioCapture(PcmSpec spec, std::size_t frames_per_buffer,
                  std::vector<std::uint8_t> buffer, SDL_AudioStream* stream,
                  AudioCaptureDataCallback callback, void* callback_context,
                  bool short_period)
      : output_spec_(spec),
        frames_per_buffer_(frames_per_buffer),
        short_period_(short_period),
        delivery_(std::make_shared<CaptureDelivery>(buffer.size(), callback,
                                                    callback_context)),
        stream_(stream) {}

  bool StartDelivery() {
    delivery_started_ =
        CaptureDelivery::StartThread(delivery_, &delivery_thread_);
    return delivery_started_;
  }

  ~SdlAudioCapture() override { Shutdown(); }

  const PcmSpec& output_spec() const override { return output_spec_; }
  void* buffer_data() override { return delivery_->buffer(); }
  std::size_t buffer_size_bytes() const override {
    return delivery_->frame_bytes();
  }
  std::size_t frames_per_buffer() const override {
    return frames_per_buffer_;
  }

  void AdoptStream(SDL_AudioStream* stream, std::uint32_t device_id) {
    stream_ = stream;
    device_id_ = device_id;
  }

  // Under operation_mutex(). 0 is the default device.
  std::uint32_t device_id() const { return device_id_; }

  void MarkRegistered() { registered_ = true; }

  Status Start() override {
    std::lock_guard<std::mutex> lock(operation_mutex_);
    if (stream_ == nullptr || stopping_.load(std::memory_order_acquire)) {
      return FailedPrecondition("SDL audio capture is shut down");
    }
    if (running_.load(std::memory_order_acquire)) {
      return Status::Ok();
    }
    delivery_->SetDelivering(true);
    if (!SDL_ResumeAudioStreamDevice(stream_)) {
      delivery_->SetDelivering(false);
      return SdlError("SDL_ResumeAudioStreamDevice");
    }
    running_.store(true, std::memory_order_release);
    return Status::Ok();
  }

  Status Stop() override {
    Status status = StopLocked();
    // Outside operation_mutex_: the callback being waited on may need it.
    delivery_->WaitIdle();
    return status;
  }

  Status StopLocked() {
    std::lock_guard<std::mutex> lock(operation_mutex_);
    if (stream_ == nullptr || stopping_.load(std::memory_order_acquire)) {
      return Status::Ok();
    }
    running_.store(false, std::memory_order_release);
    delivery_->SetDelivering(false);
    if (!SDL_PauseAudioStreamDevice(stream_)) {
      return SdlError("SDL_PauseAudioStreamDevice");
    }
    if (!SDL_ClearAudioStream(stream_)) {
      return SdlError("SDL_ClearAudioStream");
    }
    return Status::Ok();
  }

  void Shutdown() override {
    {
      auto &state = RecordingSubsystemState();
      std::lock_guard<std::mutex> registry_lock(state.mutex);
      std::lock_guard<std::mutex> lock(operation_mutex_);
      if (stream_ != nullptr) {
        stopping_.store(true, std::memory_order_release);
        running_.store(false, std::memory_order_release);
        (void)SDL_PauseAudioStreamDevice(stream_);
        SDL_DestroyAudioStream(stream_);
        stream_ = nullptr;
        if (registered_) {
          registered_ = false;
          auto &captures = state.live_captures;
          captures.erase(std::remove(captures.begin(), captures.end(), this),
                         captures.end());
        }
      }
    }
    // Joined without the locks: a callback in flight may be waiting on them.
    delivery_->Stop();
    if (delivery_started_) {
      delivery_started_ = false;
      if (delivery_->OnDeliveryThread()) {
        pthread_detach(delivery_thread_);
      } else {
        pthread_join(delivery_thread_, nullptr);
      }
    }
  }

  std::mutex &operation_mutex() { return operation_mutex_; }

  // The registry and operation mutexes are held throughout a migration.
  Status PrepareSwitch(std::uint32_t id) {
    SDL_AudioSpec spec{};
    spec.format = ToSdlFormat(output_spec_.format);
    spec.channels = output_spec_.channels;
    spec.freq = output_spec_.sample_rate_hz;
    replacement_device_id_ = id;
    replacement_ = OpenRecordingStream(
        id == 0 ? SDL_AUDIO_DEVICE_DEFAULT_RECORDING : id, spec,
        frames_per_buffer_, short_period_, &OnAudioAvailable, this);
    return replacement_ ? Status::Ok()
                        : SdlError("open replacement microphone");
  }

  Status PauseForSwitch() {
    if (!SDL_PauseAudioStreamDevice(stream_))
      return SdlError("pause old microphone");
    // Wait for an in-flight callback before the replacement can use scratch.
    if (!SDL_LockAudioStream(stream_))
      return SdlError("lock old microphone");
    SDL_UnlockAudioStream(stream_);
    return Status::Ok();
  }

  Status StartReplacement() {
    if (running_.load(std::memory_order_acquire) &&
        !SDL_ResumeAudioStreamDevice(replacement_))
      return SdlError("resume replacement microphone");
    return Status::Ok();
  }

  void CancelReplacement() {
    if (replacement_) {
      SDL_DestroyAudioStream(replacement_);
      replacement_ = nullptr;
    }
  }

  Status RestoreAfterSwitch() {
    if (running_.load(std::memory_order_acquire) &&
        !SDL_ResumeAudioStreamDevice(stream_))
      return SdlError("restore original microphone");
    return Status::Ok();
  }

  void CommitSwitch() {
    SDL_DestroyAudioStream(stream_);
    stream_ = std::exchange(replacement_, nullptr);
    device_id_ = replacement_device_id_;
  }

  static void SDLCALL OnAudioAvailable(void* userdata,
                                       SDL_AudioStream* stream,
                                       int /*additional_amount*/,
                                       int /*total_amount*/) {
    auto* capture = static_cast<SdlAudioCapture*>(userdata);
    if (capture == nullptr || stream == nullptr ||
        capture->stopping_.load(std::memory_order_acquire) ||
        !capture->running_.load(std::memory_order_acquire)) {
      return;
    }
    CaptureDelivery& delivery = *capture->delivery_;
    const int frame_bytes = static_cast<int>(delivery.frame_bytes());
    while (!capture->stopping_.load(std::memory_order_acquire) &&
           capture->running_.load(std::memory_order_acquire)) {
      const int available = SDL_GetAudioStreamAvailable(stream);
      if (available < frame_bytes) {
        return;
      }
      const int read =
          SDL_GetAudioStreamData(stream, delivery.scratch(), frame_bytes);
      if (read != frame_bytes) {
        return;
      }
      delivery.Push();
    }
  }

 private:
  PcmSpec output_spec_;
  std::size_t frames_per_buffer_ = 0;
  const bool short_period_;
  std::shared_ptr<CaptureDelivery> delivery_;
  pthread_t delivery_thread_{};
  bool delivery_started_ = false;
  SDL_AudioStream* stream_ = nullptr;
  SDL_AudioStream *replacement_ = nullptr;
  std::uint32_t device_id_ = 0;
  std::uint32_t replacement_device_id_ = 0;
  std::mutex operation_mutex_;
  std::atomic<bool> running_{false};
  std::atomic<bool> stopping_{false};
  bool registered_ = false;
};

}  // namespace

Status ListSdlRecordingDevices(std::vector<SdlRecordingDevice>* devices) {
  if (devices == nullptr) {
    return InvalidArgument("SDL recording device output pointer is null");
  }
  devices->clear();
  if (!AudioSubsystemInitialized()) {
    return FailedPrecondition(
        "SDL audio subsystem must be initialized before device enumeration");
  }

  int count = 0;
  SDL_AudioDeviceID* ids = SDL_GetAudioRecordingDevices(&count);
  if (ids == nullptr) {
    return SdlError("SDL_GetAudioRecordingDevices");
  }
  devices->reserve(count > 0 ? static_cast<std::size_t>(count) : 0U);
  for (int index = 0; index < count; ++index) {
    const char* name = SDL_GetAudioDeviceName(ids[index]);
    if (name == nullptr || name[0] == '\0') {
      SDL_free(ids);
      devices->clear();
      return SdlError("SDL_GetAudioDeviceName(recording)");
    }
    devices->push_back(
        {static_cast<std::uint32_t>(ids[index]), std::string(name)});
  }
  SDL_free(ids);
  return Status::Ok();
}

Status ResolveSdlRecordingDevice(
    std::string_view requested,
    const std::vector<SdlRecordingDevice>& available_devices,
    std::uint32_t* recording_device_id, std::string* resolved_name) {
  if (recording_device_id == nullptr || resolved_name == nullptr) {
    return InvalidArgument("SDL recording selection output pointer is null");
  }
  *recording_device_id = 0;
  resolved_name->clear();
  if (requested.empty() || requested.size() > 512U) {
    return InvalidArgument(
        "audio input device must be `default`, `id:<number>`, or a bounded "
        "device name");
  }
  for (const unsigned char character : requested) {
    if (character < 0x20U || character == 0x7fU) {
      return InvalidArgument(
          "audio input device must not contain control bytes");
    }
  }
  if (requested == "default") {
    *resolved_name = "default";
    return Status::Ok();
  }

  if (requested.rfind("id:", 0) == 0) {
    std::uint32_t parsed = 0;
    const std::string_view value = requested.substr(3);
    const auto parse =
        std::from_chars(value.data(), value.data() + value.size(), parsed);
    if (value.empty() || parse.ec != std::errc{} ||
        parse.ptr != value.data() + value.size() || parsed == 0) {
      return InvalidArgument("audio input device ID is invalid");
    }
    const auto found =
        std::find_if(available_devices.begin(), available_devices.end(),
                     [parsed](const SdlRecordingDevice& device) {
                       return device.id == parsed;
                     });
    if (found == available_devices.end()) {
      return Status::Error(StatusCode::kUnavailable,
                           "configured audio input device ID is unavailable");
    }
    *recording_device_id = found->id;
    *resolved_name = found->name;
    return Status::Ok();
  }

  const SdlRecordingDevice* match = nullptr;
  for (const SdlRecordingDevice& device : available_devices) {
    if (device.name != requested) {
      continue;
    }
    if (match != nullptr) {
      return Status::Error(
          StatusCode::kUnavailable,
          "audio input device name is ambiguous; use its printed `id:` "
          "selector");
    }
    match = &device;
  }
  if (match == nullptr) {
    return Status::Error(StatusCode::kUnavailable,
                         "configured audio input device is unavailable: " +
                             std::string(requested));
  }
  *recording_device_id = match->id;
  *resolved_name = match->name;
  return Status::Ok();
}

Status ConfigureSdlRecordingDevice(
    std::string_view requested,
    std::vector<SdlRecordingDevice>* available_devices,
    std::string* resolved_name) {
  if (available_devices == nullptr || resolved_name == nullptr) {
    return InvalidArgument("SDL recording configuration output is null");
  }
  Status status = ListSdlRecordingDevices(available_devices);
  if (!status.ok()) {
    available_devices->clear();
  }
  std::uint32_t recording_device_id = 0;
  status = ResolveSdlRecordingDevice(requested, *available_devices,
                                     &recording_device_id, resolved_name);
  // An unplugged or renamed mic must not stop the game from starting.
  if (status.code() == StatusCode::kUnavailable) {
    std::fprintf(stderr, "[nightcap][audio] %s; using the default input\n",
                 status.message().c_str());
    status = ResolveSdlRecordingDevice("default", *available_devices,
                                       &recording_device_id, resolved_name);
  }
  if (!status.ok()) {
    return status;
  }

  SdlRecordingSubsystemState& state = RecordingSubsystemState();
  std::lock_guard<std::mutex> lock(state.mutex);
  if (!state.live_captures.empty()) {
    return FailedPrecondition(
        "SDL recording device must be configured before opening a capture");
  }
  state.configured_device_id = recording_device_id;
  state.configured_device_name = *resolved_name;
  return Status::Ok();
}

Status GetConfiguredSdlRecordingDevice(std::uint32_t* recording_device_id,
                                       std::string* resolved_name) {
  if (recording_device_id == nullptr || resolved_name == nullptr) {
    return InvalidArgument(
        "configured SDL recording device output pointer is null");
  }
  if (!AudioSubsystemInitialized()) {
    return FailedPrecondition(
        "SDL audio subsystem must be initialized before reading input route");
  }
  SdlRecordingSubsystemState& state = RecordingSubsystemState();
  std::lock_guard<std::mutex> lock(state.mutex);
  *recording_device_id = state.configured_device_id;
  *resolved_name = state.configured_device_name;
  return Status::Ok();
}

Status CreateSdlAudioCapture(const SdlAudioCaptureOptions& options,
                             std::unique_ptr<AudioCapture>* capture) {
  if (capture == nullptr) {
    return InvalidArgument("audio capture output pointer is null");
  }
  capture->reset();
  Status status = ValidatePcmSpec(options.output_spec);
  if (!status.ok()) {
    return status;
  }
  if (options.data_callback == nullptr || options.frame_duration_ms == 0 ||
      options.frame_duration_ms > 1000 ||
      (static_cast<std::uint64_t>(options.output_spec.sample_rate_hz) *
       options.frame_duration_ms) %
              1000U !=
          0) {
    return InvalidArgument("SDL capture requires a valid fixed-frame callback");
  }

  const std::uint64_t frames =
      static_cast<std::uint64_t>(options.output_spec.sample_rate_hz) *
      options.frame_duration_ms / 1000U;
  const std::uint64_t buffer_bytes =
      frames * BytesPerFrame(options.output_spec);
  if (frames == 0 || buffer_bytes == 0 ||
      buffer_bytes > static_cast<std::uint64_t>(
                         std::numeric_limits<int>::max())) {
    return InvalidArgument("SDL capture frame size is invalid");
  }

  auto &state = RecordingSubsystemState();
  std::unique_lock<std::mutex> registry_lock(state.mutex);
  if (!AudioSubsystemInitialized())
    return FailedPrecondition(
        "SDL audio subsystem stopped while opening capture");
  const std::uint32_t recording_device_id = options.recording_device_id == 0
                                                ? state.configured_device_id
                                                : options.recording_device_id;
  const SDL_AudioDeviceID device =
      recording_device_id == 0
          ? SDL_AUDIO_DEVICE_DEFAULT_RECORDING
          : static_cast<SDL_AudioDeviceID>(recording_device_id);
  SDL_AudioSpec spec{};
  spec.format = ToSdlFormat(options.output_spec.format);
  spec.channels = options.output_spec.channels;
  spec.freq = options.output_spec.sample_rate_hz;

  std::vector<std::uint8_t> buffer(static_cast<std::size_t>(buffer_bytes));
  auto* implementation = new (std::nothrow) SdlAudioCapture(
      options.output_spec, static_cast<std::size_t>(frames), std::move(buffer),
      nullptr, options.data_callback, options.data_context,
      options.short_device_period);
  if (implementation == nullptr) {
    return Status::Error(StatusCode::kUnavailable,
                         "unable to allocate SDL audio capture");
  }
  if (!implementation->StartDelivery()) {
    registry_lock.unlock();
    delete implementation;
    return Status::Error(StatusCode::kUnavailable,
                         "unable to start the microphone delivery thread");
  }
  SDL_AudioStream* stream =
      OpenRecordingStream(device, spec, static_cast<std::size_t>(frames),
                          options.short_device_period,
                          &SdlAudioCapture::OnAudioAvailable, implementation);
  if (stream == nullptr) {
    registry_lock.unlock();
    delete implementation;
    return SdlError("SDL_OpenAudioDeviceStream(recording)");
  }

  implementation->AdoptStream(stream, recording_device_id);
  state.live_captures.push_back(implementation);
  implementation->MarkRegistered();
  capture->reset(implementation);
  return Status::Ok();
}

Status SwitchSdlRecordingDevice(std::uint32_t recording_device_id,
                                std::string *resolved_name) {
  if (resolved_name == nullptr)
    return InvalidArgument("microphone switch output is null");
  resolved_name->clear();
  std::vector<SdlRecordingDevice> devices;
  Status status = ListSdlRecordingDevices(&devices);
  if (!status.ok())
    return status;
  std::uint32_t resolved_id = 0;
  std::string name;
  status = ResolveSdlRecordingDevice(
      recording_device_id == 0 ? "default"
                               : "id:" + std::to_string(recording_device_id),
      devices, &resolved_id, &name);
  if (!status.ok())
    return status;

  auto &state = RecordingSubsystemState();
  std::lock_guard<std::mutex> registry_lock(state.mutex);
  if (!AudioSubsystemInitialized())
    return FailedPrecondition(
        "SDL audio subsystem stopped during microphone switch");
  std::vector<std::unique_lock<std::mutex>> locks;
  locks.reserve(state.live_captures.size());
  for (auto *capture : state.live_captures)
    locks.emplace_back(capture->operation_mutex());
  // Roblox's menu switches directly and again through the config it writes.
  if (state.configured_device_id == resolved_id &&
      std::all_of(state.live_captures.begin(), state.live_captures.end(),
                  [resolved_id](SdlAudioCapture *capture) {
                    return capture->device_id() == resolved_id;
                  })) {
    state.configured_device_name = name;
    *resolved_name = name;
    return Status::Ok();
  }
  // Keep the old streams alive until every replacement is ready and running.
  for (auto *capture : state.live_captures) {
    status = capture->PrepareSwitch(resolved_id);
    if (!status.ok())
      break;
  }
  if (status.ok()) {
    for (auto *capture : state.live_captures) {
      status = capture->PauseForSwitch();
      if (!status.ok())
        break;
    }
  }
  if (status.ok()) {
    for (auto *capture : state.live_captures) {
      status = capture->StartReplacement();
      if (!status.ok())
        break;
    }
  }
  if (!status.ok()) {
    for (auto *capture : state.live_captures)
      capture->CancelReplacement();
    for (auto *capture : state.live_captures) {
      const Status restored = capture->RestoreAfterSwitch();
      if (!restored.ok())
        return restored;
    }
    return status;
  }
  for (auto *capture : state.live_captures)
    capture->CommitSwitch();
  state.configured_device_id = resolved_id;
  state.configured_device_name = name;
  *resolved_name = name;
  return Status::Ok();
}

Status PrepareSdlAudioCaptureSubsystemShutdown() {
  SdlRecordingSubsystemState& state = RecordingSubsystemState();
  std::lock_guard<std::mutex> lock(state.mutex);
  if (!state.live_captures.empty()) {
    return FailedPrecondition(
        "SDL audio shutdown requires every capture to close");
  }
  state.configured_device_id = 0;
  state.configured_device_name = "default";
  return Status::Ok();
}

std::mutex& SdlAudioDeviceOpenMutex() {
  static std::mutex mutex;
  return mutex;
}

}  // namespace mocktail::audio
