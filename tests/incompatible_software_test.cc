#include "runtime/incompatible_software.h"

#include <gtest/gtest.h>
#include <unistd.h>

#include <filesystem>
#include <fstream>
#include <string>

namespace mocktail::runtime {
namespace {

class IncompatibleSoftwareTest : public ::testing::Test {
 protected:
  void SetUp() override {
    root_ = std::filesystem::temp_directory_path() /
            ("incompatible_software_test_" + std::to_string(getpid()) + "_" +
             ::testing::UnitTest::GetInstance()->current_test_info()->name());
    std::filesystem::remove_all(root_);
    std::filesystem::create_directories(proc() / "self");
    std::filesystem::create_directories(data());
    AddProcess("1", "systemd");
    AddProcess("4242", "mocktail");
  }
  void TearDown() override { std::filesystem::remove_all(root_); }

  std::filesystem::path proc() const { return root_ / "proc"; }
  std::filesystem::path data() const { return root_ / "share"; }
  void AddProcess(const std::string& pid, const std::string& name) {
    std::filesystem::create_directories(proc() / pid);
    std::ofstream(proc() / pid / "stat")
        << pid << " (" << name << ") S 1 1 1 0 -1 4194560\n";
  }

  std::filesystem::path root_;
};

TEST_F(IncompatibleSoftwareTest, FindsNothingOnACleanSystem) {
  EXPECT_EQ(FindIncompatibleSoftware(proc(), data()), "");
}

TEST_F(IncompatibleSoftwareTest, FindsItRunning) {
  AddProcess("777", "linusware");
  EXPECT_EQ(FindIncompatibleSoftware(proc(), data()), "linusware is running");
}

TEST_F(IncompatibleSoftwareTest, FindsItsLauncherRunning) {
  AddProcess("778", "lwlauncher");
  EXPECT_EQ(FindIncompatibleSoftware(proc(), data()), "lwlauncher is running");
}

TEST_F(IncompatibleSoftwareTest, FindsTheInstallFolder) {
  std::filesystem::create_directories(data() / "linusware");
  EXPECT_EQ(FindIncompatibleSoftware(proc(), data()),
            (data() / "linusware").string() + " is installed");
}

TEST_F(IncompatibleSoftwareTest, IgnoresNamesThatOnlyContainIt) {
  AddProcess("779", "linusware-docs");
  AddProcess("780", "my linusware)");
  EXPECT_EQ(FindIncompatibleSoftware(proc(), data()), "");
}

TEST_F(IncompatibleSoftwareTest, ReadsTheRealProcFolder) {
  EXPECT_EQ(FindIncompatibleSoftware("/proc", data()), "");
}

}  // namespace
}  // namespace mocktail::runtime
