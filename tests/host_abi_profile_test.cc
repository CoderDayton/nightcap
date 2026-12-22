#include "compat/host_abi_profile.h"

#include <dlfcn.h>
#include <elf.h>
#include <fcntl.h>
#include <gelf.h>
#include <gtest/gtest.h>
#include <libelf.h>
#include <sys/stat.h>
#include <unistd.h>

#include <array>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <nlohmann/json.hpp>
#include <sstream>
#include <string>
#include <string_view>

#include "compat/elf_build_id.h"
#include "compat/host_abi_profile_loader.h"

#ifndef MOCKTAIL_HOST_ABI_FIXTURE_PATH
#error "MOCKTAIL_HOST_ABI_FIXTURE_PATH must name the host ABI ELF fixture"
#endif

namespace mocktail::compat {
namespace {

TEST(HostAbiProfileTest, RetiredBuildsHaveNoProfile) {
  for (const char* build_id : {"ade08266c67aee88ec9c1d00902150e1684dad3a",
                               "50e1b0abd123350e794226062fe3a1ef360c5f0d"}) {
    EXPECT_TRUE(IsRetiredRobloxBuild(build_id));
    EXPECT_EQ(FindHostAbiProfile(build_id), nullptr);
  }
  EXPECT_FALSE(IsRetiredRobloxBuild("a67a91ef96c700c0730acd36a250c2f93cfafbc1"));
  EXPECT_FALSE(IsRetiredRobloxBuild("ed2b035768b1513561d0e6ea7f9bbec35b0e60e5"));
}

TEST(HostAbiProfileTest, CurrentPayloadHasDerivedBringupBoundaries) {
  const HostAbiProfile* profile =
      FindHostAbiProfile("00ce2627eafafafe6257fdf5a544879fa2da7424");

  ASSERT_NE(profile, nullptr);
  ASSERT_EQ(profile->bridge_entry_count, 6U);
  EXPECT_EQ(profile->bridge_entries[0].rva, 0x1ae98ceU);
  EXPECT_EQ(profile->bridge_entries[2].kind, HostBridgeKind::kReallocate);
  EXPECT_EQ(profile->bridge_entries[4].kind, HostBridgeKind::kAlignedAllocate);
  EXPECT_EQ(profile->bridge_entries[5].rva, 0x1aeea13U);
  EXPECT_EQ(profile->data_seeds.allocator_object_slot, 0x70f3838U);
  EXPECT_EQ(profile->data_seeds.arena_table_slot_count, 0x400000U);
  EXPECT_EQ(profile->native_allocator.allocate, 0x1ae94eaU);
  EXPECT_EQ(profile->native_allocator.deallocate, 0x1aeea13U);
  EXPECT_EQ(profile->init_array_offset, 0x6ff07c0U);
  EXPECT_EQ(profile->init_array_count, 2355U);
  EXPECT_TRUE(profile->HasValidConstructorRanges());
  EXPECT_FALSE(profile->AllowsConstructor(2U));
  EXPECT_TRUE(profile->AllowsConstructor(3U));
  EXPECT_FALSE(profile->AllowsConstructor(4U));
  EXPECT_TRUE(profile->AllowsConstructor(2354U));
  EXPECT_FALSE(profile->AllowsConstructor(2355U));
  EXPECT_TRUE(profile->HasValidNativeMimallocConstructorRanges());
  EXPECT_EQ(profile->NativeMimallocConstructorRangeBegin(), 2U);
  EXPECT_EQ(profile->NativeMimallocConstructorRangeEndExclusive(), 2355U);
  EXPECT_TRUE(
      profile->ShouldInitializeNativeMimallocThreadAfterConstructor(6U));
  EXPECT_EQ(profile->native_pre_jni_bootstrap.registry_initializer,
            0x1fab3fdU);
  EXPECT_EQ(profile->native_pre_jni_bootstrap.registry_slot, 0x7739e48U);
  EXPECT_EQ(profile->default_allocator_strategy,
            HostAllocatorStrategy::kNativeMimalloc);
}

TEST(HostAbiProfileTest, Payload25104HasDerivedBringupBoundaries) {
  const HostAbiProfile* profile =
      FindHostAbiProfile("13370089d386084707905b264a71676e09fdd532");

  ASSERT_NE(profile, nullptr);
  ASSERT_EQ(profile->bridge_entry_count, 6U);
  EXPECT_EQ(profile->bridge_entries[0].rva, 0x1b9830eU);
  EXPECT_EQ(profile->bridge_entries[4].kind, HostBridgeKind::kAlignedAllocate);
  EXPECT_EQ(profile->bridge_entries[5].rva, 0x1b9d37fU);
  EXPECT_EQ(profile->init_array_offset, 0x7367940U);
  EXPECT_EQ(profile->init_array_count, 2378U);

  EXPECT_TRUE(profile->HasValidConstructorRanges());
  EXPECT_FALSE(profile->AllowsConstructor(4U));
  EXPECT_TRUE(profile->AllowsConstructor(2377U));
  EXPECT_FALSE(profile->AllowsConstructor(2378U));

  EXPECT_TRUE(profile->HasValidNativeMimallocConstructorRanges());
  EXPECT_EQ(profile->NativeMimallocConstructorRangeBegin(), 2U);
  EXPECT_EQ(profile->NativeMimallocConstructorRangeEndExclusive(), 2378U);
  EXPECT_TRUE(
      profile->ShouldInitializeNativeMimallocThreadAfterConstructor(6U));
  EXPECT_TRUE(profile->HasVerifiedConstructorPolicy(3U));

  EXPECT_TRUE(profile->HasValidNativePreJniBootstrap());
  EXPECT_EQ(profile->native_pre_jni_bootstrap.registry_initializer, 0x205156fU);
  EXPECT_EQ(profile->native_pre_jni_bootstrap.registry_slot, 0x7ac14e0U);
}

TEST(HostAbiProfileTest, Payload24086HasDerivedBringupBoundaries) {
  const HostAbiProfile* profile =
      FindHostAbiProfile("b058394e9f1c8a45e8f7a212beed941c1bf69554");

  ASSERT_NE(profile, nullptr);
  ASSERT_EQ(profile->bridge_entry_count, 6U);
  EXPECT_EQ(profile->bridge_entries[0].rva, 0x1b1534eU);
  EXPECT_EQ(profile->bridge_entries[4].kind, HostBridgeKind::kAlignedAllocate);
  EXPECT_EQ(profile->bridge_entries[5].rva, 0x1b1a3bfU);
  EXPECT_EQ(profile->init_array_offset, 0x70f2618U);
  EXPECT_EQ(profile->init_array_count, 2361U);

  // Wiring constructors 2 and 4 run only under the native replay.
  EXPECT_TRUE(profile->HasValidConstructorRanges());
  EXPECT_FALSE(profile->AllowsConstructor(2U));
  EXPECT_TRUE(profile->AllowsConstructor(3U));
  EXPECT_FALSE(profile->AllowsConstructor(4U));
  EXPECT_TRUE(profile->AllowsConstructor(5U));
  EXPECT_TRUE(profile->AllowsConstructor(2360U));
  EXPECT_FALSE(profile->AllowsConstructor(2361U));

  EXPECT_TRUE(profile->HasValidNativeMimallocConstructorRanges());
  EXPECT_EQ(profile->NativeMimallocConstructorRangeBegin(), 2U);
  EXPECT_EQ(profile->NativeMimallocConstructorRangeEndExclusive(), 2361U);
  EXPECT_FALSE(profile->AllowsNativeMimallocConstructor(1U));

  // The process-load constructor follows the allocator-tracking one at 5.
  EXPECT_TRUE(
      profile->ShouldInitializeNativeMimallocThreadAfterConstructor(6U));
  EXPECT_FALSE(
      profile->ShouldInitializeNativeMimallocThreadAfterConstructor(5U));
  EXPECT_TRUE(profile->HasVerifiedConstructorPolicy(3U));

  EXPECT_TRUE(profile->HasValidNativePreJniBootstrap());
  EXPECT_EQ(profile->native_pre_jni_bootstrap.registry_initializer, 0x1ff215fU);
  EXPECT_EQ(profile->native_pre_jni_bootstrap.registry_slot, 0x783e660U);
  EXPECT_TRUE(profile->native_allocator.IsValid());
  EXPECT_EQ(profile->native_allocator.allocate, 0x1b14f6aU);
  EXPECT_EQ(profile->native_allocator.deallocate, 0x1b1a3bfU);
  EXPECT_FALSE(profile->host_allocator_bridges_supported);
  EXPECT_EQ(profile->default_allocator_strategy,
            HostAllocatorStrategy::kNativeMimalloc);
}

// A profile of 100 constructors whose native replay starts at index 2.
HostAbiProfile ConstructorPolicyProfile(
    size_t checkpoint, std::initializer_list<ConstructorRange> host_ranges) {
  HostAbiProfile profile;
  profile.init_array_count = 100;
  for (const ConstructorRange& range : host_ranges) {
    profile.constructor_run_ranges[profile.constructor_run_range_count++] =
        range;
  }
  profile.native_mimalloc_constructor_run_ranges[0] = {2, 100};
  profile.native_mimalloc_constructor_run_range_count = 1;
  profile.native_mimalloc_thread_initializer_after_constructor = checkpoint;
  return profile;
}

TEST(HostAbiProfileTest, ConstructorPolicyAcceptsProcessLoadConstructorFirst) {
  EXPECT_TRUE(ConstructorPolicyProfile(2, {{2, 3}, {5, 100}})
                  .HasVerifiedConstructorPolicy(5));
}

TEST(HostAbiProfileTest, ConstructorPolicyAcceptsProcessLoadConstructorLast) {
  // The 2.742 order: wiring, JNI singleton, wiring, process-load constructor.
  EXPECT_TRUE(ConstructorPolicyProfile(5, {{3, 4}, {5, 100}})
                  .HasVerifiedConstructorPolicy(3));
}

TEST(HostAbiProfileTest, ConstructorPolicyAcceptsAddedLeadingConstructor) {
  // The 2.746 order: a tracking constructor at 5 moves process-load to 6.
  EXPECT_TRUE(ConstructorPolicyProfile(6, {{3, 4}, {5, 100}})
                  .HasVerifiedConstructorPolicy(3));
}

TEST(HostAbiProfileTest, ConstructorPolicyRequiresJniSingletonConstructor) {
  // Host bridges run a wiring constructor and skip the JNI singleton.
  EXPECT_FALSE(ConstructorPolicyProfile(2, {{2, 4}, {6, 100}})
                   .HasVerifiedConstructorPolicy(5));
  EXPECT_FALSE(ConstructorPolicyProfile(5, {{2, 3}, {5, 100}})
                   .HasVerifiedConstructorPolicy(3));
  // The JNI singleton constructor is the checkpoint constructor.
  EXPECT_FALSE(ConstructorPolicyProfile(2, {{2, 3}, {5, 100}})
                   .HasVerifiedConstructorPolicy(2));
  // The JNI singleton constructor is outside the leading window.
  EXPECT_FALSE(ConstructorPolicyProfile(2, {{2, 3}, {5, 100}})
                   .HasVerifiedConstructorPolicy(8));
}

TEST(HostAbiProfileTest, ConstructorPolicyRejectsOtherShapes) {
  // The checkpoint is outside the leading window.
  EXPECT_FALSE(ConstructorPolicyProfile(8, {{2, 3}, {5, 100}})
                   .HasVerifiedConstructorPolicy(5));
  // A third constructor in the leading window is excluded.
  EXPECT_FALSE(ConstructorPolicyProfile(2, {{2, 3}, {5, 7}, {8, 100}})
                   .HasVerifiedConstructorPolicy(5));
  // The checkpoint constructor does not run under host bridges.
  EXPECT_FALSE(ConstructorPolicyProfile(3, {{2, 3}, {5, 100}})
                   .HasVerifiedConstructorPolicy(5));
  // Only one wiring constructor is excluded.
  EXPECT_FALSE(ConstructorPolicyProfile(2, {{2, 4}, {5, 100}})
                   .HasVerifiedConstructorPolicy(5));
  // A constructor after the leading window is excluded.
  EXPECT_FALSE(ConstructorPolicyProfile(2, {{2, 3}, {5, 8}, {9, 100}})
                   .HasVerifiedConstructorPolicy(5));
  // Host bridges run a constructor the native replay skips.
  EXPECT_FALSE(ConstructorPolicyProfile(2, {{1, 3}, {5, 100}})
                   .HasVerifiedConstructorPolicy(5));
  // The replay stops before the end of the init-array.
  EXPECT_FALSE(ConstructorPolicyProfile(2, {{2, 3}, {5, 99}})
                   .HasVerifiedConstructorPolicy(5));

  HostAbiProfile split_native = ConstructorPolicyProfile(2, {{2, 3}, {5, 100}});
  split_native.native_mimalloc_constructor_run_ranges[0] = {2, 50};
  split_native.native_mimalloc_constructor_run_ranges[1] = {50, 100};
  split_native.native_mimalloc_constructor_run_range_count = 2;
  EXPECT_FALSE(split_native.HasVerifiedConstructorPolicy(5));

  // The init-array ends inside the four leading constructors.
  HostAbiProfile too_short = ConstructorPolicyProfile(2, {{2, 3}});
  too_short.init_array_count = 5;
  too_short.native_mimalloc_constructor_run_ranges[0] = {2, 5};
  EXPECT_FALSE(too_short.HasVerifiedConstructorPolicy(4));

  HostAbiProfile shortest = ConstructorPolicyProfile(2, {{2, 3}, {5, 6}});
  shortest.init_array_count = 6;
  shortest.native_mimalloc_constructor_run_ranges[0] = {2, 6};
  EXPECT_TRUE(shortest.HasVerifiedConstructorPolicy(5));
}

TEST(HostAbiProfileTest, Arm64Roblox2748InitializesThreadAfterAddedConstructor) {
  const auto* profile =
      FindHostAbiProfile("c9b85f90f6882869f1f855110f89d3bcc33d6a48");
  ASSERT_NE(profile, nullptr);
  EXPECT_EQ(profile->init_array_offset, 0x66e6840u);
  EXPECT_EQ(profile->init_array_count, 2353u);
  EXPECT_EQ(profile->default_allocator_strategy,
            HostAllocatorStrategy::kNativeMimalloc);
  EXPECT_FALSE(profile->host_allocator_bridges_supported);
  ASSERT_TRUE(profile->HasValidNativeMimallocConstructorRanges());
  EXPECT_FALSE(profile->AllowsNativeMimallocConstructor(1));
  // Index 7 is a constructor 2.748 added; process-load moved to 8.
  for (std::size_t index = 2; index < profile->init_array_count; ++index) {
    EXPECT_TRUE(profile->AllowsNativeMimallocConstructor(index)) << index;
    EXPECT_EQ(
        profile->ShouldInitializeNativeMimallocThreadAfterConstructor(index),
        index == 8) << index;
  }
  EXPECT_TRUE(profile->native_allocator.IsValid());
  EXPECT_TRUE(profile->HasValidNativePreJniBootstrap());
  EXPECT_NE(profile->data_seeds.allocator_thread_initializer, 0u);
}

TEST(HostAbiProfileTest, UnknownBuildHasNoNativeOffsets) {
  EXPECT_EQ(FindHostAbiProfile("aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"),
            nullptr);
}

class ExternalHostAbiProfileLoaderTest : public ::testing::Test {
 protected:
  // Leading constructor anchors keyed by init-array index.
  static nlohmann::json DefaultConstructorAnchors() {
    return {{"2", Hex(SymbolRva("MocktailFixtureConstructorTwo"))},
            {"3", Hex(SymbolRva("MocktailFixtureConstructorThree"))},
            {"4", Hex(SymbolRva("MocktailFixtureConstructorFour"))},
            {"5", Hex(SymbolRva("MocktailFixtureConstructorFive"))}};
  }
  // A derived suite swaps these before calling SetUpTestSuite.
  // Runs past this count are recorded as not passed, as the updater does.
  inline static std::size_t passed_runs_ = 2;
  inline static nlohmann::json (*constructor_anchors_)() =
      DefaultConstructorAnchors;
  inline static const char* fixture_path_ = MOCKTAIL_HOST_ABI_FIXTURE_PATH;

