#ifndef MOCKTAIL_RUNTIME_STATUS_FACTORIES_H_
#define MOCKTAIL_RUNTIME_STATUS_FACTORIES_H_

#include <string>
#include <utility>

#include "mocktail/status.h"

namespace mocktail {
namespace runtime {

inline Status Invalid(std::string message) {
  return Status::Error(StatusCode::kInvalidArgument, std::move(message));
}

inline Status Unavailable(std::string message) {
  return Status::Error(StatusCode::kUnavailable, std::move(message));
}

inline Status FailedPrecondition(std::string message) {
  return Status::Error(StatusCode::kFailedPrecondition, std::move(message));
}

inline Status Unsupported(std::string message) {
  return Status::Error(StatusCode::kUnsupported, std::move(message));
}

inline Status PlatformError(std::string message) {
  return Status::Error(StatusCode::kPlatformError, std::move(message));
}

}  // namespace runtime
}  // namespace mocktail

#endif  // MOCKTAIL_RUNTIME_STATUS_FACTORIES_H_
