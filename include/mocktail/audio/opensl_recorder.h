#ifndef MOCKTAIL_AUDIO_OPENSL_RECORDER_H_
#define MOCKTAIL_AUDIO_OPENSL_RECORDER_H_

#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>

#include "mocktail/audio/opensl_abi.h"
#include "mocktail/audio/sdl_audio_capture.h"

namespace mocktail::audio {

namespace opensl_abi {

inline constexpr Uint32 kNightcapDataLocatorIoDevice = 3;
inline constexpr Uint32 kNightcapIoDeviceAudioInput = 1;
inline constexpr Uint32 kNightcapRecordStateStopped = 1;
inline constexpr Uint32 kNightcapRecordStatePaused = 2;
inline constexpr Uint32 kNightcapRecordStateRecording = 3;

struct NightcapIoDeviceLocator {
  Uint32 locator_type;
  Uint32 device_type;
  Uint32 device_id;
  void* device;
};

struct NightcapRecordTable;
using NightcapRecord = const NightcapRecordTable* const*;
struct NightcapRecordTable {
  Result (*SetRecordState)(NightcapRecord self, Uint32 state);
  Result (*GetRecordState)(NightcapRecord self, Uint32* state);
  Result (*SetDurationLimit)(NightcapRecord self, Uint32 milliseconds);
  Result (*GetPosition)(NightcapRecord self, Uint32* milliseconds);
  Result (*RegisterCallback)(NightcapRecord self, void* callback,
                             void* context);
  Result (*SetCallbackEventsMask)(NightcapRecord self, Uint32 flags);
  Result (*GetCallbackEventsMask)(NightcapRecord self, Uint32* flags);
  Result (*SetMarkerPosition)(NightcapRecord self, Uint32 milliseconds);
  Result (*ClearMarkerPosition)(NightcapRecord self);
  Result (*GetMarkerPosition)(NightcapRecord self, Uint32* milliseconds);
  Result (*SetPositionUpdatePeriod)(NightcapRecord self, Uint32 milliseconds);
  Result (*GetPositionUpdatePeriod)(NightcapRecord self, Uint32* milliseconds);
};

}  // namespace opensl_abi

// OpenSL recorder over host capture; callbacks run on its delivery thread.
class OpenSlRecorder {
 public:
  static Status Create(const PcmSpec& spec, std::uint32_t max_buffers,
                       std::unique_ptr<OpenSlRecorder>* recorder);
  ~OpenSlRecorder();

  OpenSlRecorder(const OpenSlRecorder&) = delete;
  OpenSlRecorder& operator=(const OpenSlRecorder&) = delete;

  opensl_abi::NightcapRecord record_interface();
  opensl_abi::AndroidSimpleBufferQueue queue_interface();

 private:
  struct Buffer {
    std::uint8_t* data;
    std::size_t size;
    std::size_t filled;
  };
  struct RecordHandle {
    const opensl_abi::NightcapRecordTable* table;
    OpenSlRecorder* recorder;
  };
  struct QueueHandle {
    const opensl_abi::AndroidSimpleBufferQueueTable* table;
    OpenSlRecorder* recorder;
  };
  struct Calls;

  explicit OpenSlRecorder(std::uint32_t max_buffers);
  static void OnData(void* context, std::size_t size_bytes);
  void Fill(const std::uint8_t* data, std::size_t size);

  RecordHandle record_handle_;
  QueueHandle queue_handle_;
  const std::uint32_t max_buffers_;

  std::mutex mutex_;
  std::deque<Buffer> buffers_;
  opensl_abi::AndroidSimpleBufferQueueCallback callback_ = nullptr;
  void* callback_context_ = nullptr;
  opensl_abi::Uint32 record_state_ = opensl_abi::kNightcapRecordStateStopped;
  std::uint32_t buffer_index_ = 0;
  std::uint64_t delivered_ = 0;
  std::uint64_t dropped_frames_ = 0;
  bool audible_ = false;

  // Last: destroyed first, so no frame arrives after the state above.
  std::unique_ptr<AudioCapture> capture_;
};

}  // namespace mocktail::audio

#endif  // MOCKTAIL_AUDIO_OPENSL_RECORDER_H_
