// Contract tests for the experimental DebugDeviceVR bridge. They pin the
// machine-code contracts of the exact 3222 payload ABI and the fail-closed
// bridge lifecycle; they do not execute any guest code.
#include <elf.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cmath>
#include <limits>
#include "mocktail/vr/openxr_backend.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include "compat/build_profile.h"
#include "mocktail/vr/roblox_vr_device_bridge.h"
#include "vr/roblox_vr_device_bridge_internal.h"

namespace mocktail::vr {
namespace internal {
// Inject host fixture callbacks without executing or relaxing production ELF
// activation checks. Objects retain the guest byte layout, never host C++ ABI.
struct VrBridgeTestAccess {
  static void Configure(RobloxVrDeviceBridge &bridge, std::uintptr_t base,
                        std::uintptr_t size,
                        const compat::VrDebugDeviceBridgeProfile &profile,
                        RobloxVrDeviceBridge::StateGetterFn getter) {
    bridge.profile_ = profile;
    bridge.image_base_ = base;
    bridge.image_size_ = size;
    bridge.original_state_getter_ = getter;
    bridge.active_ = true;
  }
};
} // namespace internal
namespace {

using internal::kConstructorContractSize;
using internal::kEyeGetterContractSize;
using internal::kInitializerContractSize;
using internal::kStateGetterContractSize;

// Real 3222 machine code, transcribed from the verified payload disassembly
// (a67a91ef96c700c0730acd36a250c2f93cfafbc1).
const std::vector<uint8_t> kStateGetter = {
    0x55, 0x48, 0x89, 0xe5, 0x53, 0x50, 0x48, 0x89, 0xfb, 0x48, 0x83,
    0xc6, 0x14, 0xba, 0x38, 0x01, 0x00, 0x00, 0xe8, 0xb3, 0xe0, 0x90,
    0x01, 0x48, 0x89, 0xd8, 0x48, 0x83, 0xc4, 0x08, 0x5b, 0x5d, 0xc3};

const std::vector<uint8_t> kEyeGetter = {0x48, 0x63, 0xc6, 0x48, 0xc1, 0xe0,
                                         0x04, 0x48, 0x8b, 0x84, 0x07, 0x50,
                                         0x01, 0x00, 0x00, 0xc3};

const internal::VrBuildContract& TestContract() {
  return *internal::FindVrBuildContract(
      "a67a91ef96c700c0730acd36a250c2f93cfafbc1");
}

std::vector<uint8_t> ValidConstructor() {
  std::vector<uint8_t> code(kConstructorContractSize, 0x90);
  const std::vector<uint8_t> prologue = {
      0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55,
      0x41, 0x54, 0x53, 0x48, 0x83, 0xec, 0x28, 0x49, 0x89, 0xcf,
      0x41, 0x89, 0xd4, 0x41, 0x89, 0xf5, 0x48, 0x89, 0xfb};
  std::memcpy(code.data(), prologue.data(), prologue.size());
  const std::vector<std::vector<uint8_t>> markers = {
      {0x48, 0x8d, 0x05, 0x92, 0x71, 0xbe, 0x01},
      {0x48, 0x89, 0x07},
      {0xc7, 0x47, 0x10, 0x06, 0x00, 0x00, 0x00},
      {0x4c, 0x8d, 0x77, 0x14, 0xba, 0x34, 0x01, 0x00, 0x00},
      {0x44, 0x89, 0xab, 0x90, 0x01, 0x00, 0x00, 0x44, 0x89, 0xa3, 0x94, 0x01,
       0x00, 0x00},
      {0x4c, 0x89, 0xbb, 0x98, 0x01, 0x00, 0x00},
  };
  std::memcpy(code.data() + 43, markers.front().data(), markers.front().size());
  size_t offset = 64;
  for (const auto &marker : markers) {
    std::memcpy(code.data() + offset, marker.data(), marker.size());
    offset += marker.size() + 8;
  }
  return code;
}

compat::VrDebugDeviceBridgeProfile TestProfile() {
  compat::VrDebugDeviceBridgeProfile profile{};
  profile.vtable_rva = 0x7083a48;
  profile.constructor_rva = 0x549c884;
  profile.state_getter_rva = 0x549cc66;
  profile.eye_getter_rva = 0x549cc56;
  profile.eye_initializer_rva = 0x549cc88;
  profile.emulator_flag_storage_rva = 0x74d1640;
  profile.device_create_framebuffer_vtable_offset = 0x190;
  return profile;
}

std::vector<uint8_t>
ValidInitializer(const compat::VrDebugDeviceBridgeProfile &profile) {
  std::vector<uint8_t> code(kInitializerContractSize, 0x90);
  const std::vector<uint8_t> prologue = {
      0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54,
      0x53, 0x48, 0x81, 0xec, 0xa8, 0x00, 0x00, 0x00, 0x48, 0x89, 0xb5, 0x50};
  std::memcpy(code.data(), prologue.data(), prologue.size());
  const uint32_t slot =
      static_cast<uint32_t>(profile.device_create_framebuffer_vtable_offset);
  const std::vector<std::vector<uint8_t>> markers = {
      {0xb1, 0x01, 0x88, 0x8f, 0x47, 0x01, 0x00, 0x00, 0x88, 0x8f,
       0x94, 0x00, 0x00, 0x00, 0x88, 0x8f, 0x44, 0x01, 0x00, 0x00},
      {0x48, 0x8d, 0x87, 0x70, 0x01, 0x00, 0x00},
      {0x48, 0x8d, 0x87, 0x50, 0x01, 0x00, 0x00},
      {0x48, 0x8b, 0x06, 0x48, 0x8b, 0x80, static_cast<uint8_t>(slot),
       static_cast<uint8_t>(slot >> 8), static_cast<uint8_t>(slot >> 16),
       static_cast<uint8_t>(slot >> 24)},
      {0x41, 0xbf, 0x01, 0x00, 0x00, 0x00, 0xf6, 0x85, 0x5c, 0xff, 0xff, 0xff,
       0x01, 0xb9, 0x00},
  };
  size_t offset = 64;
  for (const auto &marker : markers) {
    std::memcpy(code.data() + offset, marker.data(), marker.size());
    offset += marker.size() + 8;
  }
  return code;
}

compat::BuildProfile MakeBuildProfile(bool with_vr, bool allow_bridges) {
  compat::BuildProfile profile{};
  profile.version_name = "2.742.1059";
  profile.version_code = 3222;
  profile.elf_build_id = "a67a91ef96c700c0730acd36a250c2f93cfafbc1";
  profile.status = compat::BuildStatus::kSupported;
  profile.default_allowed = true;
  profile.allow_host_abi_bridges = allow_bridges;
  if (with_vr) {
    profile.vr_debug_device_bridge = TestProfile();
  }
  return profile;
}

struct alignas(8) GuestObject {
  std::array<std::uint8_t, 0x228> bytes{};
  template <typename T> void Put(std::size_t offset, T value) {
    std::memcpy(bytes.data() + offset, &value, sizeof(value));
  }
};
std::uint8_t fixture_flag = 1;
std::uintptr_t fixture_device_vtable[1];
int fixture_initializations = 0;
bool fixture_partial = false;
void FixtureInitialize(void *object, void *) {
  auto *guest = static_cast<GuestObject *>(object);
  ++fixture_initializations;
  guest->bytes[internal::kReadyByteOffset] = 1;
  guest->Put<std::uintptr_t>(internal::kFramebufferSlotOffset, 0x100);
  if (fixture_partial)
    return;
  guest->Put<std::uintptr_t>(internal::kFramebufferSlotOffset + 16, 0x200);
  guest->Put<std::uintptr_t>(internal::kTextureSlotOffset, 0x300);
  guest->Put<std::uintptr_t>(internal::kTextureSlotOffset + 16, 0x400);
}
void *FixtureState(void *output, void *object) {
  std::memcpy(output,
              static_cast<GuestObject *>(object)->bytes.data() +
                  internal::kStateOffset,
              internal::kStateCopySize);
  return output;
}

TEST(VrBridgeLifecycle, ReinitializesReusedAddressesAndMoreThanFourObjects) {
  RobloxVrDeviceBridge bridge;
  fixture_initializations = 0;
  fixture_partial = false;
  const auto init = reinterpret_cast<std::uintptr_t>(&FixtureInitialize);
  const auto flag = reinterpret_cast<std::uintptr_t>(&fixture_flag);
  const auto vtable = reinterpret_cast<std::uintptr_t>(fixture_device_vtable);
  const auto base = std::min({init, flag, vtable}) - 8;
  auto profile = TestProfile();
  profile.eye_initializer_rva = init - base;
  profile.emulator_flag_storage_rva = flag - base;
  profile.device_create_framebuffer_vtable_offset = 0;
  fixture_device_vtable[0] = init;
  std::uintptr_t device = vtable;
  internal::VrBridgeTestAccess::Configure(
      bridge, base, std::max({init, flag, vtable}) - base + 64, profile,
      &FixtureState);
  bridge.NoteHostPresent();
  std::array<std::uint8_t, internal::kStateCopySize> output{};
  std::array<GuestObject, 8> guests;
  for (int cycle = 0; cycle < 2; ++cycle) {
    for (auto &guest : guests) {
      guest = {}; // Constructor at a new or previously used address.
      guest.Put<std::uintptr_t>(0, base + profile.vtable_rva);
      guest.Put<const char *>(internal::kObjectNameOffset, "DebugDevice");
      guest.Put<std::uint32_t>(internal::kObjectTypeOffset, 6);
      guest.Put<std::uint32_t>(internal::kWidthOffset, 500);
      guest.Put<std::uint32_t>(internal::kHeightOffset, 500);
      guest.Put<void *>(internal::kGraphicsDeviceOffset, &device);
      const int before = fixture_initializations;
      bridge.OnStateGetterCall(output.data(), &guest);
      EXPECT_EQ(fixture_initializations, before + 1);
      EXPECT_EQ(output[internal::kStateReadyOffsetInCopy], 1);
      bridge.OnStateGetterCall(output.data(), &guest);
      EXPECT_EQ(fixture_initializations, before + 1);
    }
  }
  EXPECT_EQ(bridge.initialized_device_count(), 16);
  // A partially constructed device must not expose ready to the renderer or
  // repeatedly invoke the initializer on top of its existing allocations.
  auto &guest = guests[0];
  for (std::size_t i = internal::kFramebufferSlotOffset;
       i < internal::kWidthOffset; ++i)
    guest.bytes[i] = 0;
  guest.bytes[internal::kReadyByteOffset] = 0;
  fixture_partial = true;
  bridge.OnStateGetterCall(output.data(), &guest);
  EXPECT_EQ(output[internal::kStateReadyOffsetInCopy], 0);
  const int before = fixture_initializations;
  bridge.OnStateGetterCall(output.data(), &guest);
  EXPECT_EQ(fixture_initializations, before);
  EXPECT_EQ(output[internal::kStateReadyOffsetInCopy], 0);
  fixture_partial = false;
}

TEST(VrResourceReadiness,
     RejectsReadyByteAloneAliasedEyesAndInvalidDimensions) {
  GuestObject guest;
  guest.Put<std::uint32_t>(internal::kWidthOffset, 500);
  guest.Put<std::uint32_t>(internal::kHeightOffset, 500);
  EXPECT_EQ(internal::InspectEyeResources(&guest),
            internal::EyeResourceState::kEmpty);
  guest.bytes[internal::kReadyByteOffset] = 1;
  EXPECT_EQ(internal::InspectEyeResources(&guest),
            internal::EyeResourceState::kInvalid);
  FixtureInitialize(&guest, nullptr);
  EXPECT_EQ(internal::InspectEyeResources(&guest),
            internal::EyeResourceState::kReady);
  guest.Put<std::uintptr_t>(internal::kFramebufferSlotOffset + 16, 0x100);
  EXPECT_EQ(internal::InspectEyeResources(&guest),
            internal::EyeResourceState::kInvalid);
  FixtureInitialize(&guest, nullptr);
  guest.Put<std::uint32_t>(internal::kWidthOffset, 0);
  EXPECT_EQ(internal::InspectEyeResources(&guest),
            internal::EyeResourceState::kInvalid);
}

TEST(VrStateGetterContract, AcceptsExact3222Bytes) {
  ASSERT_EQ(kStateGetter.size(), kStateGetterContractSize);
  EXPECT_TRUE(internal::HasExpectedVrStateGetterContract(
      kStateGetter.data(), kStateGetter.size(), TestContract()));
}

TEST(VrStateGetterContract, RejectsCorruptionAndShortInput) {
  EXPECT_FALSE(
      internal::HasExpectedVrStateGetterContract(nullptr, 0, TestContract()));
  EXPECT_FALSE(internal::HasExpectedVrStateGetterContract(
      kStateGetter.data(), kStateGetter.size() - 1, TestContract()));
  std::vector<uint8_t> corrupted = kStateGetter;
  // The sret copy size (0x138) must be pinned; corrupt one byte of it.
  corrupted[13] ^= 0xff;
  EXPECT_FALSE(internal::HasExpectedVrStateGetterContract(
      corrupted.data(), corrupted.size(), TestContract()));
}

TEST(VrBuildContracts, RejectsUnknownBuildsAndMismatchedMetadata) {
  EXPECT_EQ(FindRobloxVrDeviceProfile("unknown"), nullptr);
  auto profile = MakeBuildProfile(true, true);
  profile.elf_build_id = "1f8b6cc6597d6ae49104d32f0a30c79d029f400d";
  RobloxVrDeviceBridge bridge;
  EXPECT_FALSE(bridge.Install(profile).ok());
  profile.vr_debug_device_bridge =
      *FindRobloxVrDeviceProfile(profile.elf_build_id);
  EXPECT_TRUE(bridge.Install(profile).ok());
  EXPECT_FALSE(bridge.active());
}

TEST(VrBuildContracts, RestoresVrForApprovedProfileWithoutVrMetadata) {
  auto profile = MakeBuildProfile(false, true);
  profile.elf_build_id = "1f8b6cc6597d6ae49104d32f0a30c79d029f400d";
  const auto* vr = FindRobloxVrDeviceProfile(profile.elf_build_id);
  ASSERT_NE(vr, nullptr);
  EXPECT_EQ(vr->device_create_framebuffer_vtable_offset, 0x1b0u);
  profile.vr_debug_device_bridge = *vr;
  RobloxVrDeviceBridge bridge;
  EXPECT_TRUE(bridge.Install(profile).ok());
}

TEST(VrStateGetterContract, Verifies20836CopyTargetAndRejectsWrongBuild) {
  const auto& latest = *internal::FindVrBuildContract(
      "1f8b6cc6597d6ae49104d32f0a30c79d029f400d");
  auto code = kStateGetter;
  const std::uint8_t displacement[] = {0x77, 0xd6, 0x94, 0x01};
  std::memcpy(code.data() + 19, displacement, sizeof(displacement));
  EXPECT_TRUE(internal::HasExpectedVrStateGetterContract(code.data(),
                                                         code.size(), latest));
  EXPECT_FALSE(internal::HasExpectedVrStateGetterContract(
      code.data(), code.size(), TestContract()));
  code[19] ^= 1;
  EXPECT_FALSE(internal::HasExpectedVrStateGetterContract(code.data(),
                                                          code.size(), latest));
}

TEST(VrConstructorContract, VerifiesRelocatedVtableFor20836) {
  const auto& latest =
      *FindRobloxVrDeviceProfile("1f8b6cc6597d6ae49104d32f0a30c79d029f400d");
  auto code = ValidConstructor();
  const std::uint8_t displacement[] = {0x8e, 0x5d, 0xc2, 0x01};
  std::memcpy(code.data() + 46, displacement, sizeof(displacement));
  EXPECT_TRUE(internal::HasExpectedVrConstructorContract(code.data(),
                                                         code.size(), latest));
  EXPECT_FALSE(internal::HasExpectedVrConstructorContract(
      code.data(), code.size(), TestProfile()));
}

TEST(VrPointerContract, PinsWorkspaceAndCameraSlotForEachBuild) {
  for (const auto* id : {"a67a91ef96c700c0730acd36a250c2f93cfafbc1",
                         "1f8b6cc6597d6ae49104d32f0a30c79d029f400d"}) {
    const auto& contract = *internal::FindVrBuildContract(id);
    std::array<std::uint8_t, 0x1b2> code{};
    // movsxd rax,[rsi+selector] and movss xmm0,[r14+HeadScale].
    const std::uint8_t selector_load[] = {0x48, 0x63, 0x86};
    std::memcpy(code.data() + 0x24, selector_load, sizeof(selector_load));
    const std::uint32_t selector = contract.pointer_hand_selector_offset;
    std::memcpy(code.data() + 0x27, &selector, sizeof(selector));
    const std::uint8_t scale_load[] = {0xf3, 0x41, 0x0f, 0x10, 0x86};
    std::memcpy(code.data() + 0x13d, scale_load, sizeof(scale_load));
    const std::uint32_t head_scale = contract.camera_head_scale_offset;
    std::memcpy(code.data() + 0x142, &head_scale, sizeof(head_scale));
    const std::uint8_t prologue[] = {0x55, 0x48, 0x89, 0xe5, 0x41,
                                     0x57, 0x41, 0x56, 0x41, 0x54,
                                     0x53, 0x48, 0x83, 0xec, 0x70};
    std::memcpy(code.data(), prologue, sizeof(prologue));
    code[0x59] = 0xe8;
    const std::int32_t displacement =
        static_cast<std::int64_t>(contract.workspace_getter_rva) -
        (contract.pointer_frame_rva + 0x5e);
    std::memcpy(code.data() + 0x5a, &displacement, sizeof(displacement));
    code[0x6d] = 0xff;
    code[0x6e] = 0x91;
    const std::uint32_t slot = contract.camera_vtable_offset;
    std::memcpy(code.data() + 0x6f, &slot, sizeof(slot));
    EXPECT_TRUE(internal::HasExpectedVrPointerContract(code.data(), code.size(),
                                                       contract));
    code[0x6f] ^= 8;
    EXPECT_FALSE(internal::HasExpectedVrPointerContract(code.data(),
                                                        code.size(), contract));
    code[0x6f] ^= 8;
    code[0x27] ^= 0x10;
    EXPECT_FALSE(internal::HasExpectedVrPointerContract(code.data(),
                                                        code.size(), contract));
    code[0x27] ^= 0x10;
    code[0x142] ^= 0x10;
    EXPECT_FALSE(internal::HasExpectedVrPointerContract(code.data(),
                                                        code.size(), contract));
    code[0x142] ^= 0x10;
    code[0x5a] ^= 1;
    EXPECT_FALSE(internal::HasExpectedVrPointerContract(code.data(),
                                                        code.size(), contract));
  }
}

TEST(VrEyeGetterContract, AcceptsExact3222Bytes) {
  ASSERT_EQ(kEyeGetter.size(), kEyeGetterContractSize);
  EXPECT_TRUE(internal::HasExpectedVrEyeGetterContract(kEyeGetter.data(),
                                                       kEyeGetter.size()));
}

TEST(VrEyeGetterContract, RejectsDifferentEyeSlotOffset) {
  std::vector<uint8_t> shifted = kEyeGetter;
  // +0x150 -> +0x160: a different eye slot layout must not pass.
  shifted[11] = 0x60;
  EXPECT_FALSE(
      internal::HasExpectedVrEyeGetterContract(shifted.data(), shifted.size()));
}

TEST(VrConstructorContract, AcceptsMarkersAndRejectsEachMissingOne) {
  const std::vector<uint8_t> valid = ValidConstructor();
  EXPECT_TRUE(internal::HasExpectedVrConstructorContract(
      valid.data(), valid.size(), TestProfile()));
  EXPECT_FALSE(internal::HasExpectedVrConstructorContract(
      valid.data(), valid.size() - 1, TestProfile()));
  // Corrupting the graphics-device capture (+0x198 store) must fail closed.
  std::vector<uint8_t> no_device_store = valid;
  for (size_t index = 0; index + 7 <= no_device_store.size(); ++index) {
    if (no_device_store[index] == 0x4c && no_device_store[index + 1] == 0x89 &&
        no_device_store[index + 2] == 0xbb) {
      no_device_store[index + 3] ^= 0xff;
      break;
    }
  }
  EXPECT_FALSE(internal::HasExpectedVrConstructorContract(
      no_device_store.data(), no_device_store.size(), TestProfile()));
}

TEST(VrInitializerContract, PinsDeviceVtableSlotFromProfile) {
  const compat::VrDebugDeviceBridgeProfile profile = TestProfile();
  const std::vector<uint8_t> valid = ValidInitializer(profile);
  EXPECT_TRUE(internal::HasExpectedVrEyeInitializerContract(
      valid.data(), valid.size(), profile));

  // The 20836 payload uses +0x1b0; a profile mismatch must fail closed.
  compat::VrDebugDeviceBridgeProfile other = profile;
  other.device_create_framebuffer_vtable_offset = 0x1b0;
  EXPECT_FALSE(internal::HasExpectedVrEyeInitializerContract(
      valid.data(), valid.size(), other));

  std::vector<uint8_t> no_ready_byte = valid;
  for (size_t index = 0; index + 8 <= no_ready_byte.size(); ++index) {
    if (no_ready_byte[index] == 0xb1 && no_ready_byte[index + 1] == 0x01 &&
        no_ready_byte[index + 2] == 0x88) {
      no_ready_byte[index + 4] ^= 0xff;
      break;
    }
  }
  EXPECT_FALSE(internal::HasExpectedVrEyeInitializerContract(
      no_ready_byte.data(), no_ready_byte.size(), profile));
}

TEST(VrVtableContract, RequiresExactProfileRvas) {
  const compat::VrDebugDeviceBridgeProfile profile = TestProfile();
  const std::uintptr_t base = 0x10000000;
  std::vector<std::uintptr_t> vtable(internal::kEyeInitializerVtableSlot / 8 +
                                     1);
  vtable[internal::kStateGetterVtableSlot / 8] =
      base + profile.state_getter_rva;
  vtable[internal::kEyeGetterVtableSlot / 8] = base + profile.eye_getter_rva;
  vtable[internal::kEyeInitializerVtableSlot / 8] =
      base + profile.eye_initializer_rva;
  EXPECT_TRUE(
      internal::HasExpectedVrDebugDeviceVtable(vtable.data(), base, profile));
  vtable[internal::kEyeInitializerVtableSlot / 8] += 16;
  EXPECT_FALSE(
      internal::HasExpectedVrDebugDeviceVtable(vtable.data(), base, profile));

  // 2.748 moved the eye initializer from +0xd0 to +0xe8.
  constexpr std::size_t kSlot22294 = 0xe8;
  std::vector<std::uintptr_t> vtable_22294(kSlot22294 / 8 + 1);
  vtable_22294[internal::kStateGetterVtableSlot / 8] =
      base + profile.state_getter_rva;
  vtable_22294[internal::kEyeGetterVtableSlot / 8] =
      base + profile.eye_getter_rva;
  vtable_22294[kSlot22294 / 8] = base + profile.eye_initializer_rva;
  EXPECT_TRUE(internal::HasExpectedVrDebugDeviceVtable(
      vtable_22294.data(), base, profile, kSlot22294));
  EXPECT_FALSE(internal::HasExpectedVrDebugDeviceVtable(
      vtable_22294.data(), base, profile, internal::kEyeInitializerVtableSlot));
}

TEST(VrBridgeLifecycle, InstallRejectsMissingMetadataAndWrongPermissions) {
  {
    RobloxVrDeviceBridge bridge;
    const compat::BuildProfile profile = MakeBuildProfile(false, true);
    const Status status = bridge.Install(profile);
    EXPECT_FALSE(status.ok());
    EXPECT_EQ(status.code(), StatusCode::kFailedPrecondition);
  }
  {
    RobloxVrDeviceBridge bridge;
    const compat::BuildProfile profile = MakeBuildProfile(true, false);
    const Status status = bridge.Install(profile);
    EXPECT_FALSE(status.ok());
    EXPECT_EQ(status.code(), StatusCode::kFailedPrecondition);
  }
}

TEST(VrBridgeLifecycle, SingleProcessOwnerAndFailClosedActivation) {
  RobloxVrDeviceBridge first;
  ASSERT_TRUE(first.Install(MakeBuildProfile(true, true)).ok());
  {
    RobloxVrDeviceBridge second;
    const Status status = second.Install(MakeBuildProfile(true, true));
    EXPECT_FALSE(status.ok());
    EXPECT_EQ(status.code(), StatusCode::kFailedPrecondition);
  }
  // A non-ELF image base must be rejected without touching memory.
  const Status bad_image = first.Activate(0);
  EXPECT_FALSE(bad_image.ok());
  EXPECT_EQ(bad_image.code(), StatusCode::kInvalidArgument);
  EXPECT_FALSE(first.active());
  // While armed, a failed activation must surface to the caller.
  const Status notified = NotifyRobloxVrImageLoaded(0);
  EXPECT_FALSE(notified.ok());
  first.Shutdown();
}

TEST(VrBridgeLifecycle, NotificationIsNoOpWithoutArmedBridge) {
  EXPECT_TRUE(NotifyRobloxVrImageLoaded(0).ok());
}

TEST(VrProfileParsing, ParsesAndRejectsBridgeSection) {
  const std::string directory = std::string(MOCKTAIL_TEST_BINARY_DIRECTORY);
  const auto write_manifest = [&directory](const char *name,
                                           const std::string &contents) {
    const std::string path = directory + "/" + name;
    std::ofstream output(path);
    output << contents;
    output.close();
    return path;
  };
  const std::string base_profile = R"({
    "schema_version": 1,
    "profiles": [{
      "version_name": "2.736.1408",
      "version_code": 2998,
      "elf_build_id": "ade08266c67aee88ec9c1d00902150e1684dad3a",
      "status": "supported",
      "default_allowed": true,
      "allow_legacy_binary_patches": false,
      "allow_host_abi_bridges": true,
      "allow_host_constructor_replay": true,
      "reason": "test"
    }]
  })";
  {
    const std::string path =
        write_manifest("vr_profile_absent.json", base_profile);
    const auto result = compat::FindBuildProfile(
        path, "ade08266c67aee88ec9c1d00902150e1684dad3a");
    ASSERT_TRUE(result);
    ASSERT_TRUE(result.profile.has_value());
    EXPECT_FALSE(result.profile->vr_debug_device_bridge.has_value());
    std::remove(path.c_str());
  }
  {
    std::string manifest = base_profile;
    const std::string anchor = R"("reason": "test")";
    manifest.replace(manifest.find(anchor), anchor.size(),
                     R"("vr_debug_device_bridge": {
             "vtable_rva": "0x6c87b38",
             "constructor_rva": "0x3810614",
             "state_getter_rva": "0x38109f6",
             "eye_getter_rva": "0x38109e6",
             "eye_initializer_rva": "0x3810a18",
             "emulator_flag_storage_rva": "0x7369920",
             "device_create_framebuffer_vtable_offset": "0x180"
           },
           "reason": "test")");
    const std::string path = write_manifest("vr_profile_valid.json", manifest);
    const auto result = compat::FindBuildProfile(
        path, "ade08266c67aee88ec9c1d00902150e1684dad3a");
    ASSERT_TRUE(result);
    ASSERT_TRUE(result.profile.has_value());
    ASSERT_TRUE(result.profile->vr_debug_device_bridge.has_value());
    const auto &bridge = *result.profile->vr_debug_device_bridge;
    EXPECT_EQ(bridge.vtable_rva, 0x6c87b38u);
    EXPECT_EQ(bridge.eye_initializer_rva, 0x3810a18u);
    EXPECT_EQ(bridge.device_create_framebuffer_vtable_offset, 0x180u);
    std::remove(path.c_str());
  }
  {
    std::string manifest = base_profile;
    const std::string anchor = R"("reason": "test")";
    manifest.replace(manifest.find(anchor), anchor.size(),
                     R"("vr_debug_device_bridge": {
                          "vtable_rva": "0x6c87b38"
                        },
                        "reason": "test")");
    const std::string path =
        write_manifest("vr_profile_incomplete.json", manifest);
    const auto result = compat::FindBuildProfile(
        path, "ade08266c67aee88ec9c1d00902150e1684dad3a");
    EXPECT_FALSE(result);
    std::remove(path.c_str());
  }
}

