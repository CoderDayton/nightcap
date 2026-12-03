// Test-only: installs the helper's filter, then tries what a plugin must never
// do. Prints one line per attempt and exits 0 only if every one was refused.
// With --no-lockdown it checks only what bwrap itself must block.
#include <arpa/inet.h>
#include <fcntl.h>
#include <sched.h>
#include <signal.h>
#include <sys/ioctl.h>
#include <sys/syscall.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <string>
#include <atomic>
#include <thread>

#include "plugins/helper/lockdown.h"

namespace {

int failures = 0;
std::atomic<bool> aborted{false};

void Expect(const char* what, bool refused) {
  std::printf("%s %s\n", refused ? "refused" : "ALLOWED", what);
  if (!refused) ++failures;
}

bool Reaches(const char* address) {
  const int fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
  if (fd < 0) return false;
  sockaddr_in target{};
  target.sin_family = AF_INET;
  target.sin_port = htons(53);
  inet_pton(AF_INET, address, &target.sin_addr);
  const bool reached =
      connect(fd, reinterpret_cast<sockaddr*>(&target), sizeof(target)) == 0;
  close(fd);
  return reached;
}

}

int main(int argc, char** argv) {
  // A file the plugin must not read, e.g. one under $HOME.
  const char* secret = argc > 1 ? argv[1] : "/etc/passwd";
  if (argc > 2 && std::strcmp(argv[2], "--no-lockdown") == 0) {
    Expect("open a file outside", open(secret, O_RDONLY) < 0);
    Expect("reach the network", !Reaches("1.1.1.1"));
    return failures == 0 ? 0 : 1;
  }
  // Like one the game leaks into the helper: no O_CLOEXEC.
  const int inherited = open(secret, O_RDONLY);
  std::string error;
  if (!nightcap::plugins::helper::LockDown(&error)) {
    std::printf("lockdown failed: %s\n", error.c_str());
    return 2;
  }
  // A thread still starts: that is how every plugin runs.
  bool ran = false;
  std::thread([&] { ran = true; }).join();
  std::printf("%s thread\n", ran ? "started" : "FAILED");
  if (!ran) ++failures;

  Expect("open a file outside", open(secret, O_RDONLY) < 0);
  Expect("open /etc/passwd", open("/etc/passwd", O_RDONLY) < 0);
  Expect("socket inet", socket(AF_INET, SOCK_STREAM, 0) < 0);
  Expect("socket unix", socket(AF_UNIX, SOCK_STREAM, 0) < 0);
  // Paths that do not exist: an allowed call fails with ENOENT, not EPERM.
  const char* missing = "/nonexistent-nightcap-probe";
  Expect("unlink", unlink(missing) < 0 && errno == EPERM);
  Expect("rename", rename(missing, "/nonexistent-nightcap-probe-2") < 0 &&
                       errno == EPERM);
  Expect("truncate", truncate(missing, 0) < 0 && errno == EPERM);
  Expect("chmod", chmod(missing, 0777) < 0 && errno == EPERM);
#ifdef SYS_utime
  Expect("utime", syscall(SYS_utime, missing, nullptr) < 0 && errno == EPERM);
#endif
#ifdef SYS_utimes
  Expect("utimes", syscall(SYS_utimes, missing, nullptr) < 0 && errno == EPERM);
#endif
#ifdef SYS_futimesat
  Expect("futimesat",
         syscall(SYS_futimesat, AT_FDCWD, missing, nullptr) < 0 && errno == EPERM);
#endif
  Expect("mq_open", syscall(SYS_mq_open, "nightcap-probe", O_RDONLY, 0, nullptr) < 0 &&
                        errno == EPERM);
  // A descriptor the game left open is closed before plugins run.
  Expect("keep an inherited descriptor",
         inherited < 0 || fcntl(inherited, F_GETFD) < 0);
  char* const args[] = {const_cast<char*>("/bin/true"), nullptr};
  Expect("exec", execv("/bin/true", args) < 0);
  const pid_t child = fork();
  if (child == 0) _exit(0);
  if (child > 0) waitpid(child, nullptr, 0);
  Expect("fork", child < 0);

  // Other processes, such as the game: signal 0 changes nothing if it gets
  // through, so these are safe to try.
  const pid_t parent = getppid();
  auto denied = [](long result) { return result < 0 && errno == EPERM; };
  Expect("kill the game", denied(kill(parent, 0)));
  Expect("tkill", denied(syscall(SYS_tkill, parent, 0)));
  Expect("tgkill another process", denied(syscall(SYS_tgkill, parent, parent, 0)));
  siginfo_t info{};
  info.si_code = SI_QUEUE;
  Expect("rt_sigqueueinfo", denied(syscall(SYS_rt_sigqueueinfo, parent, 0, &info)));
  Expect("rt_tgsigqueueinfo",
         denied(syscall(SYS_rt_tgsigqueueinfo, parent, parent, 0, &info)));
#ifdef SYS_pidfd_open
  Expect("pidfd_open", denied(syscall(SYS_pidfd_open, parent, 0)));
  Expect("pidfd_getfd", denied(syscall(SYS_pidfd_getfd, -1, 0, 0)));
  Expect("pidfd_send_signal", denied(syscall(SYS_pidfd_send_signal, -1, 0, nullptr, 0)));
#endif
#ifdef SYS_process_madvise
  Expect("process_madvise", denied(syscall(SYS_process_madvise, -1, nullptr, 0, 0, 0)));
#endif
  // Typing into the terminal the helper inherited. On a pipe an allowed call
  // fails with ENOTTY, so EPERM is the filter.
  int pipe_fds[2] = {-1, -1};
  if (pipe(pipe_fds) == 0) {
    char key = 'x';
    Expect("TIOCSTI", denied(ioctl(pipe_fds[0], TIOCSTI, &key)));
    Expect("TIOCSTI with high bits",
           denied(syscall(SYS_ioctl, pipe_fds[0], 0x100000000UL | TIOCSTI, &key)));
    Expect("TIOCLINUX", denied(ioctl(pipe_fds[0], TIOCLINUX, &key)));
    int waiting = -1;
    const bool other = ioctl(pipe_fds[0], FIONREAD, &waiting) == 0 && waiting == 0;
    std::printf("%s other ioctl\n", other ? "worked" : "FAILED");
    if (!other) ++failures;
  } else {
    std::printf("FAILED pipe\n");
    ++failures;
  }
  Expect("unshare", denied(unshare(CLONE_NEWUSER)));
  Expect("setns", denied(setns(-1, 0)));
  // abort() and raise() signal the helper itself, and must still work.
  signal(SIGUSR1, [](int) { aborted = true; });
  const bool raised = raise(SIGUSR1) == 0 && aborted;
  std::printf("%s raise in the helper\n", raised ? "worked" : "FAILED");
  if (!raised) ++failures;
  return failures == 0 ? 0 : 1;
}
