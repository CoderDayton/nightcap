#include "compat/host_abi_profile.h"

#include "compat/host_abi_profile_loader.h"

#include <algorithm>

namespace mocktail::compat {
namespace {

constexpr HostAbiProfile kProfiles[] = {
    {"00ce2627eafafafe6257fdf5a544879fa2da7424",
     {{{0x1ae98ce, HostBridgeKind::kAllocate, "small-allocate"},
       {0x1aed59f, HostBridgeKind::kUsableSize, "usable-size"},
       {0x1fbae31, HostBridgeKind::kReallocate, "reallocate"},
       {0x1ae94ea, HostBridgeKind::kAllocate, "allocate"},
       {0x1b080c9, HostBridgeKind::kAlignedAllocate,
        "aligned-allocate-direct"},
       {0x1aeea13, HostBridgeKind::kFree, "free"}}},
     6,
     {0x70f3838, 0x7737b00, 0x77f6458, 0x400, 0x1ae9c87, 0x1aeda4a,
      0x808a070, 0x808a100, 0x400000},
     {0x1ae94ea, 0x1aeea13},
     0x6ff07c0,
     2355,
     {{{3, 4}, {5, 2355}}},
     2,
     {{{2, 2355}}},
     1,
     6,
     {0x1fab3fd, 0x7739e48},
     HostAllocatorStrategy::kNativeMimalloc,
     false},
    // Roblox 2.746.1266. Verified with native mimalloc
    // only; host allocator bridges are not supported for this build. Index 5
    // is an added allocator-tracking constructor, so process-load moved to 6.
    {"1f8b6cc6597d6ae49104d32f0a30c79d029f400d",
     {{{0x1a90aca, HostBridgeKind::kAllocate, "small-allocate"},
       {0x1a93ca3, HostBridgeKind::kUsableSize, "usable-size"},
       {0x1e88acc, HostBridgeKind::kReallocate, "reallocate"},
       {0x1a9082a, HostBridgeKind::kAllocate, "allocate"},
       {0x1aaa425, HostBridgeKind::kAlignedAllocate,
        "aligned-allocate-direct"},
       {0x1a9432b, HostBridgeKind::kFree, "free"}}},
     6,
     {0x6f61750, 0x7597500, 0x7655e00, 0x400, 0x1a90e83, 0x1b0cb48,
      0x7ee9a30, 0x7ee9ac0, 0x400000},
     {0x1a9082a, 0x1a9432b},
     0x6e60720,
     2500,
     {{{3, 4}, {5, 2500}}},
     2,
     {{{2, 2500}}},
     1,
     6,
     {0x1e89f68, 0x75997f8},
     HostAllocatorStrategy::kNativeMimalloc,
     false},
    // Roblox 2.742.1059. Verified with native mimalloc only; host allocator
    // bridges are not supported for this build.
    {"a67a91ef96c700c0730acd36a250c2f93cfafbc1",
     {{{0x1e154a2, HostBridgeKind::kAllocate, "small-allocate"},
       {0x1e18647, HostBridgeKind::kUsableSize, "usable-size"},
       {0x22446da, HostBridgeKind::kReallocate, "reallocate"},
       {0x1e15256, HostBridgeKind::kAllocate, "allocate"},
       {0x1e2eae7, HostBridgeKind::kAlignedAllocate,
        "aligned-allocate-direct"},
       {0x1e18c83, HostBridgeKind::kFree, "free"}}},
     6,
     {0x732dec8, 0x79a6130, 0x7a66658, 0x400, 0x1e15827, 0x1e95df7,
      0x7a75430, 0x7a754c0, 0x400000},
     {0x1e15256, 0x1e18c83},
     0x72a74f0,
     3678,
     {{{2, 3678}}},
     1,
     {{{2, 3678}}},
     1,
     5,
     {0x2245a0c, 0x79a9478},
     HostAllocatorStrategy::kNativeMimalloc,
     false},
    // Roblox 2.748.1527 arm64-v8a. Matched against 2.742.1059 arm64-v8a. Index
    // 7 is an added constructor, so process-load moved to 8.
    {"c9b85f90f6882869f1f855110f89d3bcc33d6a48",
     {{{0x1b484b0, HostBridgeKind::kAllocate, "small-allocate"},
       {0x1b4c2a8, HostBridgeKind::kUsableSize, "usable-size"},
       {0x1b66af8, HostBridgeKind::kReallocate, "reallocate"},
       {0x1b47f3c, HostBridgeKind::kAllocate, "allocate"},
       {0x615facc, HostBridgeKind::kAlignedAllocate,
        "aligned-allocate-direct"},
       {0x1b4d9cc, HostBridgeKind::kFree, "free"}}},
     6,
     {0, 0, 0x6ef8b38, 0x400, 0x1b48858, 0x1b4c6f4,
      0x778c8b0, 0x778c940, 0x400000},
     {0x1b47f3c, 0x1b4d9cc},
     0x66e6840,
     2353,
     {{{2, 2353}}},
     1,
     {{{2, 2353}}},
     1,
     8,
     {0x1eedc6c, 0x6e3c548},
     HostAllocatorStrategy::kNativeMimalloc,
     false},
    // Roblox 2.742.1059 arm64-v8a.
    {"25aa7fd31008a744c3c99f717e7d16d81d371d12",
     {{{0x1e40368, HostBridgeKind::kAllocate, "small-allocate"},
       {0x1e436b0, HostBridgeKind::kUsableSize, "usable-size"},
       {0x1e5977c, HostBridgeKind::kReallocate, "reallocate"},
       {0x1e4007c, HostBridgeKind::kAllocate, "allocate"},
       {0x648d13c, HostBridgeKind::kAlignedAllocate,
        "aligned-allocate-direct"},
       {0x1e43de4, HostBridgeKind::kFree, "free"}}},
     6,
     {0, 0, 0x71a32a8, 0x400, 0x1e406f0, 0x1eaa240,
      0x71b21b0, 0x71b2240, 0x400000},
     {0x1e4007c, 0x1e43de4},
     0x69dcab0,
     3673,
     {{{2, 3673}}},
     1,
     {{{2, 3673}}},
     1,
     7,
     {0x21aeba8, 0x70e60f0},
     HostAllocatorStrategy::kNativeMimalloc,
     false},
    // Roblox 2.736.1408 arm64-v8a. Every RVA was derived from the AArch64
    // payload of the same release as the 2.736.1408 x86-64 build, matched by
    // allocator internals, init_array call graphs, and static state layout.
    // Constructor policy mirrors x86-64 by semantic role: the pre-init
    // entries 0..3 stay skipped, index 4 is mi_process_load (thread init
    // checkpoint), index 5 is allocator wiring and index 6 is the lazy clock
    // singleton getter, both excluded under host bridges only.
    {"ed2b035768b1513561d0e6ea7f9bbec35b0e60e5",
     {{{0x1d53840, HostBridgeKind::kAllocate, "small-allocate"},
       {0x1d56c34, HostBridgeKind::kUsableSize, "usable-size"},
       {0x1d6ef80, HostBridgeKind::kReallocate, "reallocate"},
       {0x1d53568, HostBridgeKind::kAllocate, "allocate"},
       {0x61d3850, HostBridgeKind::kAlignedAllocate,
        "aligned-allocate-direct"},
       {0x1d57328, HostBridgeKind::kFree, "free"}}},
     6,
     {0, 0, 0x7296c88, 0x400, 0x1d53c54, 0x1dc76a0,
      0x71d6c90, 0x71d2c40, 0x400000},
     {0x1d53568, 0x1d57328},
     0x6733128,
     3565,
     {{{4, 5}, {7, 3565}}},
     2,
     {{{4, 3565}}},
     1,
     4,
     {0x2132c5c, 0x71d6d30},
     HostAllocatorStrategy::kNativeMimalloc},
};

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
  for (const HostAbiProfile &profile : kProfiles) {
    if (profile.elf_build_id == build_id) {
      return &profile;
    }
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