// Reproduces issue #153: a Roblox build whose compatibility profile arms the
// fullscreen and output-device bridges but carries no vr_debug_device_bridge
// metadata must fail closed when --vr is requested, surfacing the exact
// FATAL message the reporter saw.
TEST(VrProfileParsing, Issue153VrBridgeFailsWithoutMetadataForArmedProfile) {
  const std::string directory = std::string(MOCKTAIL_TEST_BINARY_DIRECTORY);
  const auto write_manifest = [&directory](const char *name,
                                           const std::string &contents) {
    const std::string path = directory + "/" + name;
    std::ofstream output(path);
    output << contents;
    output.close();
    return path;
  };

  // The reporter's payload Build ID from the issue log. The profile is
  // fully armed for fullscreen + FMOD output-device interposition, so the
  // runtime reaches the VR device bridge install step, but it omits
  // vr_debug_device_bridge entirely.
  const std::string manifest = R"({
    "schema_version": 1,
    "profiles": [{
      "version_name": "2.738.266",
      "version_code": 3092,
      "elf_build_id": "5f0704edd9064f566ee3d6df2bd2fabbcc709f03",
      "status": "supported",
      "default_allowed": true,
      "allow_legacy_binary_patches": false,
      "allow_host_abi_bridges": true,
      "allow_host_constructor_replay": true,
      "user_game_settings_fullscreen_setter_rva": "0x4612345",
      "fmod_output_device_bridge": {
        "vtable_rva": "0x6d00040",
        "string_constructor_rva": "0x1d40000",
        "count_method_rva": "0x32d1000",
        "info_method_rva": "0x32d10a0",
        "current_method_rva": "0x32d1050",
        "select_method_rva": "0x32d0d04",
        "vtable_layout_version": 2
      },
      "reason": "issue 153 reproduction profile: armed without vr metadata"
    }]
  })";

  const std::string path =
      write_manifest("vr_profile_issue153.json", manifest);
  const auto result = compat::FindBuildProfile(
      path, "5f0704edd9064f566ee3d6df2bd2fabbcc709f03");
  std::remove(path.c_str());

  // The profile must resolve: fullscreen and output-device bridges would arm.
  ASSERT_TRUE(result);
  ASSERT_TRUE(result.profile.has_value());
  ASSERT_TRUE(result.profile->fmod_output_device_bridge.has_value());
  EXPECT_EQ(result.profile->fmod_output_device_bridge->vtable_layout_version,
            2u);
  ASSERT_TRUE(result.profile->user_game_settings_fullscreen_setter_rva
                  .has_value());
  // But it carries no VR debug-device bridge metadata.
  ASSERT_FALSE(result.profile->vr_debug_device_bridge.has_value());

  // Installing the VR device bridge against this profile must fail closed with
  // the exact message the reporter hit in the FATAL log line.
  RobloxVrDeviceBridge bridge;
  const Status status = bridge.Install(*result.profile);
  EXPECT_FALSE(status.ok());
  EXPECT_EQ(status.code(), StatusCode::kFailedPrecondition);
  EXPECT_EQ(status.message(),
            "experimental Roblox VR requires vr_debug_device_bridge metadata in "
            "the exact-build compatibility profile");
}

} // namespace
} // namespace mocktail::vr

