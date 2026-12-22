#include "compat/host_abi_experiment.h"

#include <sys/mman.h>
#include <unistd.h>

#include <algorithm>
#include <array>

#include <gtest/gtest.h>

namespace mocktail::compat {
namespace {

void **g_test_registry_slot = nullptr;

void InitializeTestRegistry() {
  *g_test_registry_slot = g_test_registry_slot;
}

int g_thread_initializations = 0;

void InitializeTestThread() { ++g_thread_initializations; }

TEST(HostAbiExperimentTest, InstallNeverWritesIntoTheLibrary) {
  const long page = sysconf(_SC_PAGESIZE);
  void *image = mmap(nullptr, static_cast<size_t>(page), PROT_READ | PROT_WRITE,
                     MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  ASSERT_NE(image, MAP_FAILED);
  HostAbiProfile profile =
      *FindHostAbiProfile("13370089d386084707905b264a71676e09fdd532");
  profile.host_allocator_bridges_supported = true;
  profile.bridge_entry_count = 1;
  profile.bridge_entries[0] = {64, HostBridgeKind::kAllocate, "allocate"};
  EXPECT_TRUE(InstallHostAbiExperiment(reinterpret_cast<uintptr_t>(image), profile));
  const auto *bytes = static_cast<const unsigned char *>(image);
  EXPECT_TRUE(std::all_of(bytes, bytes + page, [](unsigned char b) { return b == 0; }))
      << "the library image was patched";
  munmap(image, static_cast<size_t>(page));
  EXPECT_FALSE(InstallHostAbiExperiment(0, profile));
}

TEST(HostAbiExperimentTest, InitializesThreadAtRelocatedAllocatorConstructor) {
  HostAbiProfile profile;
  profile.init_array_count = 8;
  profile.native_mimalloc_constructor_run_ranges[0] = {2, 8};
  profile.native_mimalloc_constructor_run_range_count = 1;
  profile.native_mimalloc_thread_initializer_after_constructor = 5;
  profile.data_seeds.allocator_thread_initializer =
      reinterpret_cast<uintptr_t>(&InitializeTestThread) - 1;
  g_thread_initializations = 0;
  for (std::size_t index = 0; index < 8; ++index) {
    EXPECT_EQ(CompleteNativeMimallocConstructor(1, profile, index),
              index == 5 ? NativeMimallocBootstrapStatus::kInitialized
                         : NativeMimallocBootstrapStatus::kNotRequired);
  }
  EXPECT_EQ(g_thread_initializations, 1);
}

TEST(HostAbiExperimentTest, NativePreJniRegistryUsesPayloadInitializerOnce) {
  std::array<void *, 2> slots{};
  g_test_registry_slot = &slots[1];

  HostAbiProfile profile;
  const uintptr_t base = reinterpret_cast<uintptr_t>(slots.data());
  profile.native_pre_jni_bootstrap = {
      reinterpret_cast<uintptr_t>(&InitializeTestRegistry) - base,
      sizeof(void *)};

  EXPECT_EQ(InitializeNativePreJniRegistry(base, profile),
            NativePreJniBootstrapStatus::kInitialized);
  EXPECT_EQ(slots[1], static_cast<void *>(&slots[1]));
  EXPECT_EQ(InitializeNativePreJniRegistry(base, profile),
            NativePreJniBootstrapStatus::kAlreadyInitialized);
}

} // namespace
} // namespace mocktail::compat
