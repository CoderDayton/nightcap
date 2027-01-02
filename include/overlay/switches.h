#ifndef NIGHTCAP_OVERLAY_SWITCHES_H_
#define NIGHTCAP_OVERLAY_SWITCHES_H_

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "overlay/controls.h"
#include "overlay/input/keys_overlay.h"
#include "overlay/stack.h"
#include "runtime/runtime_config.h"

namespace nightcap::overlay {

inline constexpr std::uint32_t kFpsPart = 1;
inline constexpr std::uint32_t kPingPart = 2;

// The overlay settings as edit mode changes them. A click shows at once and
// waits here for the thread that applies and saves it.
class Switches : public std::enable_shared_from_this<Switches> {
 public:
  using Config = mocktail::runtime::OverlayConfig;
  using Change = std::function<void(Config&)>;

  // `wake` runs on the input thread when Take has something to return, or edit
  // mode has opened or closed.
  Switches(std::shared_ptr<Stack> stack, std::function<void()> wake);

  Controls ForEditor();

  std::vector<Change> Take();
  // The settings now in use. Changes still waiting stay on top of them.
  void Note(const Config& now);

  Config Previewed(Config config) const;

 private:
  void Turn(Item item, bool on);
  void Choose(Item item, std::size_t choice, std::size_t option);
  std::vector<Choice> Choices(Item item) const;
  void Add(Change change);

  std::shared_ptr<Stack> stack_;
  std::function<void()> wake_;
  std::atomic<std::uint32_t> stats_parts_;
  // Never held while calling the stack.
  mutable std::mutex lock_;
  Config wanted_;
  std::vector<Change> waiting_;
};

KeysSettings KeysFrom(const Switches::Config& config);

// Each config.yaml key and its new value, for only what edit mode can change.
using ConfigEdits = std::vector<std::pair<std::string, std::string>>;
ConfigEdits EditsBetween(const Switches::Config& before,
                         const Switches::Config& after);

// Empty, or why it was not saved. The launcher may be saving to the same file.
std::string SaveEdits(const std::filesystem::path& file,
                      const ConfigEdits& edits);

}  // namespace nightcap::overlay

#endif  // NIGHTCAP_OVERLAY_SWITCHES_H_