namespace mocktail::vr {
TEST(VrPoseBridge, ConvertsRuntimePoseAndAsymmetricProjectionWithoutChangingReadiness) {
  std::array<std::uint8_t, internal::kStateCopySize> state;
  state.fill(0xa5);
  ScriptedPoseSample pose;
  pose.valid = true;
  pose.position[0] = 0.4f;
  pose.position[1] = 1.6f;
  pose.orientation[1] = std::sin(0.2f);
  pose.orientation[3] = std::cos(0.2f);
  for (int eye = 0; eye < 2; ++eye) {
    pose.eye_offset[eye][0] = eye ? 0.032f : -0.032f;
    const float fov[] = {-0.7f, 0.8f, 0.9f, -0.6f};
    std::copy_n(fov, 4, pose.eye_fov[eye]);
  }
  ASSERT_TRUE(internal::ApplyXrPose(state.data(), pose));
  EXPECT_EQ(state[0], 1);
  EXPECT_EQ(state[0x40], 0);
  EXPECT_EQ(state[internal::kStateReadyOffsetInCopy], 0xa5);
  float position[3], orientation[4], left[3], right[3], projection[4];
  std::memcpy(position, state.data()+4, 12);
  std::memcpy(orientation, state.data()+0x10, 16);
  std::memcpy(left, state.data()+0xf8, 12);
  std::memcpy(right, state.data()+0x104, 12);
  std::memcpy(projection, state.data()+0x110, 16);
  EXPECT_FLOAT_EQ(position[0], 0.4f);
  EXPECT_FLOAT_EQ(position[1], 1.6f);
  EXPECT_FLOAT_EQ(orientation[1], std::sin(0.2f));
  EXPECT_FLOAT_EQ(left[0], -0.032f);
  EXPECT_FLOAT_EQ(right[0], 0.032f);
  EXPECT_FLOAT_EQ(projection[0], std::tan(0.9f));  // up/down/left/right
  EXPECT_FLOAT_EQ(projection[1], std::tan(0.6f));
  EXPECT_FLOAT_EQ(projection[2], std::tan(0.7f));
  EXPECT_FLOAT_EQ(projection[3], std::tan(0.8f));
}
TEST(VrPoseBridge, InvalidTrackingAndNonfiniteValuesNeverBecomeValid) {
  std::array<std::uint8_t, internal::kStateCopySize> state{};
  state[0] = state[internal::kStateReadyOffsetInCopy] = 1;
  ScriptedPoseSample pose;
  EXPECT_FALSE(internal::ApplyXrPose(state.data(), pose));
  EXPECT_EQ(state[0], 0);
  EXPECT_EQ(state[internal::kStateReadyOffsetInCopy], 1);
  pose.valid = true;
  pose.position[2] = std::numeric_limits<float>::quiet_NaN();
  EXPECT_FALSE(internal::ApplyXrPose(state.data(), pose));
  EXPECT_EQ(state[0], 0);
  pose.position[2] = 0;
  pose.orientation[3] = 0;
  EXPECT_FALSE(internal::ApplyXrPose(state.data(), pose));
}
}  // namespace mocktail::vr

