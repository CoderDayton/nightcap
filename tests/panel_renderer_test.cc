#include "plugins/nightcap/panel_renderer.h"

#include <gtest/gtest.h>
#include <png.h>
#include <stdlib.h>

#include <array>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <thread>

#include "runtime/hud_font.h"
#include "runtime/hud_panel_layers.h"

namespace nightcap::plugins {
namespace {

namespace fs = std::filesystem;
using std::chrono::milliseconds;
using mocktail::runtime::HudPanelLayers;

std::string EncodePng(int width, int height, std::array<std::uint8_t, 4> rgba) {
  std::vector<std::uint8_t> pixels;
  for (int i = 0; i < width * height; ++i) pixels.insert(pixels.end(), rgba.begin(), rgba.end());
  png_image image{};
  image.version = PNG_IMAGE_VERSION;
  image.width = width;
  image.height = height;
  image.format = PNG_FORMAT_RGBA;
  png_alloc_size_t size = 0;
  EXPECT_TRUE(png_image_write_to_memory(&image, nullptr, &size, 0, pixels.data(), 0, nullptr));
  std::string out(size, '\0');
  EXPECT_TRUE(png_image_write_to_memory(&image, out.data(), &size, 0, pixels.data(), 0, nullptr));
  out.resize(size);
  return out;
}

panel::HudPanel Panel(const nlohmann::json& params) {
  std::string error;
  auto parsed = panel::ParseHudPanel(params, &error);
  EXPECT_TRUE(parsed.has_value()) << error;
  return parsed.value_or(panel::HudPanel{});
}

std::vector<MocktailTextOverlayFrameInfo> Layers() {
  std::array<MocktailTextOverlayFrameInfo, 8> frames{};
  const std::uint32_t count = HudPanelLayers::Query(frames.data(), frames.size());
  return {frames.begin(), frames.begin() + count};
}

bool WaitFor(const std::function<bool()>& done, milliseconds timeout = milliseconds(3000)) {
  const auto until = std::chrono::steady_clock::now() + timeout;
  while (std::chrono::steady_clock::now() < until) {
    if (done()) return true;
    std::this_thread::sleep_for(milliseconds(5));
  }
  return done();
}

TEST(PanelRendererTest, DecodesSmallPngsOnly) {
  panel::Image image;
  std::string error;
  ASSERT_TRUE(DecodePng(EncodePng(2, 3, {10, 20, 30, 255}), &image, &error)) << error;
  EXPECT_EQ(image.width, 2);
  EXPECT_EQ(image.height, 3);
  EXPECT_EQ(image.rgba[1], 20);
  EXPECT_FALSE(DecodePng("not a png", &image, &error));
  EXPECT_NE(error.find("not a PNG"), std::string::npos);
  EXPECT_FALSE(DecodePng(EncodePng(257, 1, {0, 0, 0, 255}), &image, &error));
  EXPECT_NE(error.find("257x1"), std::string::npos) << error;
}

TEST(PanelRendererTest, ExpensiveDrawsAreSpacedOut) {
  EXPECT_EQ(NextDrawDelay(milliseconds(1), milliseconds(100)), milliseconds(100));
  EXPECT_EQ(NextDrawDelay(milliseconds(2), milliseconds(100)), milliseconds(100));
  EXPECT_EQ(NextDrawDelay(milliseconds(4), milliseconds(100)), milliseconds(200));
}

TEST(PanelRendererTest, FontsFollowWeightFamilyAndScale) {
  auto glyphs = MakeTtfGlyphs();
  const panel::Font body{panel::Family::kDefault, panel::Weight::kMedium, 14};
  const int line = glyphs->LineHeight(body, 1);
  if (line <= 0) GTEST_SKIP() << "no font found";
  panel::AlphaMask one, two, bold, narrow, wide;
  ASSERT_TRUE(glyphs->Render("Hello", body, 1, &one));
  EXPECT_EQ(one.height, line);
  EXPECT_GT(one.width, 0);
  ASSERT_TRUE(glyphs->Render("Hello", body, 2, &two));
  EXPECT_NEAR(two.width, one.width * 2, 3);
  ASSERT_TRUE(glyphs->Render("Hello", {panel::Family::kDefault, panel::Weight::kBold, 14}, 1,
                             &bold));
  EXPECT_GE(bold.width, one.width);
  const panel::Font mono{panel::Family::kMono, panel::Weight::kRegular, 14};
  ASSERT_TRUE(glyphs->Render("iiii", mono, 1, &narrow));
  ASSERT_TRUE(glyphs->Render("MMMM", mono, 1, &wide));
  EXPECT_NEAR(narrow.width, wide.width, 1);
}

TEST(PanelRendererTest, LongTextStopsAtThePanelWidth) {
  auto glyphs = MakeTtfGlyphs();
  const panel::Font big{panel::Family::kDefault, panel::Weight::kBold, 64};
  if (glyphs->LineHeight(big, 2) <= 0) GTEST_SKIP() << "no font found";
  panel::AlphaMask mask;
  ASSERT_TRUE(glyphs->Render(std::string(panel::kMaxTextBytes, 'W'), big, 2, &mask));
  EXPECT_LE(mask.width, panel::kHudMaxWidth * 2);
}

// Sleeps on its first use, as opening real fonts can.
TEST(PanelRendererTest, TextUsesTheFontPickedInSettings) {
  const std::string mono =
      mocktail::runtime::HudFontPath("BuilderMono-Regular.otf", "monospace", 80);
  if (mono.empty()) GTEST_SKIP() << "no monospace font found";
  char pattern[] = "/tmp/nightcap-panel-font-XXXXXX";
  ASSERT_NE(mkdtemp(pattern), nullptr);
  const fs::path overlay = pattern;
  fs::create_directories(overlay / "content" / "fonts");
  fs::copy_file(mono, overlay / "content" / "fonts" / "BuilderSans-Medium.otf");
  ASSERT_EQ(setenv("MOCKTAIL_FONT_OVERLAY_DIR", overlay.c_str(), 1), 0);
  unsetenv("MOCKTAIL_ASSET_OVERLAY");

  const panel::Font body{panel::Family::kDefault, panel::Weight::kMedium, 14};
  panel::AlphaMask narrow, wide;
  {
    auto glyphs = MakeTtfGlyphs();
    ASSERT_TRUE(glyphs->Render("iiii", body, 1, &narrow));
    ASSERT_TRUE(glyphs->Render("MMMM", body, 1, &wide));
    EXPECT_NEAR(narrow.width, wide.width, 1);
  }
  ASSERT_EQ(setenv("MOCKTAIL_ASSET_OVERLAY", "0", 1), 0);
  {
    auto glyphs = MakeTtfGlyphs();
    ASSERT_TRUE(glyphs->Render("iiii", body, 1, &narrow));
    ASSERT_TRUE(glyphs->Render("MMMM", body, 1, &wide));
    EXPECT_LT(narrow.width + 4, wide.width);
  }
  unsetenv("MOCKTAIL_ASSET_OVERLAY");
  unsetenv("MOCKTAIL_FONT_OVERLAY_DIR");
  std::error_code ignored;
  fs::remove_all(overlay, ignored);
}

TEST(PanelRendererTest, OpeningAFontWaitsForTheFaceLock) {
  auto glyphs = MakeTtfGlyphs();
  const panel::Font body{panel::Family::kDefault, panel::Weight::kRegular, 13};
  std::atomic<bool> done{false};
  std::thread opener;
  {
    std::lock_guard<std::mutex> held(mocktail::runtime::TtfFaceLock());
    opener = std::thread([&] {
      panel::AlphaMask mask;
      glyphs->Render("x", body, 1, &mask);
      done = true;
    });
    std::this_thread::sleep_for(milliseconds(150));
    EXPECT_FALSE(done.load());
  }
  opener.join();
  EXPECT_TRUE(done.load());
}

class SlowFirstGlyphs : public panel::GlyphSource {
 public:
  int LineHeight(const panel::Font&, float) override {
    if (!warm_) std::this_thread::sleep_for(milliseconds(20));
    warm_ = true;
    return 10;
  }
  bool Render(std::string_view, const panel::Font&, float, panel::AlphaMask*) override {
    return false;
  }

