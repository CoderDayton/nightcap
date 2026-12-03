#ifndef NIGHTCAP_TESTS_PLUGIN_TLS_SERVER_H_
#define NIGHTCAP_TESTS_PLUGIN_TLS_SERVER_H_

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <signal.h>
#include <spawn.h>
#include <stdlib.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cstdint>
#include <filesystem>
#include <random>
#include <string>

extern char** environ;

namespace nightcap::plugins {

// A local TLS server: openssl s_server -www answers any GET with a page.
// Given a Python script, that runs instead, as: script cert key port.
class TlsServer {
 public:
  bool Start(const std::filesystem::path& dir, const std::string& script = "") {
    if (system("command -v openssl >/dev/null 2>&1") != 0) return false;
    if (!script.empty() && system("command -v python3 >/dev/null 2>&1") != 0) {
      return false;
    }
    cert_ = dir / "cert.pem";
    const std::filesystem::path key = dir / "key.pem";
    const std::string make =
        "openssl req -x509 -newkey ec -pkeyopt ec_paramgen_curve:prime256v1 "
        "-nodes -days 1 -subj /CN=localhost "
        "-addext subjectAltName=DNS:localhost,DNS:api.nightcap.test,"
        "DNS:users.roblox.com,DNS:friends.roblox.com,DNS:presence.roblox.com,"
        "DNS:games.roblox.com,DNS:thumbnails.roblox.com,DNS:groups.roblox.com "
        "-keyout '" + key.string() + "' -out '" + cert_.string() +
        "' >/dev/null 2>&1";
    if (system(make.c_str()) != 0) return false;
    std::mt19937 random(std::random_device{}());
    for (int attempt = 0; attempt < 5 && pid_ <= 0; ++attempt) {
      port_ = 20000 + static_cast<int>(random() % 30000);
      const std::string accept = "127.0.0.1:" + std::to_string(port_);
      const std::string cert = cert_.string();
      const std::string key_path = key.string();
      const std::string port = std::to_string(port_);
      const char* openssl[] = {"openssl", "s_server", "-accept", accept.c_str(),
                               "-cert", cert.c_str(), "-key", key_path.c_str(),
                               "-www", "-quiet", nullptr};
      const char* python[] = {"python3", "-I", script.c_str(), cert.c_str(),
                              key_path.c_str(), port.c_str(), nullptr};
      const char** argv = script.empty() ? openssl : python;
      posix_spawn_file_actions_t actions;
      posix_spawn_file_actions_init(&actions);
      posix_spawn_file_actions_addopen(&actions, 1, "/dev/null", O_WRONLY, 0);
      posix_spawn_file_actions_addopen(&actions, 2, "/dev/null", O_WRONLY, 0);
      pid_t pid = -1;
      if (posix_spawnp(&pid, argv[0], &actions, nullptr,
                       const_cast<char**>(argv), environ) != 0) {
        pid = -1;
      }
      posix_spawn_file_actions_destroy(&actions);
      if (pid <= 0) continue;
      for (int wait = 0; wait < 100; ++wait) {
        if (Listening()) {
          pid_ = pid;
          break;
        }
        int status = 0;
        if (waitpid(pid, &status, WNOHANG) == pid) break;
        usleep(20000);
      }
      if (pid_ <= 0) {
        kill(pid, SIGKILL);
        waitpid(pid, nullptr, 0);
      }
    }
    return pid_ > 0;
  }
  ~TlsServer() {
    if (pid_ > 0) {
      kill(pid_, SIGKILL);
      waitpid(pid_, nullptr, 0);
    }
  }
  std::string Url() const {
    return "https://localhost:" + std::to_string(port_) + "/";
  }
  const std::filesystem::path& cert() const { return cert_; }
  // A fetch connect_to entry sending host:port here.
  std::string ConnectTo(const std::string& host, int port) const {
    return host + ":" + std::to_string(port) + ":127.0.0.1:" + std::to_string(port_);
  }
  int port() const { return port_; }

 private:
  bool Listening() const {
    const int fd = socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(static_cast<std::uint16_t>(port_));
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    const bool ok =
        connect(fd, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0;
    close(fd);
    return ok;
  }
  std::filesystem::path cert_;
  int port_ = 0;
  pid_t pid_ = -1;
};

}

#endif