namespace mocktail::vr {
TEST(VrHandPoseBridge, ValidGripPosesFillBothHandRecordsInMetres) {
  std::array<std::uint8_t, internal::kStateCopySize> state;
  state.fill(0xa5);
  ScriptedPoseSample pose;
  pose.valid = true;
  pose.orientation[3] = 1.f;
  pose.hands[0].grip_valid = true;
  pose.hands[0].grip_position[0] = -0.25f;
  pose.hands[0].grip_position[1] = 1.0f;
  pose.hands[0].grip_orientation[1] = std::sin(0.3f);
  pose.hands[0].grip_orientation[3] = std::cos(0.3f);
  pose.hands[1].grip_valid = true;
  pose.hands[1].grip_position[0] = 0.25f;
  pose.hands[1].grip_orientation[3] = 1.f;
  ASSERT_TRUE(internal::ApplyXrPose(state.data(), pose));
  // Left hand record at copy+0x40 (UserCFrame index 1), right at +0x60 (2).
  EXPECT_EQ(state[internal::kLeftHandRecordOffset], 1);
  EXPECT_EQ(state[internal::kRightHandRecordOffset], 1);
  // The unused extra record (index 3) must stay invalid.
  EXPECT_EQ(state[internal::kExtraRecordOffset], 0);
  float left_pos[3], left_ori[4], right_pos[3];
  std::memcpy(left_pos, state.data() + internal::kLeftHandRecordOffset +
                            internal::kRecordPositionOffset, 12);
  std::memcpy(left_ori, state.data() + internal::kLeftHandRecordOffset +
                            internal::kRecordOrientationOffset, 16);
  std::memcpy(right_pos, state.data() + internal::kRightHandRecordOffset +
                             internal::kRecordPositionOffset, 12);
  // Unscaled (1.0f): guest's 0x37eacb8 applies 10/3 stud conversion.
  EXPECT_FLOAT_EQ(left_pos[0], -0.25f);
  EXPECT_FLOAT_EQ(left_pos[1], 1.0f);
  EXPECT_FLOAT_EQ(left_ori[1], std::sin(0.3f));
  EXPECT_FLOAT_EQ(left_ori[3], std::cos(0.3f));
  EXPECT_FLOAT_EQ(right_pos[0], 0.25f);
}

TEST(VrHandPoseBridge, ValidAimPosePreAppliesHandPitchWhileKeepingGripOrigin) {
  std::array<std::uint8_t, internal::kStateCopySize> state{};
  ScriptedPoseSample pose;
  pose.valid = true;
  pose.orientation[3] = 1.f;
  pose.hands[1].grip_valid = true;
  pose.hands[1].grip_position[0] = 0.25f;
  pose.hands[1].grip_position[1] = 1.1f;
  pose.hands[1].grip_position[2] = -0.4f;
  pose.hands[1].grip_orientation[0] = std::sin(0.18f);
  pose.hands[1].grip_orientation[3] = std::cos(0.18f);
  pose.hands[1].aim_valid = true;
  pose.hands[1].aim_position[2] = -0.5f;
  pose.hands[1].aim_orientation[0] = std::sin(-0.34f);
  pose.hands[1].aim_orientation[3] = std::cos(-0.34f);
  ASSERT_TRUE(internal::ApplyXrPose(state.data(), pose));

  float right_pos[3], right_ori[4];
  std::memcpy(right_pos, state.data() + internal::kRightHandRecordOffset +
                             internal::kRecordPositionOffset, 12);
  std::memcpy(right_ori, state.data() + internal::kRightHandRecordOffset +
                             internal::kRecordOrientationOffset, 16);
  EXPECT_FLOAT_EQ(right_pos[0], 0.25f);
  EXPECT_FLOAT_EQ(right_pos[1], 1.1f);
  EXPECT_FLOAT_EQ(right_pos[2], -0.4f);

  // Stored orientation contains total_pitch = 20 + offset (where offset defaults to -20, so total_pitch = 0).
  // Applying guest's native -20 deg pitch offset rotates by -20 deg relative to aim orientation.
  const pose::Quat stored{right_ori[0], right_ori[1], right_ori[2], right_ori[3]};
  EXPECT_NEAR(stored.x, pose.hands[1].aim_orientation[0], 1e-5f);
  EXPECT_NEAR(stored.y, 0.f, 1e-5f);
  EXPECT_NEAR(stored.z, 0.f, 1e-5f);
  EXPECT_NEAR(stored.w, pose.hands[1].aim_orientation[3], 1e-5f);
}

TEST(VrFloorPoseBridge, PublishesStagePoseInMetresAndClearsTrackingLoss) {
  std::array<std::uint8_t, internal::kStateCopySize> state{};
  state[internal::kStateReadyOffsetInCopy] = 1;
  ScriptedPoseSample pose;
  pose.valid = pose.floor_valid = true;
  pose.floor_position[1] = -1.7f;
  pose.floor_orientation[1] = std::sin(.2f);
  pose.floor_orientation[3] = std::cos(.2f);
  ASSERT_TRUE(internal::ApplyXrPose(state.data(), pose));
  EXPECT_EQ(state[internal::kExtraRecordOffset], 1);
  float height = 0;
  std::memcpy(&height, state.data() + internal::kExtraRecordOffset + 8, 4);
  EXPECT_FLOAT_EQ(height, -1.7f);
  EXPECT_EQ(state[internal::kStateReadyOffsetInCopy], 1);
  pose.floor_valid = false;
  ASSERT_TRUE(internal::ApplyXrPose(state.data(), pose));
  EXPECT_EQ(state[internal::kExtraRecordOffset], 0);
  EXPECT_EQ(state[internal::kHeadRecordOffset], 1);
  pose.floor_valid = true;
  pose.floor_position[1] = std::numeric_limits<float>::quiet_NaN();
  ASSERT_TRUE(internal::ApplyXrPose(state.data(), pose));
  EXPECT_EQ(state[internal::kExtraRecordOffset], 0);
}

TEST(VrHandPoseBridge, UntrackedOrNonFiniteHandsStayInvalidWithoutTouchingHead) {
  std::array<std::uint8_t, internal::kStateCopySize> state;
  state.fill(0);
  ScriptedPoseSample pose;
  pose.valid = true;
  pose.orientation[3] = 1.f;
  // Left hand untracked (grip_valid false), right hand has a NaN quaternion.
  pose.hands[0].grip_valid = false;
  pose.hands[1].grip_valid = true;
  pose.hands[1].grip_orientation[0] = std::numeric_limits<float>::quiet_NaN();
  ASSERT_TRUE(internal::ApplyXrPose(state.data(), pose));
  EXPECT_EQ(state[0], 1);  // head still applied
  EXPECT_EQ(state[internal::kLeftHandRecordOffset], 0);
  EXPECT_EQ(state[internal::kRightHandRecordOffset], 0);
  // A non-normalized quaternion must also be rejected.
  pose.hands[1].grip_orientation[0] = 0.f;
  pose.hands[1].grip_orientation[3] = 0.5f;
  ASSERT_TRUE(internal::ApplyXrPose(state.data(), pose));
  EXPECT_EQ(state[internal::kRightHandRecordOffset], 0);
}

TEST(VrHandPoseBridge, LosingTrackingClearsHandValidByteNotWholeRecord) {
  std::array<std::uint8_t, internal::kStateCopySize> state;
  state.fill(0);
  ScriptedPoseSample pose;
  pose.valid = true;
  pose.orientation[3] = 1.f;
  pose.hands[0].grip_valid = true;
  pose.hands[0].grip_orientation[3] = 1.f;
  ASSERT_TRUE(internal::ApplyXrPose(state.data(), pose));
  ASSERT_EQ(state[internal::kLeftHandRecordOffset], 1);
  // Tracking lost: valid byte clears so the guest reports untracked; the stale
  // pose bytes remain but are unreachable while valid==0 (no teleport to origin).
  pose.hands[0].grip_valid = false;
  ASSERT_TRUE(internal::ApplyXrPose(state.data(), pose));
  EXPECT_EQ(state[internal::kLeftHandRecordOffset], 0);
  float stale[3];
  std::memcpy(stale, state.data() + internal::kLeftHandRecordOffset +
                        internal::kRecordPositionOffset, 12);
  EXPECT_FLOAT_EQ(stale[0], 0.f);  // position was never written for this hand
}
}  // namespace mocktail::vr

