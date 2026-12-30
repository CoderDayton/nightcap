#include "runtime/server_info_overlay.h"

#include <gtest/gtest.h>
#include <sys/resource.h>
#include <unistd.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <memory>
#include <string>
#include <thread>

#include "overlay/editor.h"
#include "overlay/source.h"
#include "overlay/stack.h"

namespace mocktail::runtime {
namespace {

using nightcap::graphics::OverlayFrame;
using nightcap::graphics::OverlayLayer;
using nightcap::overlay::Item;
using nightcap::overlay::KeyInput;
using nightcap::overlay::PointerInput;

constexpr std::uint32_t kWidth = 1280;
constexpr std::uint32_t kHeight = 720;
constexpr std::uint32_t kF8 = 65;

class ServerInfoOverlayTest : public testing::Test {
 protected:
  void SetUp() override {
    root_ = std::filesystem::temp_directory_path() /
            ("nightcap-overlay-" + std::to_string(getpid()));
    std::filesystem::create_directories(root_);
    std::filesystem::permissions(root_, std::filesystem::perms::owner_all);
    WriteConfig("overlay:\n  fps: true\n");
    config_.fps = true;
  }

  void TearDown() override {
    overlay_.reset();
    monitor_.reset();
    std::filesystem::remove_all(root_);
  }

  void Start() {
    ServerMonitor::Options monitor;
    monitor.hook = false;
    monitor.look_up = [](const std::string&, const std::atomic<bool>*) {
      return ServerPlace{};
    };
    monitor.frames = [] { return std::uint64_t{0}; };
    monitor.session_active = [] { return true; };
    monitor_ = std::make_unique<ServerMonitor>(std::move(monitor));
    ServerInfoOverlay::Options options;
    options.config = config_;
    options.config_file = root_ / "config.yaml";
    options.places_file = root_ / "overlay.json";
    options.last_place = "Frankfurt, Hesse, DE";
    overlay_ =
        std::make_unique<ServerInfoOverlay>(*monitor_, std::move(options));
    overlay_->Start();
  }

  void Join() {
    monitor_->NoteJoin("128.116.1.2", 50000);
    monitor_->NotePacket(false, 1000000);
    monitor_->Tick(1000000);
  }

  // Presents frames, as the game does, until `done` or a few seconds passed.
  bool PresentUntil(const std::function<bool()>& done) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (std::chrono::steady_clock::now() < end) {
      frame_ = nightcap::graphics::PresentOverlay(kWidth, kHeight);
      if (done()) return true;
      std::this_thread::sleep_for(std::chrono::milliseconds(4));
    }
    return false;
  }

  OverlayLayer Layer(std::size_t first, Item item) const {
    return frame_ == nullptr
               ? OverlayLayer{}
               : frame_->layers[first + static_cast<std::size_t>(item)];
  }
  bool Shown(Item item) const {
    const OverlayLayer layer = Layer(nightcap::overlay::kFirstItemLayer, item);
    return layer.bitmap != nullptr && layer.opacity > 0.9F;
  }

  static void Press(std::uint32_t code) {
    KeyInput key;
    key.scancode = code;
    key.height = kHeight;
    key.pressed = true;
    ASSERT_TRUE(nightcap::overlay::CurrentEditor()->OnKey(key));
    key.pressed = false;
    nightcap::overlay::CurrentEditor()->OnKey(key);
  }

  static void Click(const OverlayLayer& on) {
    PointerInput pointer;
    pointer.x = (static_cast<float>(on.x) +
                 static_cast<float>(on.bitmap->width) / 2.0F) /
                static_cast<float>(kWidth);
    pointer.y = (static_cast<float>(on.y) +
                 static_cast<float>(on.bitmap->height) / 2.0F) /
                static_cast<float>(kHeight);
    const auto editor = nightcap::overlay::CurrentEditor();
    editor->OnPointer(pointer);
    pointer.left = true;
    pointer.kind = PointerInput::Kind::kPress;
    editor->OnPointer(pointer);
    pointer.kind = PointerInput::Kind::kRelease;
    editor->OnPointer(pointer);
  }

  void WriteConfig(const std::string& text) const {
    std::ofstream(root_ / "config.yaml") << text;
    std::filesystem::permissions(root_ / "config.yaml",
                                 std::filesystem::perms::owner_read |
                                     std::filesystem::perms::owner_write);
  }
  std::string ReadConfig() const {
    std::ifstream file(root_ / "config.yaml");
    return {std::istreambuf_iterator<char>(file), {}};
  }

