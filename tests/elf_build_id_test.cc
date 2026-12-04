#include "compat/elf_build_id.h"

#include <elf.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace mocktail::compat {
namespace {

TEST(ElfBuildIdTest, ReadsBuildIdFromCurrentExecutable) {
  const BuildIdResult result = ReadElfBuildId("/proc/self/exe");

  ASSERT_TRUE(result) << result.error;
  EXPECT_TRUE(IsValidBuildId(result.build_id));
}

// Probation approvals need the runtime's SHA-1 build ID, and toolchains such
// as nixpkgs' do not emit one unless asked.
TEST(ElfBuildIdTest, RuntimeCarriesASha1BuildId) {
  const BuildIdResult result = ReadElfBuildId(NIGHTCAP_RUNTIME_BINARY);
  ASSERT_TRUE(result) << result.error;
  EXPECT_EQ(result.build_id.size(), 40u);
}

TEST(ElfBuildIdTest, RejectsNonElfInput) {
  const BuildIdResult result = ReadElfBuildId("/dev/null");

  EXPECT_FALSE(result);
  EXPECT_FALSE(result.error.empty());
}

TEST(ElfBuildIdTest, ValidatesHexEncoding) {
  EXPECT_TRUE(IsValidBuildId("50e1b0abd123350e"));
  EXPECT_TRUE(IsValidBuildId("D0CB1FA0DEB3D916"));
  EXPECT_FALSE(IsValidBuildId(""));
  EXPECT_FALSE(IsValidBuildId("not-a-build-id"));
  EXPECT_FALSE(IsValidBuildId("abc"));
}

// The runtime registers these for libroblox.so and librobloxwebrtc.so before
// either is loaded, so a damaged file must give nothing rather than crash.
std::string WriteCopy(const std::string& name, std::string bytes) {
  const std::string path = ::testing::TempDir() + name;
  std::ofstream(path, std::ios::binary) << bytes;
  return path;
}

std::string ReadSelf() {
  std::ifstream input("/proc/self/exe", std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(input), {});
}

TEST(ElfUndefinedImportsTest, ListsTheImportsOfTheCurrentExecutable) {
  const std::vector<std::string> imports =
      ReadElfUndefinedImports("/proc/self/exe");
  EXPECT_NE(std::find(imports.begin(), imports.end(), "_Znwm"), imports.end());
}

TEST(ElfUndefinedImportsTest, GivesNothingForDamagedFiles) {
  const std::string self = ReadSelf();
  ASSERT_GT(self.size(), sizeof(Elf64_Ehdr));
  std::string far_sections = self;
  const Elf64_Off far = self.size() * 4;
  std::memcpy(far_sections.data() + offsetof(Elf64_Ehdr, e_shoff), &far,
              sizeof(far));

  EXPECT_TRUE(ReadElfUndefinedImports("/dev/null").empty());
  EXPECT_TRUE(ReadElfUndefinedImports("/nonexistent/libnothing.so").empty());
  EXPECT_TRUE(
      ReadElfUndefinedImports(WriteCopy("garbage.so", "not an elf file"))
          .empty());
  EXPECT_TRUE(ReadElfUndefinedImports(
                  WriteCopy("truncated.so", self.substr(0, 4096)))
                  .empty());
  EXPECT_TRUE(ReadElfUndefinedImports(WriteCopy("far.so", far_sections)).empty());
}

}  // namespace
}  // namespace mocktail::compat