  static std::string Hex(uintptr_t value) {
    std::ostringstream output;
    output << "0x" << std::hex << value;
    return output.str();
  }

  static uintptr_t SymbolRva(const char* name) {
    void* symbol = dlsym(fixture_handle_, name);
    EXPECT_NE(symbol, nullptr) << dlerror();
    Dl_info info{};
    EXPECT_NE(dladdr(symbol, &info), 0);
    return reinterpret_cast<uintptr_t>(symbol) -
           reinterpret_cast<uintptr_t>(info.dli_fbase);
  }

  static std::pair<uintptr_t, std::size_t> ReadInitArray(
      const std::string& path) {
    const int descriptor = open(path.c_str(), O_RDONLY | O_CLOEXEC);
    EXPECT_GE(descriptor, 0);
    Elf* elf = elf_begin(descriptor, ELF_C_READ, nullptr);
    EXPECT_NE(elf, nullptr);
    std::size_t section_count = 0;
    EXPECT_EQ(elf_getshdrnum(elf, &section_count), 0);
    std::pair<uintptr_t, std::size_t> result{};
    for (std::size_t index = 0; index < section_count; ++index) {
      Elf_Scn* section = elf_getscn(elf, index);
      GElf_Shdr header{};
      EXPECT_NE(gelf_getshdr(section, &header), nullptr);
      if (header.sh_type == SHT_INIT_ARRAY) {
        result = {
            static_cast<uintptr_t>(header.sh_addr),
            static_cast<std::size_t>(header.sh_size / sizeof(std::uint64_t))};
        break;
      }
    }
    elf_end(elf);
    close(descriptor);
    return result;
  }

