#include "window/nightcap_stall_report.h"

#include <gtest/gtest.h>
#include <pthread.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <mutex>
#include <string>
#include <thread>

namespace mocktail {
namespace window {
namespace {

constexpr uint64_t kMs = 1000000ULL;

TEST(NightcapStallTriggerTest, ReportsOnceWhenADrawingWindowGoesQuiet) {
  NightcapStallTrigger trigger;
  EXPECT_FALSE(trigger.ShouldReport(0, true, 5000 * kMs));
  EXPECT_FALSE(trigger.ShouldReport(1000 * kMs, true, 1300 * kMs));
  EXPECT_TRUE(trigger.ShouldReport(1000 * kMs, true, 1400 * kMs));
  EXPECT_FALSE(trigger.ShouldReport(1000 * kMs, true, 2700 * kMs));
}

TEST(NightcapStallTriggerTest, IgnoresAWindowThatWasNotDrawing) {
  NightcapStallTrigger trigger;
  EXPECT_FALSE(trigger.ShouldReport(1000 * kMs, false, 2000 * kMs));
}

TEST(NightcapStallTriggerTest, SpacesReportsAndStopsAtTheCap) {
  NightcapStallTrigger trigger;
  EXPECT_TRUE(trigger.ShouldReport(1000 * kMs, true, 1400 * kMs));
  EXPECT_FALSE(trigger.ShouldReport(2000 * kMs, true, 2400 * kMs));
  int reports = 1;
  for (uint64_t at = 60000; at < 60000 + 60000 * 40; at += 60000) {
    reports += trigger.ShouldReport(at * kMs, true, (at + 500) * kMs) ? 1 : 0;
  }
  EXPECT_EQ(reports, NightcapStallTrigger::kMaxReports);
}

TEST(NightcapStallReportTest, NamesABlockedThreadAndWhoHoldsItsLock) {
  std::mutex held;
  std::unique_lock<std::mutex> lock(held);
  std::atomic<int> tid{0};
  std::thread blocked([&] {
    pthread_setname_np(pthread_self(), "stuck-test");
    tid.store(static_cast<int>(syscall(SYS_gettid)));
    std::lock_guard<std::mutex> wait(held);
  });
  std::string line;
  const auto deadline =
      std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (line.find("held by") == std::string::npos &&
         std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
    if (tid.load() == 0) continue;
    // The caller is left out of its own report, so ask from another thread.
    std::string report;
    std::thread([&] { report = DescribeNightcapThreads(tid.load()); }).join();
    const std::size_t at = report.find("stuck-test/");
    line = at == std::string::npos
               ? ""
               : report.substr(at, report.find('\n', at) - at);
  }
  const std::string holder = "/" + std::to_string(getpid());
  lock.unlock();
  blocked.join();

  EXPECT_NE(line.find("(render): futex"), std::string::npos) << line;
  EXPECT_NE(line.find("libc.so.6+0x"), std::string::npos) << line;
  EXPECT_NE(line.find("nightcap_stall_report_test+0x"), std::string::npos)
      << line;
  EXPECT_NE(line.find(holder), std::string::npos) << line;
}

}
}
}