  std::filesystem::path root_;
  OverlayConfig config_;
  std::unique_ptr<ServerMonitor> monitor_;
  std::unique_ptr<ServerInfoOverlay> overlay_;
  std::shared_ptr<const OverlayFrame> frame_;
};

TEST_F(ServerInfoOverlayTest, ShowsTheStatsOnlyInAGame) {
  Start();
  ASSERT_TRUE(
      PresentUntil([] { return nightcap::graphics::HasOverlaySource(); }));
  const auto end =
      std::chrono::steady_clock::now() + std::chrono::milliseconds(600);
  EXPECT_FALSE(PresentUntil([&] {
                 return Shown(Item::kStats) ||
                        std::chrono::steady_clock::now() > end;
               }) &&
               Shown(Item::kStats));
  Join();
  EXPECT_TRUE(PresentUntil([&] { return Shown(Item::kStats); }));
  EXPECT_FALSE(Shown(Item::kLocation));
}

TEST_F(ServerInfoOverlayTest, NothingIsPresentedWithEveryOverlayOff) {
  config_.fps = false;
  WriteConfig("overlay:\n  fps: false\n");
  Start();
  Join();
  std::this_thread::sleep_for(std::chrono::milliseconds(300));
  EXPECT_FALSE(nightcap::graphics::HasOverlaySource());
}

TEST_F(ServerInfoOverlayTest, AClickedSlotTurnsOnAndIsSaved) {
  Start();
  Press(kF8);
  ASSERT_TRUE(PresentUntil([&] {
    const OverlayLayer slot =
        Layer(nightcap::overlay::kFirstSlotLayer, Item::kLocation);
    return Shown(Item::kStats) && slot.bitmap != nullptr && slot.opacity > 0.3F;
  }));
  Click(Layer(nightcap::overlay::kFirstSlotLayer, Item::kLocation));
  EXPECT_TRUE(PresentUntil([&] { return Shown(Item::kLocation); }));
  EXPECT_TRUE(PresentUntil([&] {
    return ReadConfig().find("location: true") != std::string::npos;
  })) << ReadConfig();
  EXPECT_NE(ReadConfig().find("fps: true"), std::string::npos);
}

TEST_F(ServerInfoOverlayTest, ASaveInTheLauncherAppliesWhilePlaying) {
  Start();
  Join();
  ASSERT_TRUE(PresentUntil([&] { return Shown(Item::kStats); }));
  WriteConfig("overlay:\n  fps: false\n  edit_key: f9\n");
  EXPECT_TRUE(
      PresentUntil([] { return !nightcap::graphics::HasOverlaySource(); }));
  EXPECT_EQ(nightcap::overlay::CurrentEditor()->key(), kF8 + 1);
}

TEST_F(ServerInfoOverlayTest, RestsOnceEveryOverlayIsSwitchedOff) {
  Start();
  Join();
  ASSERT_TRUE(PresentUntil([&] { return Shown(Item::kStats); }));
  WriteConfig("overlay:\n  fps: false\n");
  ASSERT_TRUE(
      PresentUntil([] { return !nightcap::graphics::HasOverlaySource(); }));
  const auto waits = [] {
    rusage used{};
    getrusage(RUSAGE_SELF, &used);
    return used.ru_nvcsw;
  };
  const long before = waits();
  std::this_thread::sleep_for(std::chrono::seconds(1));
  // Four idle ticks a second, against sixty while it fades.
  EXPECT_LT(waits() - before, 25);
}

TEST_F(ServerInfoOverlayTest, RefreshesAsOftenAsTheSettingSays) {
  config_.update_interval_ms = 250;
  WriteConfig("overlay:\n  fps: true\n  update_interval_ms: 250\n");
  Start();
  Join();
  ASSERT_TRUE(PresentUntil([&] { return Shown(Item::kStats); }));
  // The first number replaces the dash.
  const auto id = [&] {
    return Layer(nightcap::overlay::kFirstItemLayer, Item::kStats).bitmap->id;
  };
  const std::uint64_t dash = id();
  const auto started = std::chrono::steady_clock::now();
  EXPECT_TRUE(PresentUntil([&] { return id() != dash; }));
  EXPECT_LT(std::chrono::steady_clock::now() - started,
            std::chrono::milliseconds(900));
}

}  // namespace
}  // namespace mocktail::runtime
