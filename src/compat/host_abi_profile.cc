#include "compat/host_abi_profile.h"

#include "compat/host_abi_profile_loader.h"

#include <algorithm>
#include <cstdio>
#include <string>

namespace mocktail::compat {
// config/roblox_compatibility.json, embedded at build time by
// cmake/NightcapEmbedCatalog.cmake.
extern const unsigned char kNightcapBuiltinCatalog[];
extern const std::size_t kNightcapBuiltinCatalogSize;

namespace {

const HostAbiProfileCatalog& BuiltinCatalog() {
  static const HostAbiProfileCatalog catalog = [] {
    HostAbiProfileCatalog parsed = HostAbiProfileCatalog::Parse(
        {reinterpret_cast<const char*>(kNightcapBuiltinCatalog),
         kNightcapBuiltinCatalogSize});
    for (const std::string& error : parsed.errors()) {
      std::fprintf(stderr, "[host-abi] built-in profile rejected: %s\n",
                   error.c_str());
    }
    return parsed;
  }();
  return catalog;
}

} // namespace

bool IsRetiredRobloxBuild(std::string_view build_id) noexcept {
  // x86_64 2.721.1108 through 2.736.1408.
  constexpr std::string_view kRetired[] = {
      "50e1b0abd123350e794226062fe3a1ef360c5f0d",
      "d0cb1fa0deb3d9161b4cd77530cbcd2e50de3a21",
      "1686400865ae0e408cd7bd67de7a439625c6fd13",
      "63c5109637b7d7b2bdb8ed8f858023ff5ef49326",
      "ade08266c67aee88ec9c1d00902150e1684dad3a",
  };
  return std::find(std::begin(kRetired), std::end(kRetired), build_id) !=
         std::end(kRetired);
}

const HostAbiProfile *FindHostAbiProfile(std::string_view build_id) noexcept {
  if (const HostAbiProfile* builtin = BuiltinCatalog().Find(build_id)) {
    return builtin;
  }
  return FindLoadedExternalHostAbiProfile(build_id);
}

bool HostAbiProfile::HasValidConstructorRanges() const noexcept {
  if (constructor_run_range_count == 0 ||
      constructor_run_range_count > constructor_run_ranges.size()) {
    return false;
  }
  size_t previous_end = 0;
  for (size_t index = 0; index < constructor_run_range_count; ++index) {
    const ConstructorRange &range = constructor_run_ranges[index];
    if (!range.IsValidFor(init_array_count) ||
        (index != 0 && range.begin < previous_end)) {
      return false;
    }
    previous_end = range.end_exclusive;
  }
  return true;
}

bool HostAbiProfile::AllowsConstructor(size_t index) const noexcept {
  if (!HasValidConstructorRanges()) {
    return false;
  }
  for (size_t range_index = 0; range_index < constructor_run_range_count;
       ++range_index) {
    const ConstructorRange &range = constructor_run_ranges[range_index];
    if (range.begin <= index && index < range.end_exclusive) {
      return true;
    }
  }
  return false;
}

size_t HostAbiProfile::ConstructorRangeBegin() const noexcept {
  return HasValidConstructorRanges() ? constructor_run_ranges[0].begin : 0;
}

size_t HostAbiProfile::ConstructorRangeEndExclusive() const noexcept {
  return HasValidConstructorRanges()
             ? constructor_run_ranges[constructor_run_range_count - 1]
                   .end_exclusive
             : 0;
}

bool HostAbiProfile::HasValidNativeMimallocConstructorRanges() const noexcept {
  if (native_mimalloc_constructor_run_range_count == 0 ||
      native_mimalloc_constructor_run_range_count >
          native_mimalloc_constructor_run_ranges.size()) {
    return false;
  }
  size_t previous_end = 0;
  for (size_t index = 0; index < native_mimalloc_constructor_run_range_count;
       ++index) {
    const ConstructorRange &range =
        native_mimalloc_constructor_run_ranges[index];
    if (!range.IsValidFor(init_array_count) ||
        (index != 0 && range.begin < previous_end)) {
      return false;
    }
    previous_end = range.end_exclusive;
  }
  return true;
}

bool HostAbiProfile::AllowsNativeMimallocConstructor(
    size_t index) const noexcept {
  if (!HasValidNativeMimallocConstructorRanges()) {
    return false;
  }
  for (size_t range_index = 0;
       range_index < native_mimalloc_constructor_run_range_count;
       ++range_index) {
    const ConstructorRange &range =
        native_mimalloc_constructor_run_ranges[range_index];
    if (range.begin <= index && index < range.end_exclusive) {
      return true;
    }
  }
  return false;
}

size_t HostAbiProfile::NativeMimallocConstructorRangeBegin() const noexcept {
  return HasValidNativeMimallocConstructorRanges()
             ? native_mimalloc_constructor_run_ranges[0].begin
             : 0;
}

size_t
HostAbiProfile::NativeMimallocConstructorRangeEndExclusive() const noexcept {
  return HasValidNativeMimallocConstructorRanges()
             ? native_mimalloc_constructor_run_ranges
                   [native_mimalloc_constructor_run_range_count - 1]
                       .end_exclusive
             : 0;
}

bool HostAbiProfile::ShouldInitializeNativeMimallocThreadAfterConstructor(
    size_t index) const noexcept {
  return HasValidNativeMimallocConstructorRanges() &&
         native_mimalloc_thread_initializer_after_constructor <
             init_array_count &&
         AllowsNativeMimallocConstructor(
             native_mimalloc_thread_initializer_after_constructor) &&
         index == native_mimalloc_thread_initializer_after_constructor;
}

bool HostAbiProfile::HasVerifiedConstructorPolicy(
    size_t jni_singleton_constructor) const noexcept {
  // Four verified leading constructors, plus up to two a release added among
  // them (2.746 added one). The added ones must run.
  constexpr size_t kLeadingConstructors = 4;
  constexpr size_t kLeadingConstructorWindow = kLeadingConstructors + 2;
  constexpr size_t kWiringConstructors = 2;
  if (!HasValidConstructorRanges() ||
      !HasValidNativeMimallocConstructorRanges() ||
      native_mimalloc_constructor_run_range_count != 1) {
    return false;
  }
  const size_t begin = native_mimalloc_constructor_run_ranges[0].begin;
  const size_t checkpoint =
      native_mimalloc_thread_initializer_after_constructor;
  const ConstructorRange &tail =
      constructor_run_ranges[constructor_run_range_count - 1];
  if (init_array_count < begin + kLeadingConstructors) return false;
  const size_t leading_end =
      std::min(begin + kLeadingConstructorWindow, init_array_count);
  if (native_mimalloc_constructor_run_ranges[0].end_exclusive !=
          init_array_count ||
      checkpoint < begin || checkpoint >= leading_end ||
      !AllowsConstructor(checkpoint) || jni_singleton_constructor < begin ||
      jni_singleton_constructor >= leading_end ||
      jni_singleton_constructor == checkpoint ||
      !AllowsConstructor(jni_singleton_constructor) ||
      ConstructorRangeBegin() < begin || tail.begin > leading_end ||
      tail.end_exclusive != init_array_count) {
    return false;
  }
  size_t excluded = 0;
  for (size_t index = begin; index < leading_end; ++index) {
    if (!AllowsConstructor(index)) {
      ++excluded;
    }
  }
  return excluded == kWiringConstructors;
}

bool HostAbiProfile::HasValidNativePreJniBootstrap() const noexcept {
  return native_pre_jni_bootstrap.IsValid();
}

HostAllocatorStrategy HostAbiProfile::ResolveAllocatorStrategy(
    bool host_bridges_override_present,
    bool host_bridges_override_enabled) const noexcept {
  if (!host_bridges_override_present) {
    return default_allocator_strategy;
  }
  return host_bridges_override_enabled
             ? HostAllocatorStrategy::kHostBridges
             : HostAllocatorStrategy::kNativeMimalloc;
}

} // namespace mocktail::compat
