#include "compat/build_profile.h"

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include <unistd.h>

#include <algorithm>
#include <array>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>

#ifndef MOCKTAIL_TEST_SOURCE_DIR
#error "MOCKTAIL_TEST_SOURCE_DIR must point at the Mocktail source tree"
#endif

namespace mocktail::compat {
namespace {

const std::string kManifestPath =
    std::string(MOCKTAIL_TEST_SOURCE_DIR) + "/config/roblox_compatibility.json";
constexpr char kCurrentBuildId[] = "00ce2627eafafafe6257fdf5a544879fa2da7424";

nlohmann::json ReadManifest() {
  nlohmann::json document;
  std::ifstream input(kManifestPath);
  input >> document;
  return document;
}

nlohmann::json& CurrentEntry(nlohmann::json& document) {
  auto& profiles = document["profiles"];
  const auto found = std::find_if(
      profiles.begin(), profiles.end(), [](const auto& profile) {
        return profile.value("elf_build_id", "") == kCurrentBuildId;
      });
  if (found == profiles.end()) {
    throw std::runtime_error("manifest has no current payload profile");
  }
  return *found;
}

TEST(BuildProfileTest, FindsCurrentPayloadAsSupported) {
  const ProfileLookupResult result =
      FindBuildProfile(kManifestPath, kCurrentBuildId);

  ASSERT_TRUE(result) << result.error;
  ASSERT_TRUE(result.profile.has_value());
  EXPECT_EQ(result.profile->version_name, "2.748.1527");
  EXPECT_EQ(result.profile->version_code, 22294);
  EXPECT_EQ(result.profile->status, BuildStatus::kSupported);
  EXPECT_TRUE(result.profile->default_allowed);
  EXPECT_FALSE(result.profile->allow_legacy_binary_patches);
  EXPECT_TRUE(result.profile->allow_host_abi_bridges);
  EXPECT_TRUE(result.profile->allow_host_constructor_replay);
  ASSERT_TRUE(
      result.profile->user_game_settings_fullscreen_setter_rva.has_value());
  EXPECT_EQ(*result.profile->user_game_settings_fullscreen_setter_rva,
            0x59ec602U);
  ASSERT_TRUE(result.profile->fmod_output_device_bridge.has_value());
  const auto& bridge = *result.profile->fmod_output_device_bridge;
  EXPECT_EQ(bridge.vtable_rva, 0x6b50230U);
  EXPECT_EQ(bridge.string_constructor_rva, 0x1af4080U);
  EXPECT_EQ(bridge.count_method_rva, 0x2ce4c34U);
  EXPECT_EQ(bridge.info_method_rva, 0x2ce4cd4U);
  EXPECT_EQ(bridge.current_method_rva, 0x2ce4c84U);
  EXPECT_EQ(bridge.select_method_rva, 0x2ce452aU);
  ASSERT_TRUE(bridge.has_input_devices());
  EXPECT_EQ(bridge.input_method_rvas[0], 0x2ce5084U);
  EXPECT_EQ(bridge.current_vtable_index(), 8U);
}

TEST(BuildProfileTest, ReportsUnknownBuildWithoutInventingProfile) {
  const ProfileLookupResult result = FindBuildProfile(
      kManifestPath, "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa");

  ASSERT_TRUE(result) << result.error;
  EXPECT_FALSE(result.profile.has_value());
}

TEST(BuildProfileTest, RejectsInvalidBuildId) {
  const ProfileLookupResult result = FindBuildProfile(kManifestPath, "oops");

  EXPECT_FALSE(result);
  EXPECT_FALSE(result.error.empty());
}

TEST(BuildProfileTest, PinnedPayloadPublishesInputRoutesInItsManifest) {
  constexpr const char* build_id = "00ce2627eafafafe6257fdf5a544879fa2da7424";
  nlohmann::json document;
  std::ifstream(kManifestPath) >> document;
  const auto& profiles = document.at("profiles");
  const auto entry = std::find_if(profiles.begin(), profiles.end(),
      [&](const auto& profile) { return profile.at("elf_build_id") == build_id; });
  ASSERT_NE(entry, profiles.end());
  const auto& bridge = entry->at("fmod_output_device_bridge");
  for (const auto* field : {"input_count_method_rva", "input_info_method_rva",
                            "input_current_method_rva", "input_select_method_rva"}) {
    EXPECT_TRUE(bridge.contains(field)) << field;
  }

  const auto result = FindBuildProfile(kManifestPath, build_id);
  ASSERT_TRUE(result && result.profile) << result.error;
  ASSERT_TRUE(result.profile->fmod_output_device_bridge);
  const auto& parsed = *result.profile->fmod_output_device_bridge;
  EXPECT_TRUE(parsed.has_input_devices());
  EXPECT_EQ(parsed.input_method_rvas,
            (std::array<std::uintptr_t, 4>{0x2ce5084, 0x2ce5092,
                                          0x2ce54ec, 0x2ce42c8}));
}

TEST(BuildProfileTest, RestoresCached3222InputOnlyForTheExactVtableLayout) {
  // A 2.742.1059 manifest cached before input-device support.
  nlohmann::json cached = {
      {"version_name", "2.742.1059"},
      {"version_code", 3222},
      {"elf_build_id", "a67a91ef96c700c0730acd36a250c2f93cfafbc1"},
      {"status", "experimental"},
      {"default_allowed", false},
      {"allow_legacy_binary_patches", false},
      {"allow_host_abi_bridges", true},
      {"allow_host_constructor_replay", true},
      {"fmod_output_device_bridge",
       {{"vtable_rva", "0x6e3d1d0"},
        {"string_constructor_rva", "0x1e1c0b4"},
        {"count_method_rva", "0x2ee4890"},
        {"info_method_rva", "0x2ee4930"},
        {"current_method_rva", "0x2ee48e0"},
        {"select_method_rva", "0x2ee4192"},
        {"vtable_layout_version", 2}}},
      {"reason", "cached"},
  };
  char path[] = "/tmp/mocktail-input-3222-XXXXXX";
  const int descriptor = mkstemp(path);
  ASSERT_GE(descriptor, 0);
  close(descriptor);
  struct Cleanup {
    const char* path;
    ~Cleanup() { unlink(path); }
  } cleanup{path};
  const auto read = [&](const nlohmann::json& profile) {
    {
      std::ofstream output(path);
      output << nlohmann::json{{"schema_version", 1}, {"profiles", {profile}}};
    }
    return FindBuildProfile(path, profile.at("elf_build_id").get<std::string>());
  };

  const auto restored = read(cached);
  ASSERT_TRUE(restored && restored.profile) << restored.error;
  ASSERT_TRUE(restored.profile->fmod_output_device_bridge);
  EXPECT_TRUE(restored.profile->fmod_output_device_bridge->has_input_devices());
  EXPECT_EQ(restored.profile->fmod_output_device_bridge->input_method_rvas,
            (std::array<std::uintptr_t, 4>{0x2ee4f10, 0x2ee4f1e,
                                          0x2ee536c, 0x2ee3f32}));
  EXPECT_EQ(restored.profile->status, BuildStatus::kExperimental);
  EXPECT_FALSE(restored.profile->default_allowed);

  for (int changed = 0; changed < 3; ++changed) {
    SCOPED_TRACE(changed);
    auto other = cached;
    if (changed == 0) other["elf_build_id"] = std::string(40, 'a');
    if (changed == 1) other["fmod_output_device_bridge"]["vtable_rva"] = "0x1000";
    if (changed == 2) other["fmod_output_device_bridge"]["vtable_layout_version"] = 1;
    const auto result = read(other);
    ASSERT_TRUE(result && result.profile) << result.error;
    ASSERT_TRUE(result.profile->fmod_output_device_bridge);
    EXPECT_FALSE(result.profile->fmod_output_device_bridge->has_input_devices());
  }

  auto partial = cached;
  partial["fmod_output_device_bridge"]["input_count_method_rva"] = "0x2ee4f10";
  EXPECT_FALSE(read(partial));
}

TEST(BuildProfileTest, RejectsInvalidManifest) {
  const ProfileLookupResult result =
      FindBuildProfile("/dev/null", kCurrentBuildId);

  EXPECT_FALSE(result);
  EXPECT_FALSE(result.error.empty());
}

TEST(BuildProfileTest, RejectsPartialInputProfilesAndUpgradesCachedLayouts) {
  nlohmann::json document = ReadManifest();
  auto& entry = CurrentEntry(document);
  auto& bridge = entry["fmod_output_device_bridge"];
  char path[] = "/tmp/mocktail-input-profile-XXXXXX";
  int fd = mkstemp(path);
  ASSERT_GE(fd, 0);
  close(fd);
  const auto read = [&] {
    {
      std::ofstream output(path);
      output << document;
    }
    return FindBuildProfile(path, entry["elf_build_id"].get<std::string>());
  };
  bridge.erase("input_count_method_rva");
  EXPECT_FALSE(read());
  for (const auto* name : {"input_info_method_rva", "input_current_method_rva",
                           "input_select_method_rva"})
    bridge.erase(name);
  auto result = read();
  ASSERT_TRUE(result && result.profile);
  EXPECT_FALSE(result.profile->fmod_output_device_bridge->has_input_devices());
  // A 2.738.1397 manifest cached before input devices gains its routes.
  entry["elf_build_id"] = "5f0704edd9064f566ee3d6df2bd2fabbcc709f03";
  bridge["vtable_rva"] = "0x6cd3ce0";
  result = read();
  ASSERT_TRUE(result && result.profile);
  EXPECT_EQ(result.profile->fmod_output_device_bridge->input_method_rvas[3],
            0x320bd18U);
  bridge["vtable_rva"] = "0x1000";
  result = read();
  ASSERT_TRUE(result && result.profile);
  EXPECT_FALSE(result.profile->fmod_output_device_bridge->has_input_devices());
  unlink(path);
}

TEST(BuildProfileTest, ParsesOnlyKnownFmodVtableLayouts) {
  char path[] = "/tmp/mocktail-fmod-profile-XXXXXX";
  const int descriptor = mkstemp(path);
  ASSERT_GE(descriptor, 0);
  close(descriptor);
  for (const std::string layout : {"1", "2", "0", "3", "true", "\"2\"", "null"}) {
    nlohmann::json document = ReadManifest();
    CurrentEntry(document)["fmod_output_device_bridge"]
                          ["vtable_layout_version"] =
                              nlohmann::json::parse(layout);
    { std::ofstream output(path); output << document; }
    const auto result = FindBuildProfile(path, kCurrentBuildId);
    if (layout == "1" || layout == "2") {
      EXPECT_TRUE(result) << result.error;
      if (result.profile && result.profile->fmod_output_device_bridge) {
        const auto& bridge = *result.profile->fmod_output_device_bridge;
        EXPECT_EQ(bridge.current_vtable_index(), layout == "2" ? 8U : 7U);
        EXPECT_EQ(bridge.select_vtable_index(), layout == "2" ? 19U : 17U);
      } else {
        ADD_FAILURE() << "parsed layout lost its FMOD profile";
      }
    } else {
      EXPECT_FALSE(result) << layout;
    }
  }
  unlink(path);
}

}  // namespace
}  // namespace mocktail::compat