namespace mocktail::vr {
TEST(VrNativeController, StateCopyPublishesChannelsAndHapticsWithoutChangingReadiness) {
  std::array<std::uint8_t, internal::kStateCopySize> state{};
  state[0x133] = 77;
  ScriptedPoseSample pose;
  pose.valid = pose.controllers_connected = true;
  pose.controller_channels[3] = .7f;
  pose.controller_channels[11] = -1.f;
  pose.controller_channels[24] = 1.f;
  ASSERT_TRUE(internal::ApplyXrPose(state.data(), pose));
  EXPECT_EQ(state[0x80], 1);
  EXPECT_EQ(state[0x132], 1);
  EXPECT_EQ(state[0x133], 77);
  float trigger, y, x;
  std::memcpy(&trigger, state.data() + 0x88 + 3*4, 4);
  std::memcpy(&y, state.data() + 0x88 + 11*4, 4);
  std::memcpy(&x, state.data() + 0x88 + 24*4, 4);
  EXPECT_FLOAT_EQ(trigger, .7f);
  EXPECT_FLOAT_EQ(y, -1.f);
  EXPECT_FLOAT_EQ(x, 1.f);
  pose.valid = false;
  EXPECT_FALSE(internal::ApplyXrPose(state.data(), pose));
  EXPECT_EQ(state[0x80], 0);
  EXPECT_EQ(state[0x132], 0);
  std::memcpy(&trigger, state.data() + 0x88 + 3*4, 4);
  EXPECT_FLOAT_EQ(trigger, 0);
}
TEST(VrAimPointer, CorrectsOnlyPointerAndAppliesTranslationScaleOnce) {
  float frame[12] = {1,0,0, 0,1,0, 0,0,1, 10,20,30};
  VrHandPose hand;
  hand.grip_valid = hand.aim_valid = true;
  hand.aim_position[0] = .3f;
  hand.aim_orientation[1] = std::sin(.3f);
  hand.aim_orientation[3] = std::cos(.3f);
  ASSERT_TRUE(internal::ApplyAimToWorldFrame(frame, hand, 2, 0));
  EXPECT_NEAR(frame[9], 12, 1e-5);
  EXPECT_FLOAT_EQ(frame[10], 20);
  EXPECT_NEAR(frame[0], std::cos(.6f), 1e-5);
  EXPECT_NEAR(frame[2], std::sin(.6f), 1e-5);
  EXPECT_FLOAT_EQ(hand.grip_orientation[3], 1);
}
TEST(VrAimPointer, CancelsNativeHandPitchWithoutChangingWorldOrigin) {
  const float a = -.3490658504f;
  float frame[12] = {1,0,0, 0,std::cos(a),-std::sin(a), 0,std::sin(a),std::cos(a), 10,20,30};
  VrHandPose hand;
  hand.grip_valid = hand.aim_valid = true;
  ASSERT_TRUE(internal::ApplyAimToWorldFrame(frame, hand, 1, -20));
  EXPECT_NEAR(frame[0], 1, 1e-5);
  EXPECT_NEAR(frame[5], 0, 1e-5);
  EXPECT_NEAR(frame[8], 1, 1e-5);
  EXPECT_FLOAT_EQ(frame[9], 10);
}
TEST(VrAimPointer, InvalidAimOrScaleKeepsOriginalFrame) {
  const std::array<float,12> original{1,0,0, 0,1,0, 0,0,1, 10,20,30};
  auto frame = original;
  VrHandPose hand;
  EXPECT_FALSE(internal::ApplyAimToWorldFrame(frame.data(), hand, 1, 0));
  EXPECT_EQ(frame, original);
  hand.grip_valid = hand.aim_valid = true;
  EXPECT_FALSE(internal::ApplyAimToWorldFrame(frame.data(), hand, -1, 0));
  hand.aim_orientation[0] = std::numeric_limits<float>::quiet_NaN();
  EXPECT_FALSE(internal::ApplyAimToWorldFrame(frame.data(), hand, 1, 0));
  EXPECT_EQ(frame, original);
}
}

