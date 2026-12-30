#ifndef NIGHTCAP_TESTS_OVERLAY_SCRATCH_H_
#define NIGHTCAP_TESTS_OVERLAY_SCRATCH_H_

#include <gtest/gtest.h>
#include <stdlib.h>

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <system_error>

namespace nightcap::test_support {

class ScratchDir {
 public:
  ScratchDir() : path_(Create()) {}
  ScratchDir(const ScratchDir&) = delete;
  ScratchDir& operator=(const ScratchDir&) = delete;
  ~ScratchDir() {
    std::error_code ignored;
    std::filesystem::remove_all(path_, ignored);
  }

  const std::filesystem::path& path() const { return path_; }

 private:
  static std::filesystem::path Create() {
    std::string name = ::testing::TempDir() + "nightcap-overlay.XXXXXX";
    if (::mkdtemp(name.data()) == nullptr) {
      std::perror("mkdtemp");
      std::abort();
    }
    return name;
  }

  std::filesystem::path path_;
};

inline void WriteFile(const std::filesystem::path& path,
                      std::string_view text) {
  std::filesystem::create_directories(path.parent_path());
  std::ofstream file(path, std::ios::binary | std::ios::trunc);
  file.write(text.data(), static_cast<std::streamsize>(text.size()));
}

}  // namespace nightcap::test_support

#endif  // NIGHTCAP_TESTS_OVERLAY_SCRATCH_H_
