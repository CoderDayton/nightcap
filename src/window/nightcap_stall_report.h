#ifndef NIGHTCAP_WINDOW_STALL_REPORT_H_
#define NIGHTCAP_WINDOW_STALL_REPORT_H_

#include <cstdint>
#include <string>

namespace mocktail {
namespace window {

class NightcapStallTrigger final {
 public:
  static constexpr uint64_t kStallNs = 400000000ULL;
  static constexpr uint64_t kSpacingNs = 15000000000ULL;
  static constexpr int kMaxReports = 20;

  bool ShouldReport(uint64_t last_present_ns, bool was_drawing,
                    uint64_t now_ns) {
    if (last_present_ns == 0 || last_present_ns == reported_present_ns_ ||
        !was_drawing || now_ns < last_present_ns + kStallNs ||
        reports_ >= kMaxReports ||
        (reports_ > 0 && now_ns < last_report_ns_ + kSpacingNs)) {
      return false;
    }
    reported_present_ns_ = last_present_ns;
    last_report_ns_ = now_ns;
    ++reports_;
    return true;
  }

 private:
  uint64_t reported_present_ns_ = 0;
  uint64_t last_report_ns_ = 0;
  int reports_ = 0;
};

// One line per distinct blocked stack. Reads /proc/self only, so no thread is
// stopped or signalled.
std::string DescribeNightcapThreads(int render_tid);

}  // namespace window
}  // namespace mocktail

#endif  // NIGHTCAP_WINDOW_STALL_REPORT_H_