namespace mocktail::vr {
namespace {

TEST(VrSupportedBuilds, NamesEveryVerifiedBuild) {
  EXPECT_EQ(DescribeSupportedVrBuilds(),
            "3222 (2.742.1059), 20836 (2.746.1266) and 22294 (2.748.1527)");
}

TEST(VrSupportedBuilds, InstallNamesTheBuildAndTheSupportedOnes) {
  compat::BuildProfile profile;
  profile.elf_build_id = "00112233445566778899aabbccddeeff00112233";
  profile.vr_debug_device_bridge = *FindRobloxVrDeviceProfile(
      "a67a91ef96c700c0730acd36a250c2f93cfafbc1");
  RobloxVrDeviceBridge bridge;
  const Status status = bridge.Install(profile);
  ASSERT_FALSE(status.ok());
  EXPECT_NE(status.message().find(profile.elf_build_id), std::string::npos);
  EXPECT_NE(status.message().find(DescribeSupportedVrBuilds()),
            std::string::npos);
}

}  // namespace
}  // namespace mocktail::vr

namespace mocktail::vr {
namespace {

VrHandPose HandWith(const pose::Quat& aim, const pose::Quat& grip) {
  VrHandPose hand;
  hand.aim_valid = hand.grip_valid = true;
  const float a[4] = {aim.x, aim.y, aim.z, aim.w};
  const float g[4] = {grip.x, grip.y, grip.z, grip.w};
  std::copy(a, a + 4, hand.aim_orientation);
  std::copy(g, g + 4, hand.grip_orientation);
  return hand;
}

pose::Quat Pitch(float degrees) {
  return pose::QuatFromAxisAngle({1.f, 0.f, 0.f}, degrees * pose::kPi / 180.f);
}

TEST(VrHandOrientation, CancelsTheEnginesStoredPitchNotAnAssumedOne) {
  const pose::Quat yaw = pose::QuatFromAxisAngle({0.f, 1.f, 0.f}, 0.7f);
  const VrHandPose hand = HandWith(yaw, pose::Quat{});
  const float offset = internal::GetHandPitchOffsetDeg();
  for (const float native : {20.f, 35.f, 0.f}) {
    const pose::Quat result =
        internal::ComputeHandRecordOrientation(hand, native);
    EXPECT_TRUE(pose::QuatSameRotation(
        result, pose::QuatMultiply(yaw, Pitch(native + offset)), 1e-4f))
        << native;
  }
  internal::NoteNativeHandPitchDeg(35);
  EXPECT_FLOAT_EQ(internal::NativeHandPitchDeg(), 35.f);
  internal::NoteNativeHandPitchDeg(100000);  // garbage is ignored
  EXPECT_FLOAT_EQ(internal::NativeHandPitchDeg(), 35.f);
}

TEST(VrHandOrientation, GripSourceKeepsTheGripRotation) {
  // ctest runs each test in its own process; the source is read once.
  setenv("MOCKTAIL_VR_HAND_POSE_SOURCE", "grip", 1);
  const pose::Quat grip = pose::QuatFromAxisAngle({0.f, 1.f, 0.f}, 1.2f);
  const pose::Quat aim = pose::QuatFromAxisAngle({0.f, 1.f, 0.f}, -0.4f);
  const pose::Quat result = internal::ComputeHandRecordOrientation(
      HandWith(aim, grip), 20.f);
  EXPECT_TRUE(pose::QuatSameRotation(
      result,
      pose::QuatMultiply(grip,
                         Pitch(20.f + internal::GetHandPitchOffsetDeg())),
      1e-4f));
  unsetenv("MOCKTAIL_VR_HAND_POSE_SOURCE");
}

}  // namespace
}  // namespace mocktail::vr

namespace mocktail::vr {
namespace {

TEST(VrPointerLayout, ReadsHandIndexAndHeadScaleAtTheBuildsOwnOffsets) {
  // Roblox moves these fields between builds; a fixed offset reads garbage.
  internal::VrBuildContract contract{};
  contract.pointer_hand_selector_offset = 0x108;
  contract.camera_head_scale_offset = 0x130;
  std::array<unsigned char, 0x200> service{}, camera{};
  const int hand = 2, stale_hand = 7;
  const float scale = 1.5f, stale_scale = 9.f;
  std::memcpy(service.data() + 0x108, &hand, 4);
  std::memcpy(service.data() + 0x118, &stale_hand, 4);
  std::memcpy(camera.data() + 0x130, &scale, 4);
  std::memcpy(camera.data() + 0x140, &stale_scale, 4);
  EXPECT_EQ(internal::ReadPointerHandIndex(service.data(), contract), 2);
  EXPECT_FLOAT_EQ(internal::ReadCameraHeadScale(camera.data(), contract),
                  1.5f);
}

}  // namespace
}  // namespace mocktail::vr

