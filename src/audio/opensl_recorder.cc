#include "mocktail/audio/opensl_recorder.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace mocktail::audio {

namespace abi = opensl_abi;

struct OpenSlRecorder::Calls {
  static OpenSlRecorder* From(abi::NightcapRecord self) {
    return self == nullptr
               ? nullptr
               : reinterpret_cast<const RecordHandle*>(self)->recorder;
  }
  static OpenSlRecorder* From(abi::AndroidSimpleBufferQueue self) {
    return self == nullptr
               ? nullptr
               : reinterpret_cast<const QueueHandle*>(self)->recorder;
  }

  static abi::Result SetRecordState(abi::NightcapRecord self,
                                    abi::Uint32 state) {
    OpenSlRecorder* recorder = From(self);
    if (recorder == nullptr || state < abi::kNightcapRecordStateStopped ||
        state > abi::kNightcapRecordStateRecording) {
      return abi::kResultParameterInvalid;
    }
    {
      std::lock_guard<std::mutex> lock(recorder->mutex_);
      recorder->record_state_ = state;
    }
    // Outside mutex_: Stop waits for a frame that may be taking it.
    const Status status = state == abi::kNightcapRecordStateRecording
                              ? recorder->capture_->Start()
                              : recorder->capture_->Stop();
    if (!status.ok() && state == abi::kNightcapRecordStateRecording) {
      std::lock_guard<std::mutex> lock(recorder->mutex_);
      recorder->record_state_ = abi::kNightcapRecordStateStopped;
    }
    std::fprintf(stderr, "[nightcap][audio] OpenSL record state %u: %s\n",
                 static_cast<unsigned>(state),
                 status.ok() ? "ok" : status.message().c_str());
    return status.ok() ? abi::kResultSuccess : abi::kResultIoError;
  }

  static abi::Result GetRecordState(abi::NightcapRecord self,
                                    abi::Uint32* state) {
    OpenSlRecorder* recorder = From(self);
    if (recorder == nullptr || state == nullptr) {
      return abi::kResultParameterInvalid;
    }
    std::lock_guard<std::mutex> lock(recorder->mutex_);
    *state = recorder->record_state_;
    return abi::kResultSuccess;
  }

  static abi::Result SetValue(abi::NightcapRecord, abi::Uint32) {
    return abi::kResultFeatureUnsupported;
  }
  static abi::Result GetValue(abi::NightcapRecord, abi::Uint32*) {
    return abi::kResultFeatureUnsupported;
  }
  static abi::Result RegisterRecordCallback(abi::NightcapRecord, void*, void*) {
    return abi::kResultFeatureUnsupported;
  }
  static abi::Result ClearMarker(abi::NightcapRecord) {
    return abi::kResultFeatureUnsupported;
  }

  static abi::Result Enqueue(abi::AndroidSimpleBufferQueue self,
                             const void* buffer, abi::Uint32 size) {
    OpenSlRecorder* recorder = From(self);
    if (recorder == nullptr || buffer == nullptr || size == 0) {
      return abi::kResultParameterInvalid;
    }
    std::lock_guard<std::mutex> lock(recorder->mutex_);
    if (recorder->buffers_.size() >= recorder->max_buffers_) {
      return abi::kResultBufferInsufficient;
    }
    // A recorder's buffers are written to despite the queue's const.
    recorder->buffers_.push_back(
        {static_cast<std::uint8_t*>(const_cast<void*>(buffer)), size, 0});
    return abi::kResultSuccess;
  }

  static abi::Result Clear(abi::AndroidSimpleBufferQueue self) {
    OpenSlRecorder* recorder = From(self);
    if (recorder == nullptr) {
      return abi::kResultParameterInvalid;
    }
    std::lock_guard<std::mutex> lock(recorder->mutex_);
    recorder->buffers_.clear();
    return abi::kResultSuccess;
  }

  static abi::Result GetState(abi::AndroidSimpleBufferQueue self,
                              abi::AndroidSimpleBufferQueueState* state) {
    OpenSlRecorder* recorder = From(self);
    if (recorder == nullptr || state == nullptr) {
      return abi::kResultParameterInvalid;
    }
    std::lock_guard<std::mutex> lock(recorder->mutex_);
    state->count = static_cast<abi::Uint32>(recorder->buffers_.size());
    state->index = recorder->buffer_index_;
    return abi::kResultSuccess;
  }

  static abi::Result RegisterCallback(
      abi::AndroidSimpleBufferQueue self,
      abi::AndroidSimpleBufferQueueCallback callback, void* context) {
    OpenSlRecorder* recorder = From(self);
    if (recorder == nullptr) {
      return abi::kResultParameterInvalid;
    }
    std::lock_guard<std::mutex> lock(recorder->mutex_);
    recorder->callback_ = callback;
    recorder->callback_context_ = context;
    return abi::kResultSuccess;
  }