  static void WriteJson(const std::filesystem::path& path,
                        const nlohmann::json& json, mode_t mode = 0600) {
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    ASSERT_TRUE(output);
    output << json.dump(2) << '\n';
    output.close();
    ASSERT_TRUE(output);
    ASSERT_EQ(chmod(path.c_str(), mode), 0);
  }

  static nlohmann::json ReadJson(const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary);
    EXPECT_TRUE(input);
    return nlohmann::json::parse(input, nullptr, false);
  }

  static std::string HashText(std::string_view value) {
    const std::filesystem::path path = temporary_root_ / "hash-input";
    {
      std::ofstream output(path, std::ios::binary | std::ios::trunc);
      EXPECT_TRUE(output);
      output << value;
    }
    const FileSha256Result hash = ComputeFileSha256(path.string());
    EXPECT_TRUE(hash) << hash.error;
    return hash.sha256;
  }

  static void CopyApprovalSet(const std::filesystem::path& directory,
                              std::filesystem::path* copied_receipt) {
    std::error_code code;
    ASSERT_TRUE(std::filesystem::create_directories(directory, code));
    ASSERT_FALSE(code) << code.message();
    const std::string prefix = payload_id_ + "-" + approval_generation_;
    for (const std::string& suffix :
         {std::string(".json"), std::string(".canary-1.json"),
          std::string(".canary-2.json")}) {
      const std::filesystem::path source =
          receipt_path_.parent_path() / (prefix + suffix);
      const std::filesystem::path destination = directory / (prefix + suffix);
      ASSERT_TRUE(std::filesystem::copy_file(
          source, destination,
          std::filesystem::copy_options::overwrite_existing, code));
      ASSERT_FALSE(code) << code.message();
      ASSERT_EQ(chmod(destination.c_str(), 0444), 0);
    }
    *copied_receipt = directory / (prefix + ".json");
  }

