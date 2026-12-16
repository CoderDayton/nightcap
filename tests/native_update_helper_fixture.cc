#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <cerrno>
#include <charconv>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>
#include <string_view>

namespace {

const char* Environment(const char* name) {
  const char* value = std::getenv(name);
  return value == nullptr ? "" : value;
}

int IntegerEnvironment(const char* name, int fallback) {
  const std::string_view value(Environment(name));
  int parsed = fallback;
  const auto result =
      std::from_chars(value.data(), value.data() + value.size(), parsed);
  return result.ec == std::errc() && result.ptr == value.data() + value.size()
             ? parsed
             : fallback;
}

}  // namespace

int main(int argc, char** argv) {
  const char* order_capture = Environment("MOCKTAIL_TEST_UPDATE_ORDER_CAPTURE");
  if (order_capture[0] != '\0' && argc > 1) {
    std::ofstream(order_capture, std::ios::app) << argv[1] << '\n';
  }
  if (argc == 3 && std::string_view(argv[1]) == "nightcap") {
    const char* nightcap_capture = Environment("MOCKTAIL_TEST_NIGHTCAP_CAPTURE");
    if (nightcap_capture[0] != '\0') {
      std::ofstream(nightcap_capture, std::ios::app) << argv[2] << '\n';
    }
    if (std::string_view(argv[2]) == "status") {
      std::puts(Environment("MOCKTAIL_TEST_NIGHTCAP_STATUS"));
    }
    const char* diagnostics = Environment("MOCKTAIL_TEST_UPDATE_STDERR");
    if (diagnostics[0] != '\0') std::fprintf(stderr, "%s\n", diagnostics);
    return IntegerEnvironment("MOCKTAIL_TEST_UPDATE_EXIT", 0);
  }
  if (argc < 2 || std::string_view(argv[1]) != "update") return 64;
  for (int index = 2; index < argc; ++index) {
    const std::string_view option = argv[index];
    if (option != "--startup-preflight" && option != "--force-run-latest" &&
        option != "--download-only" && option != "--install-waiting") {
      return 64;
    }
  }
  const char* capture = Environment("MOCKTAIL_TEST_UPDATE_CAPTURE");
  if (capture[0] != '\0') {
    std::ofstream output(capture);
    output << Environment("MOCKTAIL_CONFIG_FILE") << '\n'
           << Environment("MOCKTAIL_DATA_ROOT") << '\n'
           << Environment("MOCKTAIL_CACHE_ROOT") << '\n'
           << Environment("MOCKTAIL_STATE_ROOT") << '\n';
    if (!output) return 65;
  }
  const char* argument_capture =
      Environment("MOCKTAIL_TEST_UPDATE_ARGUMENT_CAPTURE");
  if (argument_capture[0] != '\0') {
    // Stop() can kill a repeated run mid-write; truncating in place would then
    // leave the capture empty.
    const std::string partial = std::string(argument_capture) + ".partial";
    std::ofstream output(partial);
    for (int index = 2; index < argc; ++index) output << argv[index] << '\n';
    output.close();
    if (!output || std::rename(partial.c_str(), argument_capture) != 0) {
      return 67;
    }
  }
  const char* parent_capture = Environment("MOCKTAIL_TEST_UPDATE_PARENT_CAPTURE");
  if (parent_capture[0] != '\0') {
    std::ofstream output(parent_capture);
    output << Environment("MOCKTAIL_UPDATE_PARENT_PID") << '\n';
    if (!output) return 68;
  }
  const char* nice_capture = Environment("MOCKTAIL_TEST_UPDATE_NICE_CAPTURE");
  if (nice_capture[0] != '\0') {
    errno = 0;
    const int nice = getpriority(PRIO_PROCESS, 0);
    std::ofstream output(nice_capture);
    output << nice << ' '
           << syscall(SYS_ioprio_get, 1, 0) << '\n';
    if (!output || errno != 0) return 70;
  }
  const char* diagnostics = Environment("MOCKTAIL_TEST_UPDATE_STDERR");
  const char* backend_capture = Environment("MOCKTAIL_TEST_UPDATE_BACKEND_CAPTURE");
  if (backend_capture[0] != '\0') {
    std::ofstream output(backend_capture);
    output << Environment("MOCKTAIL_GRAPHICS_BACKEND") << '\n';
    if (!output) return 68;
  }
  if (diagnostics[0] != '\0') {
    std::fputs(diagnostics, stderr);
    std::fputc('\n', stderr);
    std::fflush(stderr);
  }
  const int progress = IntegerEnvironment("MOCKTAIL_UPDATE_PROGRESS_FD", -1);
  if (progress >= 0) {
    constexpr std::string_view packet = "PDownloading Roblox...";
    if (send(progress, packet.data(), packet.size(), MSG_NOSIGNAL) < 0) {
      return 66;
    }
  }
  const int signal_number = IntegerEnvironment("MOCKTAIL_TEST_UPDATE_SIGNAL", 0);
  if (signal_number > 0) std::raise(signal_number);
  const int delay = IntegerEnvironment("MOCKTAIL_TEST_UPDATE_SLEEP_MS", 0);
  if (delay > 0) usleep(static_cast<useconds_t>(delay) * 1000);
  const int signal = IntegerEnvironment("MOCKTAIL_TEST_UPDATE_SIGNAL", 0);
  if (signal > 0) {
    std::signal(signal, SIG_DFL);
    std::raise(signal);
  }
  return IntegerEnvironment("MOCKTAIL_TEST_UPDATE_EXIT", 0);
}
