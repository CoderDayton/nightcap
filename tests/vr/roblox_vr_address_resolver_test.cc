// Launch-time DebugDeviceVR address resolution. The real-library tests run
// only with MOCKTAIL_TEST_VR_PAYLOADS set to a payload store holding
// <code>-<build id>/libroblox.so; they never execute guest code.
#include <elf.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

#include "compat/build_profile.h"
#include "mocktail/vr/roblox_vr_device_bridge.h"
#include "vr/roblox_vr_address_resolver.h"
#include "vr/roblox_vr_device_bridge_internal.h"

namespace mocktail::vr::internal {
namespace {
compat::BuildProfile ArmedProfile() {
  compat::BuildProfile profile{};
  profile.elf_build_id = "00112233445566778899aabbccddeeff00112233";
  profile.allow_host_abi_bridges = true;
  return profile;
}

// A minimal relocated image: code with one ret-only function covered by
// .eh_frame_hdr, a writable segment and RELRO, but no DebugDeviceVR.
struct alignas(4096) SyntheticImage {
  std::array<std::uint8_t, 0x3000> bytes{};

  SyntheticImage() {
    Elf64_Ehdr header{};
    std::memcpy(header.e_ident, ELFMAG, SELFMAG);
    header.e_ident[EI_CLASS] = ELFCLASS64;
    header.e_machine = EM_X86_64;
    header.e_phoff = sizeof(Elf64_Ehdr);
    header.e_phentsize = sizeof(Elf64_Phdr);
    const std::array<Elf64_Phdr, 4> phdrs = {{
        {PT_LOAD, PF_R | PF_X, 0, 0, 0, 0x2000, 0x2000, 0x1000},
        {PT_LOAD, PF_R | PF_W, 0x2000, 0x2000, 0x2000, 0x1000, 0x1000, 0x1000},
        {PT_GNU_RELRO, PF_R, 0x2000, 0x2000, 0x2000, 0x800, 0x800, 1},
        {PT_GNU_EH_FRAME, PF_R, 0x100, 0x100, 0x100, 0x14, 0x14, 4},
    }};
    header.e_phnum = phdrs.size();
    std::memcpy(bytes.data(), &header, sizeof(header));
    std::memcpy(bytes.data() + header.e_phoff, phdrs.data(), sizeof(phdrs));
    const std::uint8_t hdr[] = {1, 0x1b, 0x03, 0x3b};
    std::memcpy(bytes.data() + 0x100, hdr, sizeof(hdr));
    const std::uint32_t count = 1;
    const std::int32_t function = 0x1000 - 0x100, fde = 0x200 - 0x100;
    std::memcpy(bytes.data() + 0x108, &count, 4);
    std::memcpy(bytes.data() + 0x10c, &function, 4);
    std::memcpy(bytes.data() + 0x110, &fde, 4);
    bytes[0x1000] = 0xc3;
    std::fill(bytes.begin() + 0x1001, bytes.begin() + 0x2000, 0xcc);
  }
  std::uintptr_t base() const {
    return reinterpret_cast<std::uintptr_t>(bytes.data());
  }
};

TEST(VrAddressResolver, MissingRttiNameLeavesVrOff) {
  SyntheticImage image;
  VrImageView view;
  ASSERT_EQ(MakeLoadedVrImageView(image.base(), &view), "");
  VrAddresses addresses;
  const std::string error = ResolveVrAddresses(view, &addresses);
  EXPECT_NE(error.find("N3RBX8Graphics13DebugDeviceVRE"), std::string::npos)
      << error;

  RobloxVrDeviceBridge bridge;
  ASSERT_TRUE(bridge.Install(ArmedProfile()).ok());
  const Status status = NotifyRobloxVrImageLoaded(image.base());
  EXPECT_EQ(status.code(), StatusCode::kUnsupported) << status.message();
  EXPECT_NE(status.message().find("resolve"), std::string::npos);
  EXPECT_FALSE(bridge.active());
}

TEST(VrAddressResolver, ValidatorMismatchIsReportedByName) {
  SyntheticImage image;
  VrImageView view;
  ASSERT_EQ(MakeLoadedVrImageView(image.base(), &view), "");
  VrAddresses addresses;
  addresses.vtable_rva = 0x2000;
  addresses.eye_initializer_vtable_slot = 0xe8;
  addresses.constructor_rva = 0x2100;  // data, not code
  EXPECT_EQ(ValidateVrAddresses(view, addresses),
            "constructor is not in executable memory");
  addresses.constructor_rva = 0x1000;
  EXPECT_EQ(ValidateVrAddresses(view, addresses),
            "a fast flag is not in writable memory");
  addresses.vtable_rva = 0x2800;  // writable but outside RELRO
  EXPECT_EQ(ValidateVrAddresses(view, addresses),
            "DebugDeviceVR vtable is not inside RELRO");
}

TEST(VrAddressResolver, PreflightRejectsANonElfFile) {
  const Status status = CheckRobloxVrSupport("/proc/self/status");
  EXPECT_EQ(status.code(), StatusCode::kUnsupported);
  const Status missing = CheckRobloxVrSupport("/nonexistent/libroblox.so");
  EXPECT_EQ(missing.code(), StatusCode::kUnsupported);
  EXPECT_NE(missing.message().find("cannot open"), std::string::npos)
      << missing.message();
}

TEST(VrAddressResolver, RejectsAnUnsortedFunctionTable) {
  SyntheticImage image;
  const std::uint32_t count = 2;
  const std::int32_t second = 0x0f00 - 0x10;  // starts before the first
  std::memcpy(image.bytes.data() + 0x108, &count, 4);
  std::memcpy(image.bytes.data() + 0x114, &second, 4);
  VrImageView view;
  ASSERT_EQ(MakeLoadedVrImageView(image.base(), &view), "");
  view.eh_frame_hdr_size = 0x1c;
  VrAddresses addresses;
  EXPECT_EQ(ResolveVrAddresses(view, &addresses),
            ".eh_frame_hdr table is not sorted");
}

struct Payload {
  std::string name;
  std::string path;
};

std::vector<Payload> Payloads(const char* root) {
  std::vector<Payload> payloads;
  std::error_code error;
  for (const auto& entry : std::filesystem::directory_iterator(root, error)) {
    const auto library = entry.path() / "libroblox.so";
    if (entry.is_directory(error) && std::filesystem::exists(library, error)) {
      payloads.push_back({entry.path().filename().string(), library.string()});
    }
  }
  std::sort(payloads.begin(), payloads.end(),
            [](const Payload& a, const Payload& b) { return a.name < b.name; });
  return payloads;
}

void ExpectAddresses24086(const VrAddresses& a) {
  EXPECT_EQ(a.vtable_rva, 0x6ea6d48u);
  EXPECT_EQ(a.constructor_rva, 0x520900au);
  EXPECT_EQ(a.state_getter_rva, 0x52093ecu);
  EXPECT_EQ(a.eye_getter_rva, 0x52093dcu);
  EXPECT_EQ(a.eye_initializer_rva, 0x520940eu);
  EXPECT_EQ(a.eye_initializer_vtable_slot, 0xe8u);
  EXPECT_EQ(a.emulator_flag_storage_rva, 0x7164320u);
  EXPECT_EQ(a.device_create_framebuffer_vtable_offset, 0x1c0u);
  EXPECT_EQ(a.state_memcpy_rva, 0x6bb1ee0u);
  EXPECT_EQ(a.pointer_frame_rva, 0x4d8081cu);
  EXPECT_EQ(a.workspace_getter_rva, 0x221c4e6u);
  EXPECT_EQ(a.camera_vtable_offset, 0x3a0u);
  EXPECT_EQ(a.hand_pitch_storage_rva, 0x7163e40u);
  EXPECT_EQ(a.haptic_sink_rva, 0x1b55d10u);
  EXPECT_EQ(a.pointer_hand_selector_offset, 0x100u);
  EXPECT_EQ(a.camera_head_scale_offset, 0x128u);
  EXPECT_EQ(a.vr_haptics_flag_rva, 0x7163c98u);
}

TEST(VrAddressResolver, ResolvesAndValidatesEveryRealLibrary) {
  const char* root = std::getenv("MOCKTAIL_TEST_VR_PAYLOADS");
  if (root == nullptr || root[0] == '\0') {
    GTEST_SKIP() << "MOCKTAIL_TEST_VR_PAYLOADS is not set";
  }
  const std::vector<Payload> payloads = Payloads(root);
  if (payloads.empty()) GTEST_SKIP() << "no payload found under " << root;
  bool saw_24086 = false;
  for (const Payload& payload : payloads) {
    SCOPED_TRACE(payload.name);
    VrFileImage library;
    ASSERT_EQ(library.Load(payload.path), "");
    VrImageView view;
    ASSERT_EQ(MakeLoadedVrImageView(library.base(), &view), "");
    VrAddresses addresses;
    const auto started = std::chrono::steady_clock::now();
    const std::string resolve_error = ResolveVrAddresses(view, &addresses);
    const double resolve_ms = std::chrono::duration<double, std::milli>(
                                  std::chrono::steady_clock::now() - started)
                                  .count();
    ASSERT_EQ(resolve_error, "");
    EXPECT_EQ(ValidateVrAddresses(view, addresses), "");
    std::printf("[ payload  ] %s resolved in %.1f ms: vtable=0x%lx ctor=0x%lx "
                "state=0x%lx eye=0x%lx init=0x%lx@0x%zx fb=0x%lx "
                "memcpy=0x%lx pointer=0x%lx workspace=0x%lx camera=0x%lx "
                "pitch=0x%lx haptic=0x%lx selector=0x%lx head_scale=0x%lx "
                "emulator=0x%lx vrhaptics=0x%lx\n",
                payload.name.c_str(), resolve_ms,
                static_cast<unsigned long>(addresses.vtable_rva),
                static_cast<unsigned long>(addresses.constructor_rva),
                static_cast<unsigned long>(addresses.state_getter_rva),
                static_cast<unsigned long>(addresses.eye_getter_rva),
                static_cast<unsigned long>(addresses.eye_initializer_rva),
                addresses.eye_initializer_vtable_slot,
                static_cast<unsigned long>(
                    addresses.device_create_framebuffer_vtable_offset),
                static_cast<unsigned long>(addresses.state_memcpy_rva),
                static_cast<unsigned long>(addresses.pointer_frame_rva),
                static_cast<unsigned long>(addresses.workspace_getter_rva),
                static_cast<unsigned long>(addresses.camera_vtable_offset),
                static_cast<unsigned long>(addresses.hand_pitch_storage_rva),
                static_cast<unsigned long>(addresses.haptic_sink_rva),
                static_cast<unsigned long>(
                    addresses.pointer_hand_selector_offset),
                static_cast<unsigned long>(addresses.camera_head_scale_offset),
                static_cast<unsigned long>(addresses.emulator_flag_storage_rva),
                static_cast<unsigned long>(addresses.vr_haptics_flag_rva));
    if (payload.name.rfind("24086-", 0) == 0) {
      saw_24086 = true;
      ExpectAddresses24086(addresses);
    }
    EXPECT_TRUE(CheckRobloxVrSupport(payload.path).ok());
  }
  if (!saw_24086) std::printf("[ payload  ] no 24086 payload under %s\n", root);
}

// The resolver still finds a state getter whose epilogue changed, but the
// exact-bytes validator rejects it, so activation leaves VR off.
TEST(VrAddressResolver, ValidatorMismatchInARealLibraryLeavesVrOff) {
  const char* root = std::getenv("MOCKTAIL_TEST_VR_PAYLOADS");
  if (root == nullptr || root[0] == '\0') {
    GTEST_SKIP() << "MOCKTAIL_TEST_VR_PAYLOADS is not set";
  }
  const std::vector<Payload> payloads = Payloads(root);
  if (payloads.empty()) GTEST_SKIP() << "no payload found under " << root;
  VrFileImage library;
  ASSERT_EQ(library.Load(payloads.back().path), "");
  VrImageView view;
  ASSERT_EQ(MakeLoadedVrImageView(library.base(), &view), "");
  VrAddresses addresses;
  ASSERT_EQ(ResolveVrAddresses(view, &addresses), "");
  library.image()[addresses.state_getter_rva + 23] ^= 0xff;

  RobloxVrDeviceBridge bridge;
  ASSERT_TRUE(bridge.Install(ArmedProfile()).ok());
  const Status status = bridge.Activate(library.base());
  EXPECT_EQ(status.code(), StatusCode::kUnsupported);
  EXPECT_NE(status.message().find("state getter contract mismatch"),
            std::string::npos)
      << status.message();
  EXPECT_FALSE(bridge.active());
}

}  // namespace
}  // namespace mocktail::vr::internal
