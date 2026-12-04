#include "plugins/helper/lockdown.h"

#include <linux/audit.h>
#include <linux/filter.h>
#include <linux/seccomp.h>
#include <sched.h>
#include <sys/ioctl.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstddef>
#include <cstring>
#include <vector>

namespace nightcap::plugins::helper {
namespace {

#if defined(__x86_64__)
constexpr unsigned kArch = AUDIT_ARCH_X86_64;
#elif defined(__aarch64__)
constexpr unsigned kArch = AUDIT_ARCH_AARCH64;
#else
#error "lockdown.cc: add this architecture's AUDIT_ARCH value"
#endif

constexpr int kDenied[] = {
#ifdef __NR_open
    __NR_open,
#endif
#ifdef __NR_creat
    __NR_creat,
#endif
#ifdef __NR_fork
    __NR_fork,
#endif
#ifdef __NR_vfork
    __NR_vfork,
#endif
    __NR_openat,
#ifdef __NR_openat2
    __NR_openat2,
#endif
    __NR_open_by_handle_at,
    // Changing files by path needs no open().
#ifdef __NR_unlink
    __NR_unlink,
#endif
#ifdef __NR_rmdir
    __NR_rmdir,
#endif
#ifdef __NR_rename
    __NR_rename,
#endif
#ifdef __NR_mkdir
    __NR_mkdir,
#endif
#ifdef __NR_link
    __NR_link,
#endif
#ifdef __NR_symlink
    __NR_symlink,
#endif
#ifdef __NR_mknod
    __NR_mknod,
#endif
#ifdef __NR_chmod
    __NR_chmod,
#endif
#ifdef __NR_chown
    __NR_chown,
#endif
#ifdef __NR_lchown
    __NR_lchown,
#endif
#ifdef __NR_renameat
    __NR_renameat,
#endif
#ifdef __NR_fchmodat2
    __NR_fchmodat2,
#endif
#ifdef __NR_utime
    __NR_utime,
#endif
#ifdef __NR_utimes
    __NR_utimes,
#endif
#ifdef __NR_futimesat
    __NR_futimesat,
#endif
    // Creates a queue by name under /dev/mqueue.
    __NR_mq_open,
    __NR_unlinkat,
    __NR_renameat2,
    __NR_mkdirat,
    __NR_linkat,
    __NR_symlinkat,
    __NR_mknodat,
    __NR_truncate,
    __NR_fchmodat,
    __NR_fchownat,
    __NR_utimensat,
    __NR_setxattr,
    __NR_lsetxattr,
    __NR_removexattr,
    __NR_lremovexattr,
    __NR_execve,
    __NR_execveat,
    __NR_socket,
    __NR_connect,
    __NR_bind,
    __NR_ptrace,
    __NR_process_vm_readv,
    __NR_process_vm_writev,
    __NR_memfd_create,
    __NR_io_uring_setup,
    // Other processes, the game among them. tgkill is checked below.
    __NR_kill,
    __NR_tkill,
    __NR_rt_sigqueueinfo,
    __NR_rt_tgsigqueueinfo,
#ifdef __NR_pidfd_open
    __NR_pidfd_open,
#endif
#ifdef __NR_pidfd_getfd
    __NR_pidfd_getfd,
#endif
#ifdef __NR_pidfd_send_signal
    __NR_pidfd_send_signal,
#endif
#ifdef __NR_process_madvise
    __NR_process_madvise,
#endif
    __NR_unshare,
    __NR_setns,
};

}

bool LockDown(std::string* error) {
  // Descriptors the game did not mark close-on-exec would still be usable
  // through read and write.
#ifdef __NR_close_range
  if (syscall(__NR_close_range, 3u, ~0u, 0u) != 0)
#endif
  {
    const long limit = sysconf(_SC_OPEN_MAX);
    for (long fd = 3; fd < (limit > 0 ? std::min(limit, 1L << 20) : 1024);
         ++fd) {
      close(static_cast<int>(fd));
    }
  }

  std::vector<sock_filter> program;
  auto add = [&](unsigned short code, unsigned k, unsigned char jt = 0,
                 unsigned char jf = 0) {
    program.push_back(sock_filter{code, jt, jf, k});
  };
  const unsigned deny = SECCOMP_RET_ERRNO | (EPERM & SECCOMP_RET_DATA);

  // Another architecture's numbers would mean other calls: refuse them all.
  add(BPF_LD | BPF_W | BPF_ABS, offsetof(seccomp_data, arch));
  add(BPF_JMP | BPF_JEQ | BPF_K, kArch, 1, 0);
  add(BPF_RET | BPF_K, SECCOMP_RET_KILL_PROCESS);
  add(BPF_LD | BPF_W | BPF_ABS, offsetof(seccomp_data, nr));
#if defined(__x86_64__)
  // The x32 ABI reaches the same calls with this bit set.
  add(BPF_JMP | BPF_JGE | BPF_K, 0x40000000u, 0, 1);
  add(BPF_RET | BPF_K, deny);
#endif
  for (int number : kDenied) {
    add(BPF_JMP | BPF_JEQ | BPF_K, static_cast<unsigned>(number), 0, 1);
    add(BPF_RET | BPF_K, deny);
  }
  // tgkill only within the helper: abort() and raise() signal themselves this
  // way. Both branches return, so the loaded argument never reaches the rest.
  add(BPF_JMP | BPF_JEQ | BPF_K, __NR_tgkill, 0, 4);
  add(BPF_LD | BPF_W | BPF_ABS, offsetof(seccomp_data, args[0]));
  add(BPF_JMP | BPF_JEQ | BPF_K, static_cast<unsigned>(getpid()), 1, 0);
  add(BPF_RET | BPF_K, deny);
  add(BPF_RET | BPF_K, SECCOMP_RET_ALLOW);
  // Without bwrap's new session, stdout and stderr can be the user's terminal:
  // no typing into it (TIOCSTI) or the console (TIOCLINUX). The tty layer reads
  // the request as 32 bits, so the low word is the one to compare.
  add(BPF_JMP | BPF_JEQ | BPF_K, __NR_ioctl, 0, 5);
  add(BPF_LD | BPF_W | BPF_ABS, offsetof(seccomp_data, args[1]));
  add(BPF_JMP | BPF_JEQ | BPF_K, TIOCSTI, 2, 0);
  add(BPF_JMP | BPF_JEQ | BPF_K, TIOCLINUX, 1, 0);
  add(BPF_RET | BPF_K, SECCOMP_RET_ALLOW);
  add(BPF_RET | BPF_K, deny);
  // clone3 hides its flags behind a pointer. ENOSYS sends glibc back to
  // clone, where a thread (CLONE_THREAD) is allowed and a fork is not.
  add(BPF_JMP | BPF_JEQ | BPF_K, __NR_clone3, 0, 1);
  add(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | (ENOSYS & SECCOMP_RET_DATA));
  add(BPF_JMP | BPF_JEQ | BPF_K, __NR_clone, 0, 3);
  add(BPF_LD | BPF_W | BPF_ABS, offsetof(seccomp_data, args[0]));
  add(BPF_JMP | BPF_JSET | BPF_K, CLONE_THREAD, 1, 0);
  add(BPF_RET | BPF_K, deny);
  add(BPF_RET | BPF_K, SECCOMP_RET_ALLOW);

  if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) != 0) {
    if (error) *error = std::string("no_new_privs: ") + std::strerror(errno);
    return false;
  }
  sock_fprog filter{static_cast<unsigned short>(program.size()),
                    program.data()};
  if (prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, &filter) != 0) {
    if (error) *error = std::string("seccomp: ") + std::strerror(errno);
    return false;
  }
  return true;
}

}
