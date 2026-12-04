#include "plugins/host/plugin_files.h"

#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <string>

#include <gtest/gtest.h>

namespace nightcap::plugins::host {
namespace {

namespace fs = std::filesystem;

class PluginFilesTest : public ::testing::Test {
 protected:
  void SetUp() override {
    char pattern[] = "/tmp/nightcap-plugin-files-XXXXXX";
    ASSERT_NE(mkdtemp(pattern), nullptr);
    root_ = pattern;
    outside_ = root_ / "outside";
    inside_ = root_ / "inside";
    fs::create_directories(outside_);
    fs::create_directories(inside_);
    std::ofstream(outside_ / "secret.txt") << "secret";
  }
  void TearDown() override { fs::remove_all(root_); }

  fs::path root_;
  fs::path outside_;
  fs::path inside_;
};

TEST(PluginFilesPathTest, OnlyPlainRelativePaths) {
  EXPECT_TRUE(IsInsidePath("a.txt"));
  EXPECT_TRUE(IsInsidePath("sounds/hit.ogg"));
  EXPECT_TRUE(IsInsidePath(".hidden"));
  for (const char* bad : {"", "/etc/passwd", "../x", "a/../b", "a/./b", "./a",
                          "a//b", "a/", "..", ".", "a\\b", "a\nb"}) {
    EXPECT_FALSE(IsInsidePath(bad)) << bad;
  }
  EXPECT_FALSE(IsInsidePath(std::string(600, 'a')));
}

TEST_F(PluginFilesTest, WritesReadsListsAndDeletes) {
  std::string error;
  ASSERT_TRUE(WriteInside(inside_, "a/b/c.txt", "hello", &error)) << error;
  const FileRead read = ReadInside(inside_, "a/b/c.txt", 1024);
  ASSERT_TRUE(read.ok) << read.error;
  EXPECT_EQ(read.contents, "hello");
  EXPECT_TRUE(ReadInside(inside_, "a/b/none.txt", 1024).missing);

  ASSERT_TRUE(WriteInside(inside_, "a/b/c.txt", "replaced", &error)) << error;
  EXPECT_EQ(ReadInside(inside_, "a/b/c.txt", 1024).contents, "replaced");
  EXPECT_EQ(UsageOf(inside_).bytes, 8u);
  EXPECT_EQ(UsageOf(inside_).entries, 3u);

  const auto top = ListInside(inside_, "", &error);
  ASSERT_TRUE(top.has_value()) << error;
  ASSERT_EQ(top->size(), 1u);
  EXPECT_EQ((*top)[0].name, "a");
  EXPECT_TRUE((*top)[0].directory);
  const auto inner = ListInside(inside_, "a/b", &error);
  ASSERT_TRUE(inner.has_value()) << error;
  ASSERT_EQ(inner->size(), 1u);
  EXPECT_EQ((*inner)[0].size, 8u);

  ASSERT_TRUE(DeleteInside(inside_, "a", &error)) << error;
  EXPECT_FALSE(fs::exists(inside_ / "a"));
  EXPECT_EQ(UsageOf(inside_).bytes, 0u);
  EXPECT_EQ(UsageOf(inside_).entries, 0u);
}

TEST_F(PluginFilesTest, ReadRefusesTooLargeFiles) {
  std::string error;
  ASSERT_TRUE(WriteInside(inside_, "big", std::string(100, 'x'), &error));
  const FileRead read = ReadInside(inside_, "big", 99);
  EXPECT_FALSE(read.ok);
  EXPECT_FALSE(read.missing);
  EXPECT_NE(read.error.find("99"), std::string::npos) << read.error;
}

TEST_F(PluginFilesTest, NeverFollowsALink) {
  fs::create_directory_symlink(outside_, inside_ / "dir-link");
  fs::create_symlink(outside_ / "secret.txt", inside_ / "file-link");
  std::string error;

  EXPECT_FALSE(ReadInside(inside_, "dir-link/secret.txt", 1024).ok);
  EXPECT_FALSE(ReadInside(inside_, "file-link", 1024).ok);
  EXPECT_FALSE(WriteInside(inside_, "dir-link/new.txt", "x", &error));
  EXPECT_FALSE(fs::exists(outside_ / "new.txt"));
  EXPECT_FALSE(ListInside(inside_, "dir-link", &error).has_value());

  // Deleting a link removes the link, never what it points to.
  ASSERT_TRUE(DeleteInside(inside_, "dir-link", &error)) << error;
  ASSERT_TRUE(DeleteInside(inside_, "file-link", &error)) << error;
  EXPECT_TRUE(fs::exists(outside_ / "secret.txt"));
  EXPECT_FALSE(fs::is_symlink(inside_ / "dir-link"));

  // A link is one entry and no bytes; its target is never walked.
  fs::create_directory_symlink(outside_, inside_ / "again");
  EXPECT_EQ(UsageOf(inside_).bytes, 0u);
  EXPECT_EQ(UsageOf(inside_).entries, 1u);
}

TEST_F(PluginFilesTest, RefusesBadPathsBeforeTouchingDisk) {
  std::string error;
  EXPECT_FALSE(WriteInside(inside_, "../outside/x", "x", &error));
  EXPECT_FALSE(fs::exists(outside_ / "x"));
  EXPECT_FALSE(ReadInside(inside_, "../outside/secret.txt", 1024).ok);
  EXPECT_FALSE(DeleteInside(inside_, "..", &error));
  EXPECT_TRUE(fs::exists(inside_));
}

TEST_F(PluginFilesTest, CreatesAMissingRootPrivately) {
  const fs::path fresh = root_ / "fresh" / "storage";
  std::string error;
  ASSERT_TRUE(WriteInside(fresh, "x", "1", &error)) << error;
  struct stat info {};
  ASSERT_EQ(stat(fresh.c_str(), &info), 0);
  EXPECT_EQ(info.st_mode & 0777, 0700u);
}

}
}
