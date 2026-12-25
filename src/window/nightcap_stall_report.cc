#include "window/nightcap_stall_report.h"

#include <dirent.h>
#include <fcntl.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <sstream>
#include <vector>

namespace mocktail {
namespace window {
namespace {

constexpr std::size_t kStackBytes = 16384;
constexpr std::size_t kMaxFrames = 10;

struct Module {
  uint64_t start = 0;
  uint64_t end = 0;
  uint64_t base = 0;
  std::string name;
};

struct Thread {
  int tid = 0;
  std::string name;
  std::string stack;
  std::string detail;
};

std::string FirstLine(const std::string& path) {
  std::ifstream file(path);
  std::string line;
  std::getline(file, line);
  return line;
}

std::vector<Module> ExecutableModules() {
  std::vector<Module> modules;
  std::map<std::string, uint64_t> bases;
  std::ifstream maps("/proc/self/maps");
  std::string line;
  while (std::getline(maps, line)) {
    uint64_t start = 0;
    uint64_t end = 0;
    char access[5] = {};
    int path_at = 0;
    if (std::sscanf(line.c_str(), "%" SCNx64 "-%" SCNx64 " %4s %*s %*s %*s %n",
                    &start, &end, access, &path_at) < 3) {
      continue;
    }
    const std::string path =
        path_at > 0 ? line.substr(static_cast<std::size_t>(path_at)) : "";
    const uint64_t base =
        path.empty() ? start : bases.emplace(path, start).first->second;
    if (access[2] == 'x') {
      modules.push_back(
          {start, end, base,
           path.empty() ? "anon" : path.substr(path.find_last_of('/') + 1)});
    }
  }
  return modules;
}

const Module* FindModule(const std::vector<Module>& modules, uint64_t address) {
  const auto after = std::upper_bound(
      modules.begin(), modules.end(), address,
      [](uint64_t value, const Module& module) { return value < module.start; });
  if (after == modules.begin()) return nullptr;
  const Module& module = *std::prev(after);
  return address < module.end ? &module : nullptr;
}

// A stack holds plenty of stale code pointers. Only one that follows a call
// instruction can be a return address.
bool FollowsCall(int memory, uint64_t address) {
#if defined(__x86_64__)
  std::array<unsigned char, 7> code{};
  if (pread(memory, code.data(), code.size(),
            static_cast<off_t>(address - code.size())) !=
      static_cast<ssize_t>(code.size())) {
    return false;
  }
  if (code[2] == 0xe8) return true;
  for (const std::size_t length : {2U, 3U, 4U, 6U, 7U}) {
    const std::size_t at = code.size() - length;
    if (code[at] == 0xff && ((code[at + 1] >> 3) & 7) == 2) return true;
  }
  return false;
#elif defined(__aarch64__)
  uint32_t code = 0;
  if (address % 4 != 0 ||
      pread(memory, &code, sizeof(code),
            static_cast<off_t>(address - sizeof(code))) != sizeof(code)) {
    return false;
  }
  // BL, then BLR and its pointer-authenticated forms.
  return (code & 0xfc000000) == 0x94000000 ||
         (code & 0xfefff000) == 0xd63f0000;
#else
  (void)memory;
  return address % 4 == 0;
#endif
}

uint64_t CodeAddress(uint64_t word) {
#if defined(__aarch64__)
  // Pointer authentication signs saved return addresses in the top bits.
  return word & 0x0000ffffffffffff;
#else
  return word;
#endif
}

std::string AddressName(const Module& module, uint64_t address) {
  char offset[32];
  std::snprintf(offset, sizeof(offset), "+0x%" PRIx64, address - module.base);
  return module.name + offset;
}

std::string SyscallName(long number) {
  switch (number) {
    case SYS_futex: return "futex";
    case SYS_ioctl: return "ioctl";
    case SYS_ppoll: return "ppoll";
    case SYS_read: return "read";
    case SYS_recvmsg: return "recvmsg";
    case SYS_recvfrom: return "recvfrom";
    case SYS_connect: return "connect";
    case SYS_fsync: return "fsync";
    case SYS_nanosleep: return "nanosleep";
    case SYS_clock_nanosleep: return "clock_nanosleep";
#ifdef SYS_poll
    case SYS_poll: return "poll";
#endif
#ifdef SYS_epoll_wait
    case SYS_epoll_wait: return "epoll_wait";
#endif
    default: return "syscall " + std::to_string(number);
  }
}

// glibc keeps a mutex owner 8 bytes after the futex word, Bionic 4.
std::string FutexDetail(int memory, uint64_t address, bool timed,
                        const std::map<int, std::string>& names) {
  std::array<int32_t, 3> words{};
  std::ostringstream text;
  text << " futex=0x" << std::hex << address << std::dec
       << (timed ? " timed" : " untimed");
  if (pread(memory, words.data(), sizeof(words),
            static_cast<off_t>(address)) != sizeof(words)) {
    return text.str();
  }
  text << " value=" << words[0];
  for (const int32_t word : {words[1], words[2]}) {
    const auto owner = names.find(word);
    if (owner != names.end()) {
      text << " held by " << owner->second << '/' << word;
      break;
    }
  }
  return text.str();
}

std::string FileDetail(uint64_t descriptor) {
  std::array<char, 256> target{};
  const std::string link =
      "/proc/self/fd/" + std::to_string(static_cast<int>(descriptor));
  if (readlink(link.c_str(), target.data(), target.size() - 1) <= 0) return "";
  const char* const slash = std::strrchr(target.data(), '/');
  return std::string(" on ") + (slash != nullptr ? slash + 1 : target.data());
}

void DescribeThread(int memory, const std::vector<Module>& modules,
                    const std::map<int, std::string>& names, Thread* thread) {
  const std::string task = "/proc/self/task/" + std::to_string(thread->tid);
  std::istringstream call(FirstLine(task + "/syscall"));
  std::string number_text;
  call >> number_text;
  if (number_text.empty() || number_text == "running") {
    thread->stack = number_text.empty() ? "unreadable" : "running";
    return;
  }
  const long number = std::strtol(number_text.c_str(), nullptr, 10);
  std::vector<uint64_t> values;
  std::string value;
  while (call >> value) {
    values.push_back(std::strtoull(value.c_str(), nullptr, 16));
  }
  if (values.size() < 2) {
    thread->stack = "unreadable";
    return;
  }
  const uint64_t pc = values[values.size() - 1];
  const uint64_t sp = values[values.size() - 2];

  std::string stack = number < 0 ? "blocked" : SyscallName(number);
  const std::string wait = FirstLine(task + "/wchan");
  if (!wait.empty() && wait != "0") stack += " (" + wait + ")";
  if (const Module* module = FindModule(modules, pc)) {
    stack += " < " + AddressName(*module, pc);
  }
  std::vector<uint64_t> words(kStackBytes / sizeof(uint64_t));
  ssize_t size =
      pread(memory, words.data(), kStackBytes, static_cast<off_t>(sp));
  words.resize(size > 0 ? static_cast<std::size_t>(size) / sizeof(uint64_t)
                        : 0);
  std::size_t frames = 0;
  for (const uint64_t word : words) {
    const uint64_t address = CodeAddress(word);
    const Module* const module = FindModule(modules, address);
    if (module == nullptr || !FollowsCall(memory, address)) continue;
    stack += " < " + AddressName(*module, address);
    if (++frames == kMaxFrames) break;
  }
  thread->stack = std::move(stack);

  if (values.size() < 8) return;
  if (number == SYS_futex) {
    thread->detail = FutexDetail(memory, values[0], values[3] != 0, names);
  } else if (number == SYS_ioctl || number == SYS_read ||
             number == SYS_recvmsg || number == SYS_recvfrom ||
             number == SYS_connect || number == SYS_fsync) {
    thread->detail = FileDetail(values[0]);
  }
}

}  // namespace

std::string DescribeNightcapThreads(int render_tid) {
  DIR* const tasks = opendir("/proc/self/task");
  if (tasks == nullptr) return "";
  const int self = static_cast<int>(syscall(SYS_gettid));
  std::vector<Thread> threads;
  std::map<int, std::string> names;
  while (const dirent* entry = readdir(tasks)) {
    const int tid = std::atoi(entry->d_name);
    if (tid <= 0) continue;
    Thread thread;
    thread.tid = tid;
    thread.name =
        FirstLine("/proc/self/task/" + std::to_string(tid) + "/comm");
    names.emplace(tid, thread.name);
    if (tid != self) threads.push_back(std::move(thread));
  }
  closedir(tasks);

  const int memory = open("/proc/self/mem", O_RDONLY | O_CLOEXEC);
  const std::vector<Module> modules = ExecutableModules();
  for (Thread& thread : threads) {
    DescribeThread(memory, modules, names, &thread);
  }
  if (memory >= 0) close(memory);

  std::map<std::string, std::vector<const Thread*>> groups;
  for (const Thread& thread : threads) {
    // These two decide a frame, so they always get their own line.
    const bool alone = thread.tid == render_tid || thread.tid == getpid();
    groups[(alone ? std::to_string(thread.tid) + ' ' : std::string()) +
           thread.stack]
        .push_back(&thread);
  }
  std::ostringstream text;
  for (const auto& [key, members] : groups) {
    const Thread& first = *members.front();
    text << "  [stall] " << first.name << '/' << first.tid;
    if (first.tid == render_tid) text << " (render)";
    if (first.tid == getpid()) text << " (main)";
    if (members.size() > 1) {
      text << " and " << members.size() - 1 << " like it";
    }
    text << ": " << first.stack;
    if (members.size() == 1) text << first.detail;
    text << '\n';
  }
  return text.str();
}

}  // namespace window
}  // namespace mocktail