namespace mocktail::vr {
namespace {

TEST(VrSupportedBuilds, Build3222CarriesTheOffsetFindersValues) {
  // scripts/find_roblox_vr_offsets.py on the 2.742.1059 x86-64 libroblox.so.
  const auto* contract = internal::FindVrBuildContract(
      "a67a91ef96c700c0730acd36a250c2f93cfafbc1");
  ASSERT_NE(contract, nullptr);
  EXPECT_EQ(contract->device.vtable_rva, 0x7083a48u);
  EXPECT_EQ(contract->device.constructor_rva, 0x549c884u);
  EXPECT_EQ(contract->device.state_getter_rva, 0x549cc66u);
  EXPECT_EQ(contract->device.eye_getter_rva, 0x549cc56u);
  EXPECT_EQ(contract->device.eye_initializer_rva, 0x549cc88u);
  EXPECT_EQ(contract->device.emulator_flag_storage_rva, 0x74d1640u);
  EXPECT_EQ(contract->device.device_create_framebuffer_vtable_offset, 0x190u);
  EXPECT_EQ(contract->state_memcpy_rva, 0x6daad30u);
  EXPECT_EQ(contract->pointer_frame_rva, 0x4fd8cb0u);
  EXPECT_EQ(contract->workspace_getter_rva, 0x264bb76u);
  EXPECT_EQ(contract->camera_vtable_offset, 0x3a0u);
  EXPECT_EQ(contract->hand_pitch_storage_rva, 0x74cf430u);
  EXPECT_EQ(contract->haptic_sink_rva, 0x1e2fcf0u);
  EXPECT_EQ(contract->pointer_hand_selector_offset, 0x108u);
  EXPECT_EQ(contract->camera_head_scale_offset, 0x130u);
  EXPECT_EQ(contract->keep_haptics_flag_rva, 0x763fef8u);
  EXPECT_EQ(contract->vr_haptics_flag_rva, 0x74cf1e0u);
  EXPECT_EQ(contract->support_generic_haptics_flag_rva, 0x74cf458u);
  EXPECT_EQ(contract->fix_register_motors_flag_rva, 0x74cfa10u);
}

TEST(VrSupportedBuilds, Build20836CarriesTheOffsetFindersValues) {
  // scripts/find_roblox_vr_offsets.py on the 2.746.1266 x86-64 libroblox.so.
  const auto* contract = internal::FindVrBuildContract(
      "1f8b6cc6597d6ae49104d32f0a30c79d029f400d");
  ASSERT_NE(contract, nullptr);
  EXPECT_EQ(contract->device.vtable_rva, 0x6c33400u);
  EXPECT_EQ(contract->device.constructor_rva, 0x500d640u);
  EXPECT_EQ(contract->device.state_getter_rva, 0x500da22u);
  EXPECT_EQ(contract->device.eye_getter_rva, 0x500da12u);
  EXPECT_EQ(contract->device.eye_initializer_rva, 0x500da44u);
  EXPECT_EQ(contract->device.emulator_flag_storage_rva, 0x6ed0dc0u);
  EXPECT_EQ(contract->device.device_create_framebuffer_vtable_offset, 0x1b0u);
  EXPECT_EQ(contract->state_memcpy_rva, 0x695b0b0u);
  EXPECT_EQ(contract->pointer_frame_rva, 0x4b3db74u);
  EXPECT_EQ(contract->workspace_getter_rva, 0x21cc240u);
  EXPECT_EQ(contract->camera_vtable_offset, 0x3a0u);
  EXPECT_EQ(contract->hand_pitch_storage_rva, 0x6ed07a8u);
  EXPECT_EQ(contract->haptic_sink_rva, 0x1ac1df0u);
  EXPECT_EQ(contract->pointer_hand_selector_offset, 0x100u);
  EXPECT_EQ(contract->camera_head_scale_offset, 0x128u);
  // 2.746 dropped KeepHapticsOnMobileWhenGamepadConnected.
  EXPECT_EQ(contract->keep_haptics_flag_rva, 0u);
  EXPECT_EQ(contract->vr_haptics_flag_rva, 0x6ed0660u);
  EXPECT_EQ(contract->support_generic_haptics_flag_rva, 0x6ed07c0u);
  EXPECT_EQ(contract->fix_register_motors_flag_rva, 0x6ed0a60u);
  EXPECT_EQ(contract->eye_initializer_vtable_slot, 0xd0u);
}

TEST(VrSupportedBuilds, Build22294CarriesTheOffsetFindersValues) {
  // scripts/find_roblox_vr_offsets.py on the 2.748.1527 x86-64 libroblox.so.
  const auto* contract = internal::FindVrBuildContract(
      "00ce2627eafafafe6257fdf5a544879fa2da7424");
  ASSERT_NE(contract, nullptr);
  EXPECT_EQ(contract->device.vtable_rva, 0x6dac0f0u);
  EXPECT_EQ(contract->device.constructor_rva, 0x51c44f0u);
  EXPECT_EQ(contract->device.state_getter_rva, 0x51c48d2u);
  EXPECT_EQ(contract->device.eye_getter_rva, 0x51c48c2u);
  EXPECT_EQ(contract->device.eye_initializer_rva, 0x51c48f4u);
  EXPECT_EQ(contract->device.emulator_flag_storage_rva, 0x7061fd8u);
  EXPECT_EQ(contract->device.device_create_framebuffer_vtable_offset, 0x1b0u);
  EXPECT_EQ(contract->state_memcpy_rva, 0x6abfea0u);
  EXPECT_EQ(contract->pointer_frame_rva, 0x4cfccecu);
  EXPECT_EQ(contract->workspace_getter_rva, 0x21d9b14u);
  EXPECT_EQ(contract->camera_vtable_offset, 0x3a0u);
  EXPECT_EQ(contract->hand_pitch_storage_rva, 0x7061ab0u);
  EXPECT_EQ(contract->haptic_sink_rva, 0x1b293a0u);
  EXPECT_EQ(contract->pointer_hand_selector_offset, 0x100u);
  EXPECT_EQ(contract->camera_head_scale_offset, 0x128u);
  // 2.748 dropped SupportGenericHapticsOnVR and FixRegisterMotors too.
  EXPECT_EQ(contract->keep_haptics_flag_rva, 0u);
  EXPECT_EQ(contract->vr_haptics_flag_rva, 0x7061920u);
  EXPECT_EQ(contract->support_generic_haptics_flag_rva, 0u);
  EXPECT_EQ(contract->fix_register_motors_flag_rva, 0u);
  EXPECT_EQ(contract->eye_initializer_vtable_slot, 0xe8u);
}

TEST(VrSupportedBuilds, EveryBuildCarriesAllHapticFlags) {
  for (const auto& [id, keep, vr, generic, motors] :
       {std::tuple<const char*, std::uintptr_t, std::uintptr_t, std::uintptr_t,
                   std::uintptr_t>{"a67a91ef96c700c0730acd36a250c2f93cfafbc1",
                                   0x763fef8, 0x74cf1e0, 0x74cf458, 0x74cfa10},
        // 2.746 dropped KeepHapticsOnMobileWhenGamepadConnected.
        {"1f8b6cc6597d6ae49104d32f0a30c79d029f400d", 0, 0x6ed0660, 0x6ed07c0,
         0x6ed0a60},
        // 2.748 also dropped SupportGenericHapticsOnVR and FixRegisterMotors.
        {"00ce2627eafafafe6257fdf5a544879fa2da7424", 0, 0x7061920, 0, 0}}) {
    const auto* contract = internal::FindVrBuildContract(id);
    ASSERT_NE(contract, nullptr) << id;
    EXPECT_EQ(contract->keep_haptics_flag_rva, keep) << id;
    EXPECT_EQ(contract->vr_haptics_flag_rva, vr) << id;
    EXPECT_EQ(contract->support_generic_haptics_flag_rva, generic) << id;
    EXPECT_EQ(contract->fix_register_motors_flag_rva, motors) << id;
  }
}

// MOCKTAIL_TEST_VR_PAYLOADS names a payload store: <code>-<build id>/libroblox.so.
TEST(VrSupportedBuilds, ContractsMatchTheRealLibraries) {
  const char* root = std::getenv("MOCKTAIL_TEST_VR_PAYLOADS");
  if (root == nullptr || root[0] == '\0') {
    GTEST_SKIP() << "MOCKTAIL_TEST_VR_PAYLOADS is not set";
  }
  int checked = 0;
  for (const auto& [code_name, id] :
       {std::pair<const char*, const char*>{
            "3222", "a67a91ef96c700c0730acd36a250c2f93cfafbc1"},
        {"20836", "1f8b6cc6597d6ae49104d32f0a30c79d029f400d"},
        {"22294", "00ce2627eafafafe6257fdf5a544879fa2da7424"}}) {
    const std::string path =
        std::string(root) + "/" + code_name + "-" + id + "/libroblox.so";
    std::ifstream file(path, std::ios::binary);
    if (!file) continue;
    const std::vector<char> bytes((std::istreambuf_iterator<char>(file)),
                                  std::istreambuf_iterator<char>());
    const auto* contract = internal::FindVrBuildContract(id);
    ASSERT_NE(contract, nullptr) << id;
    // The first load segment maps file offset 0 at address 0, so a code RVA
    // is also its file offset.
    const auto code_at = [&](std::uintptr_t rva) {
      return reinterpret_cast<const std::uint8_t*>(bytes.data()) + rva;
    };
    const auto size_at = [&](std::uintptr_t rva) {
      return rva < bytes.size() ? bytes.size() - rva : 0;
    };
    const auto& device = contract->device;
    EXPECT_TRUE(internal::HasExpectedVrStateGetterContract(
        code_at(device.state_getter_rva), size_at(device.state_getter_rva),
        *contract))
        << code_name;
    EXPECT_TRUE(internal::HasExpectedVrEyeGetterContract(
        code_at(device.eye_getter_rva), size_at(device.eye_getter_rva)))
        << code_name;
    EXPECT_TRUE(internal::HasExpectedVrConstructorContract(
        code_at(device.constructor_rva), size_at(device.constructor_rva),
        device))
        << code_name;
    EXPECT_TRUE(internal::HasExpectedVrEyeInitializerContract(
        code_at(device.eye_initializer_rva),
        size_at(device.eye_initializer_rva), device))
        << code_name;
    EXPECT_TRUE(internal::HasExpectedVrPointerContract(
        code_at(contract->pointer_frame_rva),
        size_at(contract->pointer_frame_rva), *contract))
        << code_name;
    ++checked;
  }
  if (checked == 0) GTEST_SKIP() << "no payload found under " << root;
}

}  // namespace
}  // namespace mocktail::vr

extern "C" bool mocktail_vr_is_vr_app_build(const void*);

namespace mocktail::vr {
namespace {

// In a C++ member function pointer an odd address means a virtual call.
TEST(VrIsVrAppBuildHook, HasAnEvenAddress) {
  // volatile: the compiler otherwise assumes the low bit is clear.
  bool (*volatile hook)(const void*) = &mocktail_vr_is_vr_app_build;
  const auto address = reinterpret_cast<std::uintptr_t>(hook);
  EXPECT_EQ(address % 2, 0u) << std::hex << address;
}

}  // namespace
}  // namespace mocktail::vr

namespace mocktail::vr {
namespace {

// A fake image with a read-only segment for names and a writable one for
// flags. A Roblox fast flag keeps its value byte at +0 and its name at +8.
class VrNamedFastFlag : public testing::Test {
 protected:
  void SetUp() override {
    image_.fill(0);
    auto* header = reinterpret_cast<Elf64_Ehdr*>(image_.data());
    std::memcpy(header->e_ident, ELFMAG, SELFMAG);
    header->e_ident[EI_CLASS] = ELFCLASS64;
    header->e_phoff = sizeof(Elf64_Ehdr);
    header->e_phnum = 2;
    auto* segments =
        reinterpret_cast<Elf64_Phdr*>(image_.data() + sizeof(Elf64_Ehdr));
    segments[0] = Elf64_Phdr{PT_LOAD, PF_R, 0, 0, 0, 0x1000, 0x1000, 0x1000};
    segments[1] =
        Elf64_Phdr{PT_LOAD, PF_R | PF_W, 0, 0x1000, 0, 0x1000, 0x1000, 0x1000};
    std::memcpy(image_.data() + 0x800, "VRHaptics", 10);
    std::memcpy(image_.data() + 0x820, "OtherFlag", 10);
  }

  std::uintptr_t base() const {
    return reinterpret_cast<std::uintptr_t>(image_.data());
  }

  void SetName(std::uintptr_t rva, const void* name) {
    const auto address = reinterpret_cast<std::uintptr_t>(name);
    std::memcpy(image_.data() + rva + 8, &address, sizeof(address));
  }

  alignas(64) std::array<std::uint8_t, 0x2000> image_{};
};

TEST_F(VrNamedFastFlag, SetsTheFlagWhenItsNameMatches) {
  SetName(0x1000, image_.data() + 0x800);
  EXPECT_TRUE(internal::EnableNamedFastFlag(base(), 0x1000, "VRHaptics"));
  EXPECT_EQ(image_[0x1000], 1);
}

TEST_F(VrNamedFastFlag, LeavesAFlagWithAnotherNameAlone) {
  SetName(0x1100, image_.data() + 0x820);
  EXPECT_FALSE(internal::EnableNamedFastFlag(base(), 0x1100, "VRHaptics"));
  EXPECT_EQ(image_[0x1100], 0);
  SetName(0x1200, image_.data() + 0x800);
  EXPECT_FALSE(internal::EnableNamedFastFlag(base(), 0x1200, "VRHaptic"));
  EXPECT_EQ(image_[0x1200], 0);
}

TEST_F(VrNamedFastFlag, RejectsNamesAndFlagsOutsideTheImage) {
  static const char outside[] = "VRHaptics";
  SetName(0x1300, outside);
  EXPECT_FALSE(internal::EnableNamedFastFlag(base(), 0x1300, "VRHaptics"));
  EXPECT_EQ(image_[0x1300], 0);
  EXPECT_FALSE(internal::EnableNamedFastFlag(base(), 0, "VRHaptics"));
  EXPECT_FALSE(internal::EnableNamedFastFlag(base(), 0x900, "VRHaptics"));
  EXPECT_FALSE(internal::EnableNamedFastFlag(base(), 0x1ff8, "VRHaptics"));
}

}  // namespace
}  // namespace mocktail::vr

extern "C" void mocktail_vr_haptic_set_motor(void*, std::int32_t, std::int32_t,
                                             const void*);