  static const abi::NightcapRecordTable kRecordTable;
  static const abi::AndroidSimpleBufferQueueTable kQueueTable;
};

const abi::NightcapRecordTable OpenSlRecorder::Calls::kRecordTable = {
    &SetRecordState,         &GetRecordState, &SetValue,    &GetValue,
    &RegisterRecordCallback, &SetValue,       &GetValue,    &SetValue,
    &ClearMarker,            &GetValue,       &SetValue,    &GetValue,
};

const abi::AndroidSimpleBufferQueueTable OpenSlRecorder::Calls::kQueueTable = {
    &Enqueue, &Clear, &GetState, &RegisterCallback};

OpenSlRecorder::OpenSlRecorder(std::uint32_t max_buffers)
    : record_handle_{&Calls::kRecordTable, this},
      queue_handle_{&Calls::kQueueTable, this},
      max_buffers_(max_buffers) {}

Status OpenSlRecorder::Create(const PcmSpec& spec, std::uint32_t max_buffers,
                              std::unique_ptr<OpenSlRecorder>* recorder) {
  std::unique_ptr<OpenSlRecorder> created(new OpenSlRecorder(max_buffers));
  SdlAudioCaptureOptions options;
  options.output_spec = spec;
  // The shortest of 10, 20 or 40 ms that holds whole frames (40 for 11025 Hz).
  options.frame_duration_ms = 40;
  for (const std::uint32_t ms : {10U, 20U}) {
    if (static_cast<std::uint64_t>(spec.sample_rate_hz) * ms % 1000U == 0) {
      options.frame_duration_ms = ms;
      break;
    }
  }
  options.short_device_period = false;
  options.data_callback = &OnData;
  options.data_context = created.get();
  const Status status = CreateSdlAudioCapture(options, &created->capture_);
  if (status.ok()) {
    *recorder = std::move(created);
  }
  return status;
}

OpenSlRecorder::~OpenSlRecorder() {
  if (capture_ == nullptr) {
    return;
  }
  capture_->Shutdown();
  std::fprintf(stderr,
               "[nightcap][audio] OpenSL recorder shutdown: buffers=%llu "
               "dropped_frames=%llu\n",
               static_cast<unsigned long long>(delivered_),
               static_cast<unsigned long long>(dropped_frames_));
}

abi::NightcapRecord OpenSlRecorder::record_interface() {
  return reinterpret_cast<abi::NightcapRecord>(&record_handle_.table);
}

abi::AndroidSimpleBufferQueue OpenSlRecorder::queue_interface() {
  return reinterpret_cast<abi::AndroidSimpleBufferQueue>(&queue_handle_.table);
}

void OpenSlRecorder::OnData(void* context, std::size_t size_bytes) {
  auto* recorder = static_cast<OpenSlRecorder*>(context);
  recorder->Fill(
      static_cast<const std::uint8_t*>(recorder->capture_->buffer_data()),
      size_bytes);
}

void OpenSlRecorder::Fill(const std::uint8_t* data, std::size_t size) {
  while (size > 0) {
    abi::AndroidSimpleBufferQueueCallback callback = nullptr;
    void* callback_context = nullptr;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      if (record_state_ != abi::kNightcapRecordStateRecording) {
        return;
      }
      if (buffers_.empty()) {
        ++dropped_frames_;
        return;
      }
      Buffer& buffer = buffers_.front();
      const std::size_t count = std::min(size, buffer.size - buffer.filled);
      std::memcpy(buffer.data + buffer.filled, data, count);
      if (!audible_ && std::any_of(data, data + count,
                                   [](std::uint8_t byte) { return byte; })) {
        audible_ = true;
        std::fprintf(stderr,
                     "[nightcap][audio] OpenSL recorder heard the microphone\n");
      }
      buffer.filled += count;
      data += count;
      size -= count;
      if (buffer.filled < buffer.size) {
        continue;
      }
      const std::size_t bytes = buffer.size;
      buffers_.pop_front();
      ++buffer_index_;
      if (++delivered_ % 150 == 0) {
        std::fprintf(stderr,
                     "[nightcap][audio] OpenSL recorder delivered=%llu\n",
                     static_cast<unsigned long long>(delivered_));
      }
      if (delivered_ == 1) {
        std::fprintf(stderr,
                     "[nightcap][audio] OpenSL recorder delivered its first "
                     "buffer: bytes=%zu\n",
                     bytes);
      }
      callback = callback_;
      callback_context = callback_context_;
    }
    // Outside mutex_: the callback enqueues the next buffer.
    if (callback != nullptr) {
      callback(queue_interface(), callback_context);
    }
  }
}

}  // namespace mocktail::audio
