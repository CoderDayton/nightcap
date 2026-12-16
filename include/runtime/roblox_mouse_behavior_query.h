#ifndef MOCKTAIL_RUNTIME_ROBLOX_MOUSE_BEHAVIOR_QUERY_H_
#define MOCKTAIL_RUNTIME_ROBLOX_MOUSE_BEHAVIOR_QUERY_H_

#include <cstddef>
#include <cstdint>
#include <optional>

namespace mocktail::runtime {

// nativeGetMainWindowIsMouseLockedCenter returns MouseBehavior == LockCenter,
// with MouseBehavior at *(*(getter(argument) + window) + behavior).
struct MouseBehaviorOffsets {
  std::int32_t window = 0;
  std::int32_t behavior = 0;
};

struct MouseBehaviorRead {
  using Getter = void* (*)(int);
  Getter getter = nullptr;
  int argument = 0;
  MouseBehaviorOffsets offsets;
};

std::optional<std::size_t> FindLockCenterCompare(const std::uint8_t* code,
                                                 std::size_t size);

std::optional<MouseBehaviorOffsets> LocateMouseBehaviorOffsets(
    void* function, const std::uint8_t* begin, const std::uint8_t* end);

// The offsets plus the `mov edi, imm32; call getter` that fetches the object.
// Nothing unless every part matches.
std::optional<MouseBehaviorRead> LocateMouseBehaviorRead(
    void* function, const std::uint8_t* begin, const std::uint8_t* end);

std::optional<MouseBehaviorRead> FindMouseBehaviorRead(void* function);

// 0 Default, 1 LockCenter, 2 LockCurrentPosition; read without Roblox's lock.
std::optional<int> ReadMouseBehavior(const MouseBehaviorRead& read);

}

#endif