namespace mocktail::vr {
namespace {

// The Android backend's motor slot as 3222 compiles it: the Gamepad1 and
// Small/Large dispatch, a shared_ptr copy, the reader call, the Large store.
std::vector<std::uint8_t> SharedTupleMotorSlot(std::int32_t reader_rel) {
  std::vector<std::uint8_t> code = {
      0x83, 0xfe, 0x0c, 0x0f, 0x85, 0x83, 0x00, 0x00, 0x00,  // cmp; jne
      0x83, 0xfa, 0x01, 0x74, 0x2a, 0x85, 0xd2, 0x75, 0x7a,  // cmp; je; test; jne
      0x48, 0x89, 0x45, 0xc8, 0x48, 0x89, 0x5d, 0xd0, 0x48, 0x85, 0xdb,
      0x74, 0x05, 0xf0, 0x48, 0xff, 0x43, 0x08,  // copy the shared_ptr
      0x4c, 0x8d, 0x7d, 0xc8, 0x4c, 0x89, 0xff, 0xe8};  // lea r15; mov rdi; call
  for (int shift = 0; shift < 32; shift += 8)
    code.push_back(static_cast<std::uint8_t>(reader_rel >> shift));
  for (const std::uint8_t byte : {0xf3, 0x41, 0x0f, 0x11, 0x46, 0x54})
    code.push_back(byte);
  return code;
}

TEST(VrSetMotorHook, FindsTheMotorIntensityReaderAfterTheGamepadDispatch) {
  std::vector<std::uint8_t> image(0x400, 0xcc);
  const auto slot = SharedTupleMotorSlot(-0x100);
  std::copy(slot.begin(), slot.end(), image.begin() + 0x200);
  const auto reader =
      internal::FindMotorIntensityReader(image.data(), image.size(), 0, image.size());
  EXPECT_EQ(reader.abi, internal::MotorIntensityAbi::kSharedTuple);
  // The call ends at 0x200 + 44 + 4; its target is 0x100 bytes before that.
  EXPECT_EQ(reader.rva, 0x200u + 48 - 0x100);
}

TEST(VrSetMotorHook, RejectsAReaderWithoutTheLargeStoreOrSeenTwice) {
  std::vector<std::uint8_t> image(0x400, 0xcc);
  auto slot = SharedTupleMotorSlot(-0x100);
  slot.back() = 0x50;  // the Small motor's field, not Large
  std::copy(slot.begin(), slot.end(), image.begin() + 0x100);
  EXPECT_EQ(internal::FindMotorIntensityReader(image.data(), image.size(), 0,
                                               image.size())
                .abi,
            internal::MotorIntensityAbi::kNone);
  slot = SharedTupleMotorSlot(-0x100);
  std::copy(slot.begin(), slot.end(), image.begin() + 0x100);
  std::copy(slot.begin(), slot.end(), image.begin() + 0x200);
  EXPECT_EQ(internal::FindMotorIntensityReader(image.data(), image.size(), 0,
                                               image.size())
                .abi,
            internal::MotorIntensityAbi::kNone);
}

TEST(VrSetMotorHook, FindsOnlyTheDescriptorRegisteredWithTheExactName) {
  std::vector<std::uint8_t> image(0x400, 0xcc);
  std::memcpy(image.data() + 0x300, "SetMotor", 9);
  std::memcpy(image.data() + 0x320, "SetMotors", 10);
  const auto registration = [&](std::size_t at, std::uintptr_t descriptor,
                                std::uintptr_t name) {
    const std::uint8_t lea_rdi[] = {0x48, 0x8d, 0x3d};
    const std::uint8_t lea_rdx[] = {0x48, 0x8d, 0x15};
    const auto descriptor_rel = static_cast<std::int32_t>(descriptor - (at + 7));
    const auto name_rel = static_cast<std::int32_t>(name - (at + 14));
    std::memcpy(image.data() + at, lea_rdi, 3);
    std::memcpy(image.data() + at + 3, &descriptor_rel, 4);
    std::memcpy(image.data() + at + 7, lea_rdx, 3);
    std::memcpy(image.data() + at + 10, &name_rel, 4);
  };
  registration(0x40, 0x380, 0x320);  // SetMotors: a different method
  EXPECT_EQ(internal::FindSetMotorDescriptor(image.data(), image.size(), 0, 0x300),
            0u);
  registration(0x80, 0x3a0, 0x300);
  EXPECT_EQ(internal::FindSetMotorDescriptor(image.data(), image.size(), 0, 0x300),
            0x3a0u);
  registration(0xc0, 0x3c0, 0x300);  // ambiguous
  EXPECT_EQ(internal::FindSetMotorDescriptor(image.data(), image.size(), 0, 0x300),
            0u);
}

TEST(VrSetMotorHook, PicksTheMethodSlotWithACodeAddressAndNoAdjust) {
  alignas(16) std::array<std::uint8_t, 0x200> image{};
  const auto base = reinterpret_cast<std::uintptr_t>(image.data());
  const auto put = [&](std::size_t offset, std::uintptr_t value) {
    std::memcpy(image.data() + offset, &value, sizeof(value));
  };
  static bool (*const below_0x100)(std::uintptr_t, std::uintptr_t) =
      [](std::uintptr_t, std::uintptr_t rva) { return rva < 0x100; };
  // 3222: +0x80 is empty, the method is at +0x88.
  put(0x88, base + 0x40);
  EXPECT_EQ(internal::SetMotorDescriptorSlot(base, 0, below_0x100), 0x88u);
  // 2998: the method is at +0x80 and +0x88 holds its zero adjust.
  image.fill(0);
  put(0x80, base + 0x40);
  EXPECT_EQ(internal::SetMotorDescriptorSlot(base, 0, below_0x100), 0x80u);
  // 20836: the descriptor grew by 0x20; +0x80 and +0x88 hold heap data.
  image.fill(0);
  put(0x80, 0x7f0000001000);
  put(0x88, 0x7f0000002000);
  put(0xa8, base + 0x40);
  EXPECT_EQ(internal::SetMotorDescriptorSlot(base, 0, below_0x100), 0xa8u);
  // A virtual (odd) pointer, an adjust, or data is not a method.
  image.fill(0);
  put(0x88, base + 0x41);
  EXPECT_EQ(internal::SetMotorDescriptorSlot(base, 0, below_0x100), 0u);
  put(0x88, base + 0x40);
  put(0x90, 8);
  EXPECT_EQ(internal::SetMotorDescriptorSlot(base, 0, below_0x100), 0u);
  put(0x90, 0);
  put(0x88, base + 0x180);
  EXPECT_EQ(internal::SetMotorDescriptorSlot(base, 0, below_0x100), 0u);
}

TEST(VrSetMotorHook, ForwardsNothingWithoutAnInstalledOriginal) {
  // Not installed: the hook must neither crash nor read the arguments.
  mocktail_vr_haptic_set_motor(nullptr, internal::kUserInputTypeGamepad1,
                               internal::kVibrationMotorLeftHand, nullptr);
}

// Pins what the scans find in the real libraries (see
// ContractsMatchTheRealLibraries for MOCKTAIL_TEST_VR_PAYLOADS).
TEST(VrSetMotorHook, FindsTheReaderAndDescriptorInTheRealLibraries) {
  const char* root = std::getenv("MOCKTAIL_TEST_VR_PAYLOADS");
  if (root == nullptr || root[0] == '\0') {
    GTEST_SKIP() << "MOCKTAIL_TEST_VR_PAYLOADS is not set";
  }
  struct Expected {
    const char* code_name;
    const char* id;
    std::uintptr_t reader;
    internal::MotorIntensityAbi abi;
    std::uintptr_t descriptor;
  };
  int checked = 0;
  for (const Expected& expected :
       {Expected{"3222", "a67a91ef96c700c0730acd36a250c2f93cfafbc1", 0x61cd6f2,
                 internal::MotorIntensityAbi::kSharedTuple, 0x759ac70},
        Expected{"20836", "1f8b6cc6597d6ae49104d32f0a30c79d029f400d", 0x5d6cadc,
                 internal::MotorIntensityAbi::kSharedTuple, 0x71949c0},
        Expected{"22294", "00ce2627eafafafe6257fdf5a544879fa2da7424", 0x5ecfe14,
                 internal::MotorIntensityAbi::kSharedTuple, 0x732a238}}) {
    const std::string path = std::string(root) + "/" + expected.code_name +
                             "-" + expected.id + "/libroblox.so";
    std::ifstream file(path, std::ios::binary);
    if (!file) continue;
    const std::vector<char> bytes((std::istreambuf_iterator<char>(file)),
                                  std::istreambuf_iterator<char>());
    const auto* image = reinterpret_cast<const std::uint8_t*>(bytes.data());
    // The first load segment maps file offset 0 at address 0.
    const auto* header = reinterpret_cast<const Elf64_Ehdr*>(image);
    const auto* text = reinterpret_cast<const Elf64_Phdr*>(image + header->e_phoff);
    while (text->p_type != PT_LOAD) ++text;
    ASSERT_EQ(text->p_vaddr, 0u);
    ASSERT_NE(text->p_flags & PF_X, 0u);
    const auto reader = internal::FindMotorIntensityReader(
        image, bytes.size(), 0, text->p_filesz);
    EXPECT_EQ(reader.rva, expected.reader) << expected.code_name;
    EXPECT_EQ(reader.abi, expected.abi) << expected.code_name;
    EXPECT_EQ(internal::FindSetMotorDescriptor(image, bytes.size(), 0,
                                               text->p_filesz),
              expected.descriptor)
        << expected.code_name;
    ++checked;
  }
  if (checked == 0) GTEST_SKIP() << "no payload found under " << root;
}

}  // namespace
}  // namespace mocktail::vr