  static void CopyApprovalSetWithRuntimeSha256(
      const std::filesystem::path& directory, std::string_view runtime_sha256,
      std::filesystem::path* copied_receipt) {
    std::error_code code;
    ASSERT_TRUE(std::filesystem::create_directories(directory, code));
    ASSERT_FALSE(code) << code.message();

    std::array<std::filesystem::path, 2> staged_canaries;
    std::array<std::string, 2> canary_hashes;
    const std::string original_prefix =
        payload_id_ + "-" + approval_generation_;
    for (std::size_t index = 0; index < staged_canaries.size(); ++index) {
      const std::filesystem::path source =
          receipt_path_.parent_path() /
          (original_prefix + ".canary-" + std::to_string(index + 1) + ".json");
      nlohmann::json attestation = ReadJson(source);
      ASSERT_FALSE(attestation.is_discarded());
      attestation["runtime_sha256"] = runtime_sha256;
      staged_canaries[index] =
          directory / ("staged-canary-" + std::to_string(index + 1));
      WriteJson(staged_canaries[index], attestation, 0444);
      const FileSha256Result hash =
          ComputeFileSha256(staged_canaries[index].string());
      ASSERT_TRUE(hash) << hash.error;
      canary_hashes[index] = hash.sha256;
    }

    std::string generation_evidence;
    generation_evidence.append("runtime_build_id=")
        .append(runtime_build_id_)
        .append("\n");
    generation_evidence.append("payload=")
        .append(payload_fingerprint_)
        .append("\n");
    generation_evidence.append("profile=").append(profile_sha256_).append("\n");
    generation_evidence.append("compatibility=")
        .append(manifest_sha256_)
        .append("\n");
    generation_evidence.append("canary_1=")
        .append(canary_hashes[0])
        .append("\n");
    generation_evidence.append("canary_2=")
        .append(canary_hashes[1])
        .append("\n");
    const std::string generation = HashText(generation_evidence).substr(0, 40);
    const std::string prefix = payload_id_ + "-" + generation;
    for (std::size_t index = 0; index < staged_canaries.size(); ++index) {
      const std::filesystem::path destination =
          directory /
          (prefix + ".canary-" + std::to_string(index + 1) + ".json");
      std::filesystem::rename(staged_canaries[index], destination, code);
      ASSERT_FALSE(code) << code.message();
    }

    nlohmann::json receipt = ReadJson(receipt_path_);
    ASSERT_FALSE(receipt.is_discarded());
    receipt["generation"] = generation;
    receipt["canary_runtime_sha256"] = runtime_sha256;
    receipt["runtime_sha256"] = runtime_sha256;
    receipt["canary_attestation_sha256"] = canary_hashes;
    *copied_receipt = directory / (prefix + ".json");
    WriteJson(*copied_receipt, receipt, 0444);
  }