 private:
  bool warm_ = false;
};

class PanelRendererDrawTest : public ::testing::Test {
 protected:
  void SetUp() override {
    char pattern[] = "/tmp/nightcap-panel-renderer-XXXXXX";
    ASSERT_NE(mkdtemp(pattern), nullptr);
    root_ = pattern;
    fs::create_directories(root_ / "maker");
    std::ofstream(root_ / "maker" / "icon.png") << EncodePng(4, 4, {255, 0, 0, 255});
  }
  void TearDown() override {
    renderer_.reset();
    std::error_code ignored;
    fs::remove_all(root_, ignored);
  }
  void Start(std::unique_ptr<panel::GlyphSource> glyphs = MakeTtfGlyphs()) {
    PanelRenderer::Options options;
    options.plugins_dir = root_;
    options.viewport = [this] {
      ++viewport_calls_;
      return PanelViewport{800, 600, 1.0F};
    };
    options.glyphs = std::move(glyphs);
    options.log = [this](std::string_view line) {
      std::lock_guard<std::mutex> lock(mutex_);
      log_ += std::string(line) + "\n";
    };
    renderer_ = std::make_unique<PanelRenderer>(std::move(options));
  }
  std::string Log() {
    std::lock_guard<std::mutex> lock(mutex_);
    return log_;
  }
  fs::path root_;
  std::unique_ptr<PanelRenderer> renderer_;
  std::mutex mutex_;
  std::string log_;
  std::atomic<int> viewport_calls_{0};
};

TEST_F(PanelRendererDrawTest, IdleWithNoPanels) {
  Start();
  std::this_thread::sleep_for(milliseconds(600));
  EXPECT_LE(viewport_calls_.load(), 1);
}

TEST_F(PanelRendererDrawTest, TheFirstDrawsCostDoesNotDelayTheNext) {
  Start(std::make_unique<SlowFirstGlyphs>());
  nlohmann::json params = {{"titleBar", false}, {"anchor", "top-left"},
                           {"body", {{"type", "divider"}}}};
  renderer_->Show("maker", "Maker", "hud-1", Panel(params));
  ASSERT_TRUE(WaitFor([] { return Layers().size() == 1; })) << Log();
  params["x"] = 40;
  renderer_->Show("maker", "Maker", "hud-1", Panel(params));
  // The slow first draw would hold the next one back by 50 times its cost.
  EXPECT_TRUE(WaitFor([] { return !Layers().empty() && Layers()[0].x == 52; },
                      milliseconds(400)))
      << Log();
}

TEST_F(PanelRendererDrawTest, APanelOverTheLayerLimitWaitsForRoom) {
  Start();
  const nlohmann::json params = {{"titleBar", false}, {"body", {{"type", "divider"}}}};
  for (std::size_t i = 0; i <= HudPanelLayers::kMaxLayers; ++i) {
    renderer_->Show("p" + std::to_string(i), "P", "hud-1", Panel(params));
  }
  ASSERT_TRUE(WaitFor([] { return Layers().size() == HudPanelLayers::kMaxLayers; }))
      << Log();
  ASSERT_TRUE(WaitFor([this] { return Log().find("not shown") != std::string::npos; }))
      << Log();
  renderer_->Close("p0", "hud-1");
  EXPECT_TRUE(WaitFor([] { return Layers().size() == HudPanelLayers::kMaxLayers; }))
      << Log();
  EXPECT_TRUE(WaitFor([this] {
    return Log().find("panel p6/hud-1 drawn in") != std::string::npos;
  })) << Log();
}

TEST_F(PanelRendererDrawTest, DrawsPlacesThrottlesAndCloses) {
  Start();
  const nlohmann::json plain = {{"titleBar", false},
                                {"style", {{"background", "#00000000"}, {"padding", 0}}}};
  nlohmann::json params = plain;
  params["anchor"] = "top-left";
  params["body"] = {{"type", "image"}, {"file", "icon.png"}};
  renderer_->Show("maker", "Maker", "hud-1", Panel(params));
  ASSERT_TRUE(WaitFor([] { return Layers().size() == 1; })) << Log();
  const MocktailTextOverlayFrameInfo first = Layers()[0];
  EXPECT_EQ(first.x, 12);
  EXPECT_EQ(first.y, 12);
  EXPECT_EQ(first.width, 4U);
  EXPECT_EQ(first.coordinate_width, 800U);
  std::vector<std::uint8_t> rgba(first.rgba_bytes);
  ASSERT_TRUE(HudPanelLayers::Copy(first.revision, rgba.data(), rgba.size()));
  EXPECT_EQ(rgba[0], 255);
  EXPECT_EQ(rgba[3], 255);
  EXPECT_NE(Log().find("panel maker/hud-1 drawn in"), std::string::npos) << Log();

  params["x"] = 40;
  const auto moved_at = std::chrono::steady_clock::now();
  renderer_->Show("maker", "Maker", "hud-1", Panel(params));
  ASSERT_TRUE(WaitFor([] { return !Layers().empty() && Layers()[0].x == 52; })) << Log();
  EXPECT_GE(std::chrono::steady_clock::now() - moved_at, milliseconds(60));

  renderer_->Close("maker", "hud-1");
  EXPECT_TRUE(Layers().empty());
  EXPECT_NE(Log().find("panel maker/hud-1 closed after 2 draws"), std::string::npos) << Log();
}

TEST_F(PanelRendererDrawTest, AMissingImageIsLoggedNotFatal) {
  Start();
  nlohmann::json params = {{"body", {{"type", "column"}, {"children", nlohmann::json::array({
      {{"type", "image"}, {"file", "nope.png"}}, {{"type", "divider"}}})}}}};
  renderer_->Show("maker", "Maker", "hud-2", Panel(params));
  ASSERT_TRUE(WaitFor([] { return Layers().size() == 1; })) << Log();
  EXPECT_NE(Log().find("image nope.png is not shown"), std::string::npos) << Log();
  renderer_.reset();
  EXPECT_TRUE(Layers().empty());
  EXPECT_NE(Log().find("panel maker/hud-2 stopped after 1 draws"), std::string::npos) << Log();
}

}
}
