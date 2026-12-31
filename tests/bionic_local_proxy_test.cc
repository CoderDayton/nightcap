#include "compat/bionic_local_proxy.h"

#include <arpa/inet.h>
#include <gtest/gtest.h>
#include <netinet/in.h>
#include <signal.h>
#include <sys/prctl.h>
#include <sys/uio.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cstdint>
#include <fstream>

namespace mocktail::compat {
namespace {

int secret = 0x5eed;

// A program this process started, which may not read its parent. Listens on a
// port of its own, then says whether it can read `secret` each time it's asked.
class Proxy {
 public:
  Proxy() {
    int asked[2], answered[2];
    if (::pipe(asked) != 0 || ::pipe(answered) != 0) return;
    pid_ = ::fork();
    if (pid_ == 0) {
      ::prctl(PR_SET_PDEATHSIG, SIGKILL);
      Serve(asked[0], answered[1]);
    }
    ::close(asked[0]);
    ::close(answered[1]);
    ask_ = asked[1];
    answer_ = answered[0];
    if (::read(answer_, &port_, sizeof(port_)) != sizeof(port_)) port_ = 0;
  }
  ~Proxy() {
    ::close(ask_);
    ::close(answer_);
    if (pid_ <= 0) return;
    ::kill(pid_, SIGKILL);
    ::waitpid(pid_, nullptr, 0);
  }
  Proxy(const Proxy&) = delete;
  Proxy& operator=(const Proxy&) = delete;

  std::uint16_t port() const { return port_; }
  bool ReadsUs() const {
    char byte = 0;
    return ::write(ask_, &byte, 1) == 1 && ::read(answer_, &byte, 1) == 1 &&
           byte == 1;
  }

 private:
  [[noreturn]] static void Serve(int asked, int answered) {
    const int server = ::socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t length = sizeof(address);
    auto* const name = reinterpret_cast<sockaddr*>(&address);
    if (::bind(server, name, length) != 0 || ::listen(server, 8) != 0 ||
        ::getsockname(server, name, &length) != 0) {
      ::_exit(1);
    }
    const std::uint16_t port = ntohs(address.sin_port);
    if (::write(answered, &port, sizeof(port)) != sizeof(port)) ::_exit(1);
    const pid_t game = ::getppid();
    for (char byte; ::read(asked, &byte, 1) == 1;) {
      int copy = 0;
      const iovec local{&copy, sizeof(copy)}, remote{&secret, sizeof(secret)};
      byte = ::process_vm_readv(game, &local, 1, &remote, 1, 0) ==
                 sizeof(copy) &&
             copy == secret;
      if (::write(answered, &byte, 1) != 1) break;
    }
    ::_exit(0);
  }

  pid_t pid_ = -1;
  int ask_ = -1;
  int answer_ = -1;
  std::uint16_t port_ = 0;
};

int ConnectTo(std::uint16_t port) {
  sockaddr_in address{};
  address.sin_family = AF_INET;
  address.sin_port = htons(port);
  address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  const int socket = ::socket(AF_INET, SOCK_STREAM, 0);
  const int result = nightcap_bionic_connect(
      socket, reinterpret_cast<const sockaddr*>(&address), sizeof(address));
  ::close(socket);
  return result;
}

class BionicLocalProxy : public ::testing::Test {
 protected:
  void SetUp() override {
    int scope = 0;
    std::ifstream("/proc/sys/kernel/yama/ptrace_scope") >> scope;
    if (scope != 1) {
      GTEST_SKIP() << "Only ptrace_scope 1 limits reads to a process's parents";
    }
    ::prctl(PR_SET_PTRACER, 0, 0, 0, 0);
  }
  void TearDown() override {
    SetNightcapLocalProxy(0);
    ::prctl(PR_SET_PTRACER, 0, 0, 0, 0);
  }
};

TEST_F(BionicLocalProxy, ReadsTheGameOnceItConnects) {
  const Proxy proxy, other;
  SetNightcapLocalProxy(proxy.port());
  EXPECT_FALSE(proxy.ReadsUs());
  ASSERT_EQ(ConnectTo(proxy.port()), 0);
  EXPECT_TRUE(proxy.ReadsUs());
  EXPECT_FALSE(other.ReadsUs());
}

TEST_F(BionicLocalProxy, OneThatStartsAgainReadsTheGame) {
  const Proxy first, second;
  SetNightcapLocalProxy(first.port());
  ASSERT_EQ(ConnectTo(first.port()), 0);
  SetNightcapLocalProxy(second.port());
  ASSERT_EQ(ConnectTo(second.port()), 0);
  EXPECT_TRUE(second.ReadsUs());
  EXPECT_FALSE(first.ReadsUs());
}

TEST_F(BionicLocalProxy, OtherProgramsAndNoProxyChangeNothing) {
  const Proxy proxy, other;
  ASSERT_EQ(ConnectTo(proxy.port()), 0);
  EXPECT_FALSE(proxy.ReadsUs());
  SetNightcapLocalProxy(proxy.port());
  ASSERT_EQ(ConnectTo(other.port()), 0);
  EXPECT_FALSE(proxy.ReadsUs());
  EXPECT_FALSE(other.ReadsUs());
}

}  // namespace
}  // namespace mocktail::compat