  static void SetUpTestSuite() {
    // Suites share one payload Build ID, and the loader keeps one profile per
    // Build ID for the life of the process.
    ResetLoadedExternalHostAbiProfilesForTesting();
    ASSERT_NE(elf_version(EV_CURRENT), EV_NONE);
    std::array<char, 64> temporary_template{};
    std::string encoded_template = "/tmp/mocktail-host-abi-loader-XXXXXX";
    std::copy(encoded_template.begin(), encoded_template.end(),
              temporary_template.begin());
    char* directory = mkdtemp(temporary_template.data());
    ASSERT_NE(directory, nullptr);
    temporary_root_ = directory;

    std::error_code code;
    const std::filesystem::path fixture_source =
        std::filesystem::canonical(fixture_path_, code);
    ASSERT_FALSE(code) << code.message();
    const BuildIdResult build_id = ReadElfBuildId(fixture_source.string());
    ASSERT_TRUE(build_id) << build_id.error;
    build_id_ = build_id.build_id;
    payload_id_ = "9999-" + build_id_;
    const std::filesystem::path payload_directory =
        temporary_root_ / "payloads" / payload_id_;
    ASSERT_TRUE(std::filesystem::create_directories(payload_directory, code));
    ASSERT_FALSE(code) << code.message();
    const std::filesystem::path copied_payload =
        payload_directory / "libroblox.so";
    ASSERT_TRUE(std::filesystem::copy_file(
        fixture_source, copied_payload,
        std::filesystem::copy_options::overwrite_existing, code));
    ASSERT_FALSE(code) << code.message();
    payload_path_ = std::filesystem::canonical(copied_payload, code);
    ASSERT_FALSE(code) << code.message();
    fixture_handle_ = dlopen(payload_path_.c_str(), RTLD_NOW | RTLD_LOCAL);
    ASSERT_NE(fixture_handle_, nullptr) << dlerror();

    const FileSha256Result payload_hash =
        ComputeFileSha256(payload_path_.string());
    ASSERT_TRUE(payload_hash) << payload_hash.error;
    payload_sha256_ = payload_hash.sha256;

    const auto [init_array_offset, init_array_count] =
        ReadInitArray(payload_path_.string());
    ASSERT_NE(init_array_offset, 0U);
    ASSERT_GT(init_array_count, 0U);

    const nlohmann::json profile = {
        {"elf_build_id", build_id_},
        {"bridge_entries",
         {{{"rva", Hex(SymbolRva("MocktailFixtureSmallAllocate"))},
           {"kind", "allocate"},
           {"label", "small-allocate"}},
          {{"rva", Hex(SymbolRva("MocktailFixtureUsableSize"))},
           {"kind", "usable_size"},
           {"label", "usable-size"}},
          {{"rva", Hex(SymbolRva("MocktailFixtureReallocate"))},
           {"kind", "reallocate"},
           {"label", "reallocate"}},
          {{"rva", Hex(SymbolRva("MocktailFixtureAllocate"))},
           {"kind", "allocate"},
           {"label", "allocate"}},
          {{"rva", Hex(SymbolRva("MocktailFixtureAlignedAllocate"))},
           {"kind", "aligned_allocate"},
           {"label", "aligned-allocate-direct"}},
          {{"rva", Hex(SymbolRva("MocktailFixtureFree"))},
           {"kind", "free"},
           {"label", "free"}}}},
        {"data_seeds",
         {{"allocator_object_slot",
           Hex(SymbolRva("mocktail_fixture_allocator_slot"))},
          {"empty_string_slot",
           Hex(SymbolRva("mocktail_fixture_empty_string_slot"))},
          {"jni_singleton_slot", Hex(SymbolRva("mocktail_fixture_jni_slot"))},
          {"jni_singleton_bytes", 0x400},
          {"arena_initializer",
           Hex(SymbolRva("MocktailFixtureArenaInitialize"))},
          {"allocator_thread_initializer",
           Hex(SymbolRva("MocktailFixtureThreadInitialize"))},
          {"arena_guard_slot",
           Hex(SymbolRva("mocktail_fixture_arena_guard_slot"))},
          {"arena_table_slot",
           Hex(SymbolRva("mocktail_fixture_arena_table_slot"))},
          {"arena_table_slot_count", 0x400000}}},
        {"native_allocator",
         {{"allocate", Hex(SymbolRva("MocktailFixtureAllocate"))},
          {"deallocate", Hex(SymbolRva("MocktailFixtureFree"))}}},
        {"init_array_offset", Hex(init_array_offset)},
        {"init_array_count", init_array_count},
        {"constructor_run_ranges",
         {{{"begin", 2}, {"end_exclusive", 3}},
          {{"begin", 5}, {"end_exclusive", init_array_count}}}},
        {"native_mimalloc_constructor_run_ranges",
         {{{"begin", 2}, {"end_exclusive", init_array_count}}}},
        {"native_mimalloc_thread_initializer_after_constructor", 2},
        {"native_pre_jni_bootstrap",
         {{"registry_initializer",
           Hex(SymbolRva("MocktailFixtureRegistryInitialize"))},
          {"registry_slot", Hex(SymbolRva("mocktail_fixture_registry_slot"))}}},
        {"default_allocator_strategy", "native_mimalloc"},
    };
    const nlohmann::json sidecar = {
        {"schema_version", 1},
        {"elf_build_id", build_id_},
        {"payload_sha256", payload_sha256_},
        {"payload_id", payload_id_},
        {"payload_path", "payloads/" + payload_id_},
        {"reference",
         {{"elf_build_id", "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"},
          {"payload_sha256", std::string(64, 'b')}}},
        {"profile", profile},
        {"derivation_anchors",
         {{"signature_version", 1},
          {"allocator_object_initializer_rva",
           Hex(SymbolRva("MocktailFixtureArenaInitialize"))},
          {"empty_string_initializer_rva",
           Hex(SymbolRva("MocktailFixtureThreadInitialize"))},
          {"jni_singleton_initializer_rva",
           Hex(SymbolRva("MocktailFixtureConstructorFive"))},
          {"constructor_rvas", constructor_anchors_()}}},
    };
    ASSERT_TRUE(std::filesystem::create_directories(
        temporary_root_ / "host_abi_profiles", code));
    ASSERT_FALSE(code) << code.message();
    ASSERT_TRUE(std::filesystem::create_directories(
        temporary_root_ / "compatibility_profiles", code));
    ASSERT_FALSE(code) << code.message();
    ASSERT_TRUE(std::filesystem::create_directories(
        temporary_root_ / "approvals", code));
    ASSERT_FALSE(code) << code.message();

    const std::filesystem::path staged_profile =
        temporary_root_ / "host_abi_profiles/staged.json";
    WriteJson(staged_profile, sidecar, 0444);
    const FileSha256Result profile_hash =
        ComputeFileSha256(staged_profile.string());
    ASSERT_TRUE(profile_hash) << profile_hash.error;
    profile_sha256_ = profile_hash.sha256;

    const std::filesystem::path staged_manifest =
        temporary_root_ / "compatibility_profiles/staged.json";
    WriteJson(staged_manifest, {{"schema_version", 1}, {"profiles", {}}}, 0444);
    const FileSha256Result manifest_hash =
        ComputeFileSha256(staged_manifest.string());
    const FileSha256Result runtime_hash = ComputeFileSha256("/proc/self/exe");
    const BuildIdResult runtime_build_id = ReadElfBuildId("/proc/self/exe");
    ASSERT_TRUE(manifest_hash) << manifest_hash.error;
    ASSERT_TRUE(runtime_hash) << runtime_hash.error;
    ASSERT_TRUE(runtime_build_id) << runtime_build_id.error;
    manifest_sha256_ = manifest_hash.sha256;
    runtime_sha256_ = runtime_hash.sha256;
    runtime_build_id_ = runtime_build_id.build_id;
    payload_fingerprint_ = std::string(64, 'a');

    std::array<std::filesystem::path, 2> staged_canaries = {
        temporary_root_ / "approvals/staged-canary-1.json",
        temporary_root_ / "approvals/staged-canary-2.json",
    };
    std::array<std::string, 2> canary_hashes;
    for (std::size_t index = 0; index < staged_canaries.size(); ++index) {
      const std::size_t run = index + 1;
      const nlohmann::json attestation = {
          {"schema_version", 1},
          {"status", index < passed_runs_ ? "passed" : "not-passed"},
          {"canary_tier", "C"},
          {"run", run},
          {"run_id", payload_id_ + "-" + std::to_string(run) + "-100-200"},
          {"payload_id", payload_id_},
          {"payload_fingerprint", payload_fingerprint_},
          {"profile_sha256", profile_sha256_},
          {"compatibility_manifest_sha256", manifest_sha256_},
          {"runtime_sha256", runtime_sha256_},
          {"runtime_build_id", runtime_build_id_},
          {"readiness_log_sha256", index < passed_runs_
                                        ? std::string(64, 'c' + index)
                                        : std::string()},
      };
      WriteJson(staged_canaries[index], attestation, 0444);
      const FileSha256Result canary_hash =
          ComputeFileSha256(staged_canaries[index].string());
      ASSERT_TRUE(canary_hash) << canary_hash.error;
      canary_hashes[index] = canary_hash.sha256;
    }

    std::string generation_evidence;
    generation_evidence.append("runtime_build_id=")
        .append(runtime_build_id_)
        .append("\n");
    generation_evidence.append("payload=")
        .append(payload_fingerprint_)
        .append("\n");
    generation_evidence.append("profile=").append(profile_sha256_).append("\n");
    generation_evidence.append("compatibility=")
        .append(manifest_sha256_)
        .append("\n");
    generation_evidence.append("canary_1=")
        .append(canary_hashes[0])
        .append("\n");
    generation_evidence.append("canary_2=")
        .append(canary_hashes[1])
        .append("\n");
    approval_generation_ = HashText(generation_evidence).substr(0, 40);
    const std::string approval_filename =
        payload_id_ + "-" + approval_generation_ + ".json";
    profile_path_ = temporary_root_ / "host_abi_profiles" / approval_filename;
    manifest_path_ =
        temporary_root_ / "compatibility_profiles" / approval_filename;
    std::filesystem::rename(staged_profile, profile_path_, code);
    ASSERT_FALSE(code) << code.message();
    std::filesystem::rename(staged_manifest, manifest_path_, code);
    ASSERT_FALSE(code) << code.message();
    for (std::size_t index = 0; index < staged_canaries.size(); ++index) {
      const std::filesystem::path destination =
          temporary_root_ / "approvals" /
          (payload_id_ + "-" + approval_generation_ + ".canary-" +
           std::to_string(index + 1) + ".json");
      std::filesystem::rename(staged_canaries[index], destination, code);
      ASSERT_FALSE(code) << code.message();
    }

    const nlohmann::json receipt = {
        {"schema_version", 1},
        {"status", "approved"},
        {"payload_id", payload_id_},
        {"generation", approval_generation_},
        {"elf_build_id", build_id_},
        {"payload_path", payload_path_.string()},
        {"payload_sha256", payload_sha256_},
        {"payload_fingerprint", payload_fingerprint_},
        {"profile_sha256", profile_sha256_},
        {"compatibility_manifest_sha256", manifest_sha256_},
        {"canary_runtime_sha256", runtime_sha256_},
        {"runtime_sha256", runtime_sha256_},
        {"runtime_build_id", runtime_build_id_},
        {"canary_tier", "C"},
        {"successful_runs", passed_runs_},
        {"canary_attestation_sha256", canary_hashes},
    };
    receipt_path_ = temporary_root_ / "approvals" / approval_filename;
    WriteJson(receipt_path_, receipt, 0444);

    const std::filesystem::path invalid_directory =
        temporary_root_ / "invalid-runtime";
    CopyApprovalSet(invalid_directory, &invalid_receipt_path_);
    nlohmann::json invalid_receipt = receipt;
    invalid_receipt["runtime_build_id"] =
        "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";
    ASSERT_EQ(chmod(invalid_receipt_path_.c_str(), 0600), 0);
    WriteJson(invalid_receipt_path_, invalid_receipt, 0444);
  }

