#include "runtime/roblox_mouse_behavior_query.h"

#include <gtest/gtest.h>
#include <sys/mman.h>
#include <unistd.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <optional>
#include <vector>

namespace {

using mocktail::runtime::FindLockCenterCompare;
using mocktail::runtime::FindMouseBehaviorRead;
using mocktail::runtime::LocateMouseBehaviorOffsets;
using mocktail::runtime::LocateMouseBehaviorRead;
using mocktail::runtime::MouseBehaviorRead;
using mocktail::runtime::ReadMouseBehavior;

const std::vector<std::uint8_t> kInlinedQuery = {
    0x48, 0x8b, 0x83, 0x10, 0x0a, 0x00, 0x00,
    0x83, 0xb8, 0x88, 0x00, 0x00, 0x00, 0x01,
    0x0f, 0x94, 0xc3,
    0x5b, 0x5d, 0xc3};

const std::vector<std::uint8_t> kHelperQuery = {
    0x49, 0x8b, 0x86, 0xf0, 0x09, 0x00, 0x00,
    0x44, 0x8b, 0xb0, 0x88, 0x00, 0x00, 0x00,
    0xbe, 0x01, 0x00, 0x00, 0x00,
    0x41, 0x83, 0xfe, 0x01,
    0x0f, 0x94, 0xc0,
    0x5b, 0x5d, 0xc3};

// Roblox 2.749 (24086), nativeGetMainWindowIsMouseLockedCenter and the helper
// it calls, byte for byte.
const std::vector<std::uint8_t> kExport2749 = {
    0x55, 0x48, 0x89, 0xe5, 0x53, 0x48, 0x83, 0xec, 0x28, 0x48, 0x8b, 0x1d,
    0xdf, 0x1a, 0x44, 0x04, 0x48, 0x8b, 0x03, 0x48, 0x89, 0x45, 0xf0, 0xbf,
    0x04, 0x00, 0x00, 0x00, 0xe8, 0xd0, 0xae, 0x42, 0xff, 0x48, 0x89, 0xc7,
    0xe8, 0xb6, 0xbb, 0x27, 0x03, 0x48, 0x8b, 0x0b, 0x48, 0x3b, 0x4d, 0xf0,
    0x75, 0x07, 0x48, 0x83, 0xc4, 0x28, 0x5b, 0x5d, 0xc3, 0xe8, 0xa1, 0xc4,
    0xef, 0x03};
const std::vector<std::uint8_t> kHelper2749 = {
    0x55, 0x48, 0x89, 0xe5, 0x41, 0x56, 0x53, 0x49, 0x89, 0xfe, 0x48, 0x8d,
    0x5f, 0x50, 0xbe, 0x01, 0x00, 0x00, 0x00, 0x48, 0x89, 0xdf, 0xe8, 0x65,
    0xef, 0xd0, 0xfc, 0x49, 0x8b, 0x86, 0x08, 0x13, 0x00, 0x00, 0x44, 0x8b,
    0xb0, 0x90, 0x00, 0x00, 0x00, 0xbe, 0x01, 0x00, 0x00, 0x00, 0x48, 0x89,
    0xdf, 0xe8, 0x6a, 0xf0, 0xd0, 0xfc, 0x41, 0x83, 0xfe, 0x01, 0x0f, 0x94,
    0xc0, 0x5b, 0x41, 0x5e, 0x5d, 0xc3};

void PointCall(std::vector<std::uint8_t>* code, std::size_t call,
               std::size_t target) {
  const auto value =
      static_cast<std::int32_t>(target) - static_cast<std::int32_t>(call + 5);
  std::memcpy(code->data() + call + 1, &value, sizeof(value));
}

// `mov edi, 4; call getter; mov rdi, rax; call helper`, then the getter.
std::vector<std::uint8_t> ExportCallingHelper(std::size_t* getter) {
  std::vector<std::uint8_t> code = {
      0xbf, 0x04, 0x00, 0x00, 0x00,
      0xe8, 0x00, 0x00, 0x00, 0x00,
      0x48, 0x89, 0xc7,
      0xe8, 0x00, 0x00, 0x00, 0x00,
      0x5b, 0x5d, 0xc3};
  *getter = code.size();
  code.insert(code.end(), {0x31, 0xc0, 0x5d, 0xc3});
  PointCall(&code, 5, *getter);
  return code;
}

TEST(RobloxMouseBehaviorQueryTest, FindsTheCompareAgainstAMemoryOperand) {
  EXPECT_EQ(FindLockCenterCompare(kInlinedQuery.data(), kInlinedQuery.size()),
            std::optional<std::size_t>(13));
}

TEST(RobloxMouseBehaviorQueryTest, FindsTheCompareAgainstARegister) {
  EXPECT_EQ(FindLockCenterCompare(kHelperQuery.data(), kHelperQuery.size()),
            std::optional<std::size_t>(22));
}

TEST(RobloxMouseBehaviorQueryTest, IgnoresAOneThatIsNotACompare) {
  const std::vector<std::uint8_t> code = {0xbe, 0x01, 0x0f, 0x94, 0xc0, 0xc3};
  EXPECT_EQ(FindLockCenterCompare(code.data(), code.size()), std::nullopt);
}

TEST(RobloxMouseBehaviorQueryTest, ReadsTheOffsetsOfAnInlinedCompare) {
  const std::uint8_t* end = kInlinedQuery.data() + kInlinedQuery.size();
  const auto offsets = LocateMouseBehaviorOffsets(
      const_cast<std::uint8_t*>(kInlinedQuery.data()), kInlinedQuery.data(),
      end);
  ASSERT_TRUE(offsets.has_value());
  EXPECT_EQ(offsets->window, 0xa10);
  EXPECT_EQ(offsets->behavior, 0x88);
}

TEST(RobloxMouseBehaviorQueryTest, ReadsTheOffsetsOfAValueComparedInARegister) {
  const std::uint8_t* end = kHelperQuery.data() + kHelperQuery.size();
  const auto offsets = LocateMouseBehaviorOffsets(
      const_cast<std::uint8_t*>(kHelperQuery.data()), kHelperQuery.data(), end);
  ASSERT_TRUE(offsets.has_value());
  EXPECT_EQ(offsets->window, 0x9f0);
  EXPECT_EQ(offsets->behavior, 0x88);
}

TEST(RobloxMouseBehaviorQueryTest, RejectsALoadIntoAnotherRegisterThanTheCompare) {
  std::vector<std::uint8_t> code = kHelperQuery;
  code[8] = 0xb8;  // mov r15d, [rax+0x88]; the compare still reads r14d.
  const std::uint8_t* end = code.data() + code.size();
  EXPECT_EQ(LocateMouseBehaviorOffsets(code.data(), code.data(), end),
            std::nullopt);
}

TEST(RobloxMouseBehaviorQueryTest, FollowsTheExportIntoTheHelperAndFindsTheGetter) {
  std::size_t getter = 0;
  std::vector<std::uint8_t> code = ExportCallingHelper(&getter);
  const std::size_t helper = code.size();
  code.insert(code.end(), kHelperQuery.begin(), kHelperQuery.end());
  PointCall(&code, 13, helper);
  const std::uint8_t* end = code.data() + code.size();

  const auto read = LocateMouseBehaviorRead(code.data(), code.data(), end);
  ASSERT_TRUE(read.has_value());
  EXPECT_EQ(reinterpret_cast<const std::uint8_t*>(read->getter),
            code.data() + getter);
  EXPECT_EQ(read->argument, 4);
  EXPECT_EQ(read->offsets.window, 0x9f0);
  EXPECT_EQ(read->offsets.behavior, 0x88);
}

TEST(RobloxMouseBehaviorQueryTest, DecodesRoblox2749) {
  std::vector<std::uint8_t> code = kExport2749;
  const std::size_t getter = code.size();
  code.insert(code.end(), {0x31, 0xc0, 0x5d, 0xc3});
  const std::size_t helper = code.size();
  code.insert(code.end(), kHelper2749.begin(), kHelper2749.end());
  PointCall(&code, 28, getter);
  PointCall(&code, 36, helper);
  const std::uint8_t* end = code.data() + code.size();

  const auto read = LocateMouseBehaviorRead(code.data(), code.data(), end);
  ASSERT_TRUE(read.has_value());
  EXPECT_EQ(reinterpret_cast<const std::uint8_t*>(read->getter),
            code.data() + getter);
  EXPECT_EQ(read->argument, 4);
  EXPECT_EQ(read->offsets.window, 0x1308);
  EXPECT_EQ(read->offsets.behavior, 0x90);
}

// `call helper` first, then `mov edi, 4; call f`: f's result never reaches the
// helper, so it is not the getter.
TEST(RobloxMouseBehaviorQueryTest, IgnoresACallAfterTheHelper) {
  std::vector<std::uint8_t> code = {
      0xe8, 0x00, 0x00, 0x00, 0x00,
      0xbf, 0x04, 0x00, 0x00, 0x00,
      0xe8, 0x00, 0x00, 0x00, 0x00,
      0x5b, 0x5d, 0xc3};
  const std::size_t other = code.size();
  code.insert(code.end(), {0x31, 0xc0, 0x5d, 0xc3});
  const std::size_t helper = code.size();
  code.insert(code.end(), kHelperQuery.begin(), kHelperQuery.end());
  PointCall(&code, 0, helper);
  PointCall(&code, 10, other);
  const std::uint8_t* end = code.data() + code.size();
  EXPECT_TRUE(LocateMouseBehaviorOffsets(code.data(), code.data(), end));
  EXPECT_EQ(LocateMouseBehaviorRead(code.data(), code.data(), end), std::nullopt);
}

TEST(RobloxMouseBehaviorQueryTest, RejectsAnImmediateMovedIntoR15) {
  std::size_t getter = 0;
  std::vector<std::uint8_t> code = ExportCallingHelper(&getter);
  code.insert(code.begin(), 0x41);  // mov r15d, 4: not the getter's argument.
  ++getter;
  const std::size_t helper = code.size();
  code.insert(code.end(), kHelperQuery.begin(), kHelperQuery.end());
  PointCall(&code, 6, getter);
  PointCall(&code, 14, helper);
  const std::uint8_t* end = code.data() + code.size();
  EXPECT_TRUE(LocateMouseBehaviorOffsets(code.data(), code.data(), end));
  EXPECT_EQ(LocateMouseBehaviorRead(code.data(), code.data(), end), std::nullopt);
}

TEST(RobloxMouseBehaviorQueryTest, TakesTheGetterNearestTheHelper) {
  std::size_t getter = 0;
  std::vector<std::uint8_t> code = ExportCallingHelper(&getter);
  // An unrelated `mov edi, 7; call f` ahead of the real getter call.
  code.insert(code.begin(), {0xbf, 0x07, 0x00, 0x00, 0x00,
                             0xe8, 0x00, 0x00, 0x00, 0x00});
  getter += 10;
  const std::size_t other = code.size();
  code.insert(code.end(), {0x31, 0xc0, 0x5d, 0xc3});
  const std::size_t helper = code.size();
  code.insert(code.end(), kHelperQuery.begin(), kHelperQuery.end());
  PointCall(&code, 5, other);
  PointCall(&code, 15, getter);
  PointCall(&code, 23, helper);
  const std::uint8_t* end = code.data() + code.size();
  const auto read = LocateMouseBehaviorRead(code.data(), code.data(), end);
  ASSERT_TRUE(read.has_value());
  EXPECT_EQ(read->argument, 4);
  EXPECT_EQ(reinterpret_cast<const std::uint8_t*>(read->getter), code.data() + getter);
}

TEST(RobloxMouseBehaviorQueryTest, ReadsPastAReturnInsideACallTarget) {
  // Roblox 2.746: the first call's offset contains 5d c3.
  std::vector<std::uint8_t> code = {
      0x55, 0x48, 0x89, 0xe5, 0x41, 0x56, 0x53, 0x49, 0x89, 0xfe,
      0x48, 0x8d, 0x5f, 0x50, 0xbe, 0x01, 0x00, 0x00, 0x00,
      0x48, 0x89, 0xdf, 0xe8, 0xc5, 0x5d, 0xc3, 0xfc,
      0x49, 0x8b, 0x86, 0xb8, 0x10, 0x00, 0x00,
      0x44, 0x8b, 0xb0, 0x88, 0x00, 0x00, 0x00,
      0xbe, 0x01, 0x00, 0x00, 0x00,
      0x48, 0x89, 0xdf, 0xe8, 0xca, 0x5e, 0xc3, 0xfc,
      0x41, 0x83, 0xfe, 0x01, 0x0f, 0x94, 0xc0,
      0x5b, 0x41, 0x5e, 0x5d, 0xc3};
  const std::uint8_t* end = code.data() + code.size();
  const auto offsets = LocateMouseBehaviorOffsets(code.data(), code.data(), end);
  ASSERT_TRUE(offsets.has_value());
  EXPECT_EQ(offsets->window, 0x10b8);
  EXPECT_EQ(offsets->behavior, 0x88);
}

TEST(RobloxMouseBehaviorQueryTest, NeedsTheGetterCall) {
  std::vector<std::uint8_t> code = {0x48, 0x89, 0xdf, 0xe8, 0x00, 0x00, 0x00,
                                    0x00, 0x5b, 0x5d, 0xc3};
  const std::size_t helper = code.size();
  code.insert(code.end(), kHelperQuery.begin(), kHelperQuery.end());
  PointCall(&code, 3, helper);
  const std::uint8_t* end = code.data() + code.size();
  EXPECT_TRUE(LocateMouseBehaviorOffsets(code.data(), code.data(), end));
  EXPECT_EQ(LocateMouseBehaviorRead(code.data(), code.data(), end),
            std::nullopt);
}

TEST(RobloxMouseBehaviorQueryTest, SkipsACallThatLeavesTheCode) {
  std::vector<std::uint8_t> code = {0xe8, 0x00, 0x00, 0x00, 0x40,
                                    0x5b, 0x5d, 0xc3};
  const std::size_t helper = code.size();
  code.insert(code.end(), kHelperQuery.begin(), kHelperQuery.end());
  EXPECT_EQ(LocateMouseBehaviorOffsets(code.data(), code.data(),
                                       code.data() + helper),
            std::nullopt);
}

TEST(RobloxMouseBehaviorQueryTest, StopsReadingAtTheEndOfTheCode) {
  std::vector<std::uint8_t> code = {0x90, 0x90};
  code.insert(code.end(), kHelperQuery.begin(), kHelperQuery.end());
  EXPECT_EQ(
      LocateMouseBehaviorOffsets(code.data(), code.data(), code.data() + 20),
      std::nullopt);
}

TEST(RobloxMouseBehaviorQueryTest, FindsNothingWithoutACompare) {
  std::vector<std::uint8_t> code(300, 0x90);
  code.insert(code.end(), kHelperQuery.begin(), kHelperQuery.end());
  const std::uint8_t* end = code.data() + code.size();
  EXPECT_EQ(LocateMouseBehaviorOffsets(code.data(), code.data(), end),
            std::nullopt);
}

TEST(RobloxMouseBehaviorQueryTest, FindsTheReadInExecutableMemoryWithoutMakingItWritable) {
  std::size_t getter = 0;
  std::vector<std::uint8_t> code = ExportCallingHelper(&getter);
  const std::size_t helper = code.size();
  code.insert(code.end(), kHelperQuery.begin(), kHelperQuery.end());
  PointCall(&code, 13, helper);

  const auto page = static_cast<std::size_t>(sysconf(_SC_PAGESIZE));
  void* memory = mmap(nullptr, page, PROT_READ | PROT_WRITE,
                      MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  ASSERT_NE(memory, MAP_FAILED);
  std::memcpy(memory, code.data(), code.size());
  ASSERT_EQ(mprotect(memory, page, PROT_READ | PROT_EXEC), 0);

  const auto read = FindMouseBehaviorRead(memory);
  ASSERT_TRUE(read.has_value());
  EXPECT_EQ(read->offsets.window, 0x9f0);
  bool writable = true;
  if (FILE* maps = std::fopen("/proc/self/maps", "re")) {
    char line[512];
    const auto address = reinterpret_cast<std::uintptr_t>(memory);
    while (std::fgets(line, sizeof(line), maps) != nullptr) {
      std::uintptr_t low = 0;
      std::uintptr_t high = 0;
      char perms[5] = {};
      if (std::sscanf(line, "%lx-%lx %4s", &low, &high, perms) == 3 &&
          address >= low && address < high) {
        writable = perms[1] == 'w';
      }
    }
    std::fclose(maps);
  }
  EXPECT_FALSE(writable);
  munmap(memory, page);
}

alignas(8) std::uint8_t g_window[0x100];
alignas(8) std::uint8_t g_object[0x40];
void* g_getter_result = nullptr;
int g_getter_argument = -1;

void* FakeGetter(int argument) {
  g_getter_argument = argument;
  return g_getter_result;
}

TEST(RobloxMouseBehaviorQueryTest, ReadsTheCurrentMouseBehavior) {
  std::uint8_t* window = g_window;
  std::memcpy(g_object + 0x18, &window, sizeof(window));
  const std::int32_t lock_current_position = 2;
  std::memcpy(g_window + 0x90, &lock_current_position, sizeof(std::int32_t));
  g_getter_result = g_object;

  MouseBehaviorRead read;
  read.getter = &FakeGetter;
  read.argument = 4;
  read.offsets = {0x18, 0x90};
  EXPECT_EQ(ReadMouseBehavior(read), std::optional<int>(2));
  EXPECT_EQ(g_getter_argument, 4);
}

TEST(RobloxMouseBehaviorQueryTest, ReadsNothingBeforeTheWindowExists) {
  MouseBehaviorRead read;
  read.getter = &FakeGetter;
  read.offsets = {0x18, 0x90};
  g_getter_result = nullptr;
  EXPECT_EQ(ReadMouseBehavior(read), std::nullopt);

  std::uint8_t* no_window = nullptr;
  std::memcpy(g_object + 0x18, &no_window, sizeof(no_window));
  g_getter_result = g_object;
  EXPECT_EQ(ReadMouseBehavior(read), std::nullopt);
  EXPECT_EQ(ReadMouseBehavior(MouseBehaviorRead{}), std::nullopt);
}

}
