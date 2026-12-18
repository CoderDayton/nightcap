#ifndef MOCKTAIL_VR_ROBLOX_VR_ADDRESS_RESOLVER_H_
#define MOCKTAIL_VR_ROBLOX_VR_ADDRESS_RESOLVER_H_

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace mocktail::vr::internal {

struct VrImageSegment {
  std::uintptr_t vaddr = 0;
  std::uintptr_t memsz = 0;
  std::uintptr_t filesz = 0;
  std::uint32_t flags = 0;
};

// Only bytes inside `loads` are ever read.
struct VrImageView {
  const std::uint8_t* bytes = nullptr;
  std::uintptr_t pointer_base = 0;
  std::vector<VrImageSegment> loads;
  std::vector<VrImageSegment> relro;
  std::uintptr_t eh_frame_hdr_rva = 0;
  std::size_t eh_frame_hdr_size = 0;
};

struct VrAddresses {
  std::uintptr_t vtable_rva = 0;
  std::uintptr_t constructor_rva = 0;
  std::uintptr_t state_getter_rva = 0;
  std::uintptr_t eye_getter_rva = 0;
  std::uintptr_t eye_initializer_rva = 0;
  std::uintptr_t emulator_flag_storage_rva = 0;
  std::uintptr_t device_create_framebuffer_vtable_offset = 0;
  std::uintptr_t state_memcpy_rva = 0;
  std::uintptr_t pointer_frame_rva = 0;
  std::uintptr_t workspace_getter_rva = 0;
  std::uintptr_t camera_vtable_offset = 0;
  std::uintptr_t hand_pitch_storage_rva = 0;
  std::uintptr_t haptic_sink_rva = 0;
  std::uintptr_t pointer_hand_selector_offset = 0;
  std::uintptr_t camera_head_scale_offset = 0;
  // 0 when the build has no unique VRHaptics flag; it is optional.
  std::uintptr_t vr_haptics_flag_rva = 0;
  // 0xd0 through 2.746, 0xe8 from 2.748.
  std::size_t eye_initializer_vtable_slot = 0xd0;
};

// A libroblox.so laid out by p_vaddr with its relocations applied, so VR is
// checked before Roblox loads; the copy is freed on destruction.
class VrFileImage {
 public:
  VrFileImage() = default;
  VrFileImage(const VrFileImage&) = delete;
  VrFileImage& operator=(const VrFileImage&) = delete;
  ~VrFileImage();

  std::string Load(const std::string& path);
  std::uintptr_t base() const {
    return reinterpret_cast<std::uintptr_t>(image_);
  }
  std::uint8_t* image() { return image_; }
  std::size_t size() const { return image_size_; }

 private:
  void Apply(std::uint64_t offset, std::uint64_t info, std::uint64_t addend);
  std::string Relocate(const std::uint8_t* phdrs, std::size_t count);
  std::string DecodeAps2(std::uint64_t at, std::uint64_t size);

  std::uint8_t* image_ = nullptr;
  std::size_t image_size_ = 0;
};

std::string MakeLoadedVrImageView(std::uintptr_t image_base, VrImageView* view);

// Returns an empty string, or the step that failed.
std::string ResolveVrAddresses(const VrImageView& view, VrAddresses* out);

bool IsVrImageRange(const VrImageView& view, std::uintptr_t rva,
                    std::size_t size, std::uint32_t flags);
bool IsVrRelroRange(const VrImageView& view, std::uintptr_t rva,
                    std::size_t size);

}

#endif
