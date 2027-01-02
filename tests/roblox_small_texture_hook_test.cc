#include "runtime/roblox_small_texture_hook.h"

#include <gtest/gtest.h>

#include <array>
#include <cstring>

namespace mocktail {
namespace runtime {
namespace {

constexpr std::uintptr_t kBase = 0x10000;

// The start of the wanted-level function in Roblox 2.751.
const std::vector<std::uint8_t> kFunction = {
    0xB0, 0x0F, 0x83, 0xFE, 0x0E, 0x7F, 0x16, 0x80, 0x3D, 0x66, 0x32,
    0xD7, 0x04, 0x00, 0x74, 0x0E, 0x80, 0xBF, 0x60, 0x01, 0x00, 0x00,
    0x01, 0x75, 0x05, 0x85, 0xF6, 0x7E, 0x4E, 0xC3, 0x0F, 0xB7, 0x8F,
    0x63, 0x01, 0x00, 0x00, 0x0F, 0xB6, 0x87, 0x65, 0x01, 0x00, 0x00,
    0xC1, 0xE0, 0x10, 0x09, 0xC8, 0xB9, 0x00, 0xF0, 0x00, 0x00};
const std::vector<std::uint8_t> kAddsLevelBytes = {0x03, 0x84, 0x8B, 0x68,
                                                   0x01, 0x00, 0x00};

void Put(std::vector<std::uint8_t>* code, std::size_t at,
         const std::vector<std::uint8_t>& bytes) {
  std::memcpy(code->data() + at, bytes.data(), bytes.size());
}

std::vector<std::uint8_t> Code() {
  std::vector<std::uint8_t> code(0x2000, 0xCC);
  Put(&code, 0x700, kAddsLevelBytes);
  Put(&code, 0x800, kFunction);
  return code;
}

std::optional<std::uintptr_t> Locate(const std::vector<std::uint8_t>& code) {
  return LocateNightcapWantedMipFunction(
      {{kBase, code.data(), code.size(), true}}, nullptr);
}

std::array<std::uint8_t, 0x1B0> Texture(std::uint8_t kind, std::uint8_t levels,
                                        std::uint32_t full_bytes) {
  std::array<std::uint8_t, 0x1B0> texture{};
  texture[0x160] = kind;
  texture[0x164] = levels;
  std::memcpy(texture.data() + 0x168, &full_bytes, sizeof(full_bytes));
  return texture;
}

TEST(RobloxSmallTextureHookTest, LocatesTheFunction) {
  EXPECT_EQ(Locate(Code()), kBase + 0x800);
}

TEST(RobloxSmallTextureHookTest, RefusesUnfamiliarCode) {
  auto moved_field = Code();
  moved_field[0x800 + 0x12] = 0x68;
  EXPECT_FALSE(Locate(moved_field).has_value());

  auto moved_sizes = Code();
  moved_sizes[0x703] = 0x70;
  EXPECT_FALSE(Locate(moved_sizes).has_value());

  auto twice = Code();
  Put(&twice, 0x900, kFunction);
  EXPECT_FALSE(Locate(twice).has_value());
}

TEST(RobloxSmallTextureHookTest, RequestsFullSizeForAnUnreportedSmallTexture) {
  auto texture = Texture(1, 0xF3, kNightcapSmallTextureBytes);
  EXPECT_TRUE(RequestNightcapSmallTexture(texture.data()));
  EXPECT_EQ(texture[0x164], 0x03);
}

TEST(RobloxSmallTextureHookTest, LeavesOtherTexturesAlone) {
  const std::array<std::array<std::uint8_t, 0x1B0>, 6> others = {
      Texture(1, 0xF3, kNightcapSmallTextureBytes + 1),
      Texture(1, 0x23, 1024),
      Texture(1, 0xF0, 1024),
      Texture(1, 0xFF, 1024),
      Texture(0, 0xF3, 1024),                            // not streamed
      Texture(1, 0xF3, 0),
  };
  for (auto texture : others) {
    const auto before = texture;
    EXPECT_FALSE(RequestNightcapSmallTexture(texture.data()));
    EXPECT_EQ(texture, before);
  }
}

}  // namespace
}  // namespace runtime
}  // namespace mocktail