  static void TearDownTestSuite() {
    if (fixture_handle_ != nullptr) {
      dlclose(fixture_handle_);
    }
    std::error_code code;
    std::filesystem::remove_all(temporary_root_, code);
  }

  static ExternalHostAbiProfileRequest BaseRequest() {
    ExternalHostAbiProfileRequest request;
    request.profile_file = profile_path_.string();
    request.payload_path = payload_path_.string();
    request.compatibility_manifest_path = manifest_path_.string();
    request.expected_build_id = build_id_;
    return request;
  }

  inline static void* fixture_handle_ = nullptr;
  inline static std::filesystem::path temporary_root_;
  inline static std::filesystem::path payload_path_;
  inline static std::filesystem::path profile_path_;
  inline static std::filesystem::path manifest_path_;
  inline static std::filesystem::path receipt_path_;
  inline static std::filesystem::path invalid_receipt_path_;
  inline static std::string payload_id_;
  inline static std::string approval_generation_;
  inline static std::string build_id_;
  inline static std::string payload_sha256_;
  inline static std::string payload_fingerprint_;
  inline static std::string profile_sha256_;
  inline static std::string manifest_sha256_;
  inline static std::string runtime_sha256_;
  inline static std::string runtime_build_id_;
};

TEST_F(ExternalHostAbiProfileLoaderTest, ComputesStandardSha256Vector) {
  const std::filesystem::path vector_path = temporary_root_ / "sha-vector";
  {
    std::ofstream output(vector_path, std::ios::binary | std::ios::trunc);
    ASSERT_TRUE(output);
    output << "abc";
  }
  const FileSha256Result result = ComputeFileSha256(vector_path.string());

  ASSERT_TRUE(result) << result.error;
  EXPECT_EQ(result.sha256,
            "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
}

TEST_F(ExternalHostAbiProfileLoaderTest,
       RejectsCandidateWithoutResearchCommandLineMarker) {
  ExternalHostAbiProfileRequest request = BaseRequest();
  request.candidate_canary = true;
  request.candidate_process_authorization = true;
  request.explicit_unverified_authorization = false;

  const ExternalHostAbiProfileResult result =
      LoadExternalHostAbiProfile(request);

  EXPECT_FALSE(result);
  EXPECT_NE(result.error.find("canary authorization"), std::string::npos);
}

TEST_F(ExternalHostAbiProfileLoaderTest,
       RejectsCandidateWithoutDedicatedProcessMarker) {
  ExternalHostAbiProfileRequest request = BaseRequest();
  request.candidate_canary = true;
  request.explicit_unverified_authorization = true;

  const ExternalHostAbiProfileResult result =
      LoadExternalHostAbiProfile(request);

  EXPECT_FALSE(result);
  EXPECT_NE(result.error.find("canary authorization"), std::string::npos);
}

TEST_F(ExternalHostAbiProfileLoaderTest,
       RejectsCandidateCanaryWhenProfileHashingFails) {
  ExternalHostAbiProfileRequest request = BaseRequest();
  request.candidate_canary = true;
  request.candidate_process_authorization = true;
  request.explicit_unverified_authorization = true;

  struct ScopedFault {
    ScopedFault() { SetHostAbiProfileHashingFaultForTesting(true); }
    ~ScopedFault() { SetHostAbiProfileHashingFaultForTesting(false); }
  } fault;

  const ExternalHostAbiProfileResult result =
      LoadExternalHostAbiProfile(request);

  EXPECT_FALSE(result);
  EXPECT_NE(
      result.error.find("cannot compute external host ABI profile SHA-256"),
      std::string::npos);
  EXPECT_EQ(FindHostAbiProfile(build_id_), nullptr);
}

TEST_F(ExternalHostAbiProfileLoaderTest,
       LoadsExactCandidateIntoLookupRegistry) {
  ExternalHostAbiProfileRequest request = BaseRequest();
  request.candidate_canary = true;
  request.candidate_process_authorization = true;
  request.explicit_unverified_authorization = true;

  const ExternalHostAbiProfileResult result =
      LoadExternalHostAbiProfile(request);

  ASSERT_TRUE(result) << result.error;
  ASSERT_NE(result.profile, nullptr);
  EXPECT_EQ(result.profile, FindHostAbiProfile(build_id_));
  EXPECT_EQ(result.payload_sha256, payload_sha256_);
  EXPECT_EQ(result.profile_sha256, profile_sha256_);
}

TEST_F(ExternalHostAbiProfileLoaderTest, AcceptsExactRepeatedTierCReceipt) {
  ExternalHostAbiProfileRequest request = BaseRequest();
  request.approval_receipt_path = receipt_path_.string();

  const ExternalHostAbiProfileResult result =
      LoadExternalHostAbiProfile(request);

  ASSERT_TRUE(result) << result.error;
  EXPECT_EQ(result.profile, FindHostAbiProfile(build_id_));
}

// A build whose second test run did not pass is installed and must load.
class ExternalHostAbiProfilePartlyPassedTest
    : public ExternalHostAbiProfileLoaderTest {
 protected:
  static void SetUpTestSuite() {
    passed_runs_ = 1;
    ExternalHostAbiProfileLoaderTest::SetUpTestSuite();
  }
  static void TearDownTestSuite() {
    ExternalHostAbiProfileLoaderTest::TearDownTestSuite();
    passed_runs_ = 2;
  }
};

TEST_F(ExternalHostAbiProfilePartlyPassedTest, LoadsAndBindsTheRunCount) {
  ExternalHostAbiProfileRequest request = BaseRequest();
  request.approval_receipt_path = receipt_path_.string();
  const ExternalHostAbiProfileResult result =
      LoadExternalHostAbiProfile(request);
  ASSERT_TRUE(result) << result.error;

  std::filesystem::path receipt;
  CopyApprovalSet(temporary_root_ / "claims-two", &receipt);
  nlohmann::json claimed = ReadJson(receipt);
  claimed["successful_runs"] = 2;
  ASSERT_EQ(chmod(receipt.c_str(), 0600), 0);
  WriteJson(receipt, claimed, 0444);
  request.approval_receipt_path = receipt.string();
  EXPECT_FALSE(LoadExternalHostAbiProfile(request));
}

// The 2.746 layout: an added constructor at 5 moves an anchor to 6.
class ExternalHostAbiProfileAddedConstructorTest
    : public ExternalHostAbiProfileLoaderTest {
 protected:
  static nlohmann::json Anchors() {
    nlohmann::json anchors = DefaultConstructorAnchors();
    anchors["6"] = anchors["5"];
    anchors.erase("5");
    return anchors;
  }
  static void SetUpTestSuite() {
    constructor_anchors_ = Anchors;
    ExternalHostAbiProfileLoaderTest::SetUpTestSuite();
  }
  static void TearDownTestSuite() {
    ExternalHostAbiProfileLoaderTest::TearDownTestSuite();
    constructor_anchors_ = DefaultConstructorAnchors;
  }
};

TEST_F(ExternalHostAbiProfileAddedConstructorTest, AcceptsAnchorAfterAddedConstructor) {
  ExternalHostAbiProfileRequest request = BaseRequest();
  request.approval_receipt_path = receipt_path_.string();

  const ExternalHostAbiProfileResult result =
      LoadExternalHostAbiProfile(request);

  ASSERT_TRUE(result) << result.error;
}

class ExternalHostAbiProfileExtraAnchorTest
    : public ExternalHostAbiProfileLoaderTest {
 protected:
  static nlohmann::json Anchors() {
    nlohmann::json anchors = DefaultConstructorAnchors();
    anchors["6"] = anchors["5"];
    return anchors;
  }
  static void SetUpTestSuite() {
    constructor_anchors_ = Anchors;
    ExternalHostAbiProfileLoaderTest::SetUpTestSuite();
  }
  static void TearDownTestSuite() {
    ExternalHostAbiProfileLoaderTest::TearDownTestSuite();
    constructor_anchors_ = DefaultConstructorAnchors;
  }
};

class ExternalHostAbiProfileRetiredBuildTest
    : public ExternalHostAbiProfileLoaderTest {
 protected:
  static void SetUpTestSuite() {
    fixture_path_ = MOCKTAIL_HOST_ABI_RETIRED_FIXTURE_PATH;
    ExternalHostAbiProfileLoaderTest::SetUpTestSuite();
  }
  static void TearDownTestSuite() {
    ExternalHostAbiProfileLoaderTest::TearDownTestSuite();
    fixture_path_ = MOCKTAIL_HOST_ABI_FIXTURE_PATH;
  }
};

TEST_F(ExternalHostAbiProfileRetiredBuildTest, RejectsApprovedProfile) {
  ASSERT_EQ(build_id_, "ade08266c67aee88ec9c1d00902150e1684dad3a");
  ExternalHostAbiProfileRequest request = BaseRequest();
  request.approval_receipt_path = receipt_path_.string();

  const ExternalHostAbiProfileResult result =
      LoadExternalHostAbiProfile(request);

  EXPECT_FALSE(result);
  EXPECT_NE(result.error.find("no longer lets"), std::string::npos)
      << result.error;
  EXPECT_EQ(FindHostAbiProfile(build_id_), nullptr);
}

TEST_F(ExternalHostAbiProfileExtraAnchorTest, RejectsFiveConstructorAnchors) {
  ExternalHostAbiProfileRequest request = BaseRequest();
  request.approval_receipt_path = receipt_path_.string();

  const ExternalHostAbiProfileResult result =
      LoadExternalHostAbiProfile(request);

  ASSERT_FALSE(result);
  EXPECT_NE(result.error.find("constructor anchor"), std::string::npos)
      << result.error;
}

TEST_F(ExternalHostAbiProfileLoaderTest, RecordsPayloadDigestForNextLaunch) {
  ExternalHostAbiProfileRequest request = BaseRequest();
  request.approval_receipt_path = receipt_path_.string();
  const std::filesystem::path records = temporary_root_ / "digest-records";
  request.digest_record_directory = records.string();

  const ExternalHostAbiProfileResult result =
      LoadExternalHostAbiProfile(request);

  ASSERT_TRUE(result) << result.error;
  std::size_t record_count = 0;
  for (const auto& entry : std::filesystem::directory_iterator(records)) {
    std::ifstream input(entry.path());
    const std::string contents((std::istreambuf_iterator<char>(input)),
                               std::istreambuf_iterator<char>());
    EXPECT_NE(contents.find(payload_sha256_), std::string::npos);
    ++record_count;
  }
  EXPECT_EQ(record_count, 1U);
}

TEST_F(ExternalHostAbiProfileLoaderTest,
       RejectsReceiptWithMismatchedCanaryRuntimeEvidence) {
  ExternalHostAbiProfileRequest request = BaseRequest();
  request.approval_receipt_path = invalid_receipt_path_.string();

  const ExternalHostAbiProfileResult result =
      LoadExternalHostAbiProfile(request);

  EXPECT_FALSE(result);
  EXPECT_NE(result.error.find("canary attestation"), std::string::npos);
}

TEST_F(ExternalHostAbiProfileLoaderTest,
       AcceptsInternallyConsistentReceiptFromPreviousRuntime) {
  std::filesystem::path receipt;
  CopyApprovalSetWithRuntimeSha256(temporary_root_ / "wrong-runtime-sha",
                                   std::string(64, 'f'), &receipt);
  ExternalHostAbiProfileRequest request = BaseRequest();
  request.approval_receipt_path = receipt.string();

  const ExternalHostAbiProfileResult result =
      LoadExternalHostAbiProfile(request);

  ASSERT_TRUE(result) << result.error;
  EXPECT_EQ(result.profile, FindHostAbiProfile(build_id_));
}

TEST_F(ExternalHostAbiProfileLoaderTest, RejectsMissingCanaryAttestation) {
  std::filesystem::path receipt;
  CopyApprovalSet(temporary_root_ / "missing-canary", &receipt);
  const std::filesystem::path second_canary =
      receipt.parent_path() /
      (payload_id_ + "-" + approval_generation_ + ".canary-2.json");
  ASSERT_TRUE(std::filesystem::remove(second_canary));
  ExternalHostAbiProfileRequest request = BaseRequest();
  request.approval_receipt_path = receipt.string();

  const ExternalHostAbiProfileResult result =
      LoadExternalHostAbiProfile(request);

  EXPECT_FALSE(result);
  EXPECT_NE(result.error.find("missing an adjacent canary"), std::string::npos);
}

TEST_F(ExternalHostAbiProfileLoaderTest, RejectsTamperedCanaryAttestation) {
  std::filesystem::path receipt;
  CopyApprovalSet(temporary_root_ / "tampered-canary", &receipt);
  const std::filesystem::path first_canary =
      receipt.parent_path() /
      (payload_id_ + "-" + approval_generation_ + ".canary-1.json");
  nlohmann::json tampered = ReadJson(first_canary);
  ASSERT_FALSE(tampered.is_discarded());
  tampered["readiness_log_sha256"] = std::string(64, 'e');
  ASSERT_EQ(chmod(first_canary.c_str(), 0600), 0);
  WriteJson(first_canary, tampered, 0444);
  ExternalHostAbiProfileRequest request = BaseRequest();
  request.approval_receipt_path = receipt.string();

  const ExternalHostAbiProfileResult result =
      LoadExternalHostAbiProfile(request);

  EXPECT_FALSE(result);
  EXPECT_NE(result.error.find("attestation hash"), std::string::npos);
}

TEST_F(ExternalHostAbiProfileLoaderTest, RejectsWrongCanaryRunIdentity) {
  std::filesystem::path receipt;
  CopyApprovalSet(temporary_root_ / "wrong-canary-run", &receipt);
  const std::filesystem::path second_canary =
      receipt.parent_path() /
      (payload_id_ + "-" + approval_generation_ + ".canary-2.json");
  nlohmann::json mismatched = ReadJson(second_canary);
  ASSERT_FALSE(mismatched.is_discarded());
  mismatched["run"] = 1;
  ASSERT_EQ(chmod(second_canary.c_str(), 0600), 0);
  WriteJson(second_canary, mismatched, 0444);
  ExternalHostAbiProfileRequest request = BaseRequest();
  request.approval_receipt_path = receipt.string();

  const ExternalHostAbiProfileResult result =
      LoadExternalHostAbiProfile(request);

  EXPECT_FALSE(result);
  EXPECT_NE(result.error.find("exact approval evidence"), std::string::npos);
}

TEST_F(ExternalHostAbiProfileLoaderTest, RejectsMismatchedApprovalGeneration) {
  std::filesystem::path receipt;
  CopyApprovalSet(temporary_root_ / "wrong-generation", &receipt);
  nlohmann::json mismatched = ReadJson(receipt);
  ASSERT_FALSE(mismatched.is_discarded());
  mismatched["generation"] = std::string(40, 'f');
  ASSERT_EQ(chmod(receipt.c_str(), 0600), 0);
  WriteJson(receipt, mismatched, 0444);
  ExternalHostAbiProfileRequest request = BaseRequest();
  request.approval_receipt_path = receipt.string();

  const ExternalHostAbiProfileResult result =
      LoadExternalHostAbiProfile(request);

  EXPECT_FALSE(result);
  EXPECT_NE(result.error.find("filename does not match"), std::string::npos);
}

TEST_F(ExternalHostAbiProfileLoaderTest, RejectsNonExactSuccessfulRunCount) {
  std::filesystem::path receipt;
  CopyApprovalSet(temporary_root_ / "wrong-run-count", &receipt);
  nlohmann::json mismatched = ReadJson(receipt);
  ASSERT_FALSE(mismatched.is_discarded());
  mismatched["successful_runs"] = 3;
  ASSERT_EQ(chmod(receipt.c_str(), 0600), 0);
  WriteJson(receipt, mismatched, 0444);
  ExternalHostAbiProfileRequest request = BaseRequest();
  request.approval_receipt_path = receipt.string();

  const ExternalHostAbiProfileResult result =
      LoadExternalHostAbiProfile(request);

  EXPECT_FALSE(result);
  EXPECT_NE(result.error.find("does not authorize"), std::string::npos);
}

TEST_F(ExternalHostAbiProfileLoaderTest, RejectsWritableCanaryAttestation) {
  std::filesystem::path receipt;
  CopyApprovalSet(temporary_root_ / "writable-canary", &receipt);
  const std::filesystem::path first_canary =
      receipt.parent_path() /
      (payload_id_ + "-" + approval_generation_ + ".canary-1.json");
  ASSERT_EQ(chmod(first_canary.c_str(), 0644), 0);
  ExternalHostAbiProfileRequest request = BaseRequest();
  request.approval_receipt_path = receipt.string();

  const ExternalHostAbiProfileResult result =
      LoadExternalHostAbiProfile(request);

  EXPECT_FALSE(result);
  EXPECT_NE(result.error.find("owner-writable"), std::string::npos);
}

nlohmann::json ShippedCatalog() {
  std::ifstream input(std::filesystem::path(MOCKTAIL_TEST_SOURCE_DIR) /
                      "config/roblox_compatibility.json");
  return nlohmann::json::parse(input);
}

// The built-in profiles are the catalog's: a build listed there with a profile
// is built in, with the values written there.
TEST(HostAbiProfileCatalogTest, ACatalogProfileBecomesBuiltIn) {
  nlohmann::json catalog = ShippedCatalog();
  nlohmann::json added;
  for (const auto& entry : catalog["profiles"]) {
    if (entry["elf_build_id"] == "00ce2627eafafafe6257fdf5a544879fa2da7424")
      added = entry;
  }
  ASSERT_TRUE(added.contains("host_abi_profile"));
  const std::string build_id(40, 'e');
  added["elf_build_id"] = build_id;
  added["host_abi_profile"]["elf_build_id"] = build_id;
  added["host_abi_profile"]["init_array_offset"] = "0x123450";
  catalog["profiles"].push_back(added);

  const HostAbiProfileCatalog parsed =
      HostAbiProfileCatalog::Parse(catalog.dump());
  EXPECT_TRUE(parsed.errors().empty()) << parsed.errors().front();
  const HostAbiProfile* profile = parsed.Find(build_id);
  ASSERT_NE(profile, nullptr);
  EXPECT_EQ(profile->elf_build_id, build_id);
  EXPECT_EQ(profile->init_array_offset, 0x123450U);
  EXPECT_EQ(profile->bridge_entries[0].label, "small-allocate");
  EXPECT_FALSE(profile->host_allocator_bridges_supported);
  EXPECT_EQ(parsed.Find(std::string(40, 'f')), nullptr);

  // ARM64 2.748 has no allocator object or empty string slot.
  const HostAbiProfile* arm =
      parsed.Find("c9b85f90f6882869f1f855110f89d3bcc33d6a48");
  ASSERT_NE(arm, nullptr);
  EXPECT_EQ(arm->data_seeds.allocator_object_slot, 0U);
  EXPECT_EQ(arm->data_seeds.empty_string_slot, 0U);
  EXPECT_EQ(arm->native_mimalloc_thread_initializer_after_constructor, 8U);
}

TEST(HostAbiProfileCatalogTest, AnInvalidProfileIsNamedAndLeftOut) {
  nlohmann::json catalog = ShippedCatalog();
  for (auto& entry : catalog["profiles"]) {
    if (entry["elf_build_id"] == "b058394e9f1c8a45e8f7a212beed941c1bf69554")
      entry["host_abi_profile"]["data_seeds"].erase("jni_singleton_slot");
  }
  const HostAbiProfileCatalog parsed =
      HostAbiProfileCatalog::Parse(catalog.dump());
  ASSERT_EQ(parsed.errors().size(), 1U);
  EXPECT_NE(parsed.errors().front().find("b058394e"), std::string::npos)
      << parsed.errors().front();
  EXPECT_EQ(parsed.Find("b058394e9f1c8a45e8f7a212beed941c1bf69554"), nullptr);
  EXPECT_NE(parsed.Find("00ce2627eafafafe6257fdf5a544879fa2da7424"), nullptr);
}

// What the binary serves is the catalog it was built with.
TEST(HostAbiProfileCatalogTest, EveryShippedProfileIsBuiltIn) {
  int profiles = 0;
  const nlohmann::json catalog = ShippedCatalog();
  for (const auto& entry : catalog["profiles"]) {
    if (!entry.contains("host_abi_profile")) continue;
    ++profiles;
    const std::string build_id = entry["elf_build_id"].get<std::string>();
    const HostAbiProfile* builtin = FindHostAbiProfile(build_id);
    ASSERT_NE(builtin, nullptr) << build_id;
    EXPECT_EQ(builtin->init_array_count,
              entry["host_abi_profile"]["init_array_count"].get<size_t>());
  }
  EXPECT_EQ(profiles, 4);
}

}  // namespace
}  // namespace mocktail::compat
