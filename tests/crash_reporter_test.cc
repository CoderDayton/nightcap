#include "compat/crash_reporter.h"

#include <gtest/gtest.h>
#include <pthread.h>
#include <sys/resource.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <cstdint>
#include <cstdlib>

#include "compat/bionic_pthread_create_runtime.h"
#include "compat/bionic_signal_runtime.h"

namespace mocktail::compat {
namespace {

void NoCoreDump() {
  const rlimit none{0, 0};
  setrlimit(RLIMIT_CORE, &none);
}

__attribute__((noinline)) void WriteThrough(volatile int* pointer) {
  *pointer = 1;
}

void GuestExit(int, siginfo_t*, void*) { _exit(42); }

__attribute__((noinline)) int Recurse(int depth) {
  volatile char frame[4096];
  frame[0] = static_cast<char>(depth);
  if (depth < 0) {
    return 0;
  }
  return Recurse(depth + 1) + frame[0];
}

void* Overflow(void*) {
  return reinterpret_cast<void*>(static_cast<std::intptr_t>(Recurse(0)));
}

std::atomic<int> g_waiting{0};
constexpr int kCrashingThreads = 8;

void* CrashTogether(void*) {
  g_waiting.fetch_add(1);
  while (g_waiting.load() < kCrashingThreads) {
  }
  WriteThrough(nullptr);
  return nullptr;
}

TEST(CrashReporterDeathTest, ReportsAFaultAndStillDiesFromIt) {
  EXPECT_EXIT(
      {
        NoCoreDump();
        ASSERT_TRUE(InstallCrashReporter());
        WriteThrough(nullptr);
      },
      testing::KilledBySignal(SIGSEGV),
      "\\[crash\\] SIGSEGV .*at 0x0[^\n]*\n"
      "\\[crash\\] pc crash_reporter_test\\+0x[0-9a-f]+");
}

TEST(CrashReporterDeathTest, ReportsAnAbort) {
  EXPECT_EXIT(
      {
        NoCoreDump();
        ASSERT_TRUE(InstallCrashReporter());
        std::abort();
      },
      testing::KilledBySignal(SIGABRT),
      "\\[crash\\] SIGABRT .*\n.*\\[crash\\] #1 ");
}

TEST(CrashReporterDeathTest, GuestHandlerRunsAfterTheReport) {
  EXPECT_EXIT(
      {
        NoCoreDump();
        ASSERT_TRUE(InstallCrashReporter());
        BionicSigaction guest;
        guest.flags = SA_SIGINFO;
        guest.callback.action = GuestExit;
        ASSERT_EQ(BionicSigactionCall(SIGSEGV, &guest, nullptr), 0);
        BionicSigaction seen;
        ASSERT_EQ(BionicSigactionCall(SIGSEGV, nullptr, &seen), 0);
        ASSERT_EQ(seen.callback.action, GuestExit);
        WriteThrough(nullptr);
      },
      testing::ExitedWithCode(42), "\\[crash\\] SIGSEGV ");
}

TEST(CrashReporterDeathTest, GuestThreadStackOverflowIsReported) {
  EXPECT_EXIT(
      {
        NoCoreDump();
        ASSERT_TRUE(InstallCrashReporter());
        pthread_t thread;
        ASSERT_EQ(mocktail_bionic_pthread_create(&thread, nullptr, Overflow,
                                                 nullptr),
                  0);
        pthread_join(thread, nullptr);
      },
      testing::KilledBySignal(SIGSEGV), "\\[crash\\] SIGSEGV ");
}

TEST(CrashReporterDeathTest, SimultaneousCrashesStillFinishOneReport) {
  EXPECT_EXIT(
      {
        NoCoreDump();
        ASSERT_TRUE(InstallCrashReporter());
        pthread_t threads[kCrashingThreads];
        for (pthread_t& thread : threads) {
          ASSERT_EQ(pthread_create(&thread, nullptr, CrashTogether, nullptr),
                    0);
        }
        for (pthread_t& thread : threads) {
          pthread_join(thread, nullptr);
        }
      },
      testing::KilledBySignal(SIGSEGV),
      "\\[crash\\] SIGSEGV [^\n]*\n\\[crash\\] pc [^\n]*\n"
      "(\\[crash\\] #[0-9]+ [^\n]*\n)+");
}

TEST(BrokenPipeDeathTest, WriteToAClosedPipeFailsInsteadOfKilling) {
  EXPECT_EXIT(
      {
        ASSERT_TRUE(IgnoreBrokenPipes());
        int ends[2];
        ASSERT_EQ(pipe(ends), 0);
        close(ends[0]);
        const char byte = 'x';
        const bool epipe = write(ends[1], &byte, 1) == -1 && errno == EPIPE;
        _exit(epipe ? 0 : 1);
      },
      testing::ExitedWithCode(0), "");
}

TEST(BrokenPipeDeathTest, ExecedProgramsKeepTheDefaultAction) {
  EXPECT_EXIT(
      {
        ASSERT_TRUE(IgnoreBrokenPipes());
        execl("/bin/sh", "sh", "-c", "kill -PIPE $$; exit 0",
              static_cast<char*>(nullptr));
        _exit(127);
      },
      testing::KilledBySignal(SIGPIPE), "");
}

}
}
