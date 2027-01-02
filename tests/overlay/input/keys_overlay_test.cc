#include "overlay/input/keys_overlay.h"

#include <gtest/gtest.h>

#include <chrono>
#include <cmath>
#include <functional>
#include <thread>

namespace nightcap::overlay {
namespace {

using graphics::OverlayPiece;
using graphics::OverlayPieces;

std::optional<TextMask> Block(const std::string& text, float size) {
  TextMask mask;
  mask.width = static_cast<std::uint32_t>(
      std::ceil(static_cast<float>(text.size()) * size * 0.6F));
  mask.height = static_cast<std::uint32_t>(std::ceil(size));
  mask.alpha.assign(std::size_t{mask.width} * mask.height, 255);
  return mask;
}

bool Inside(const OverlayPiece& piece, std::uint32_t width,
            std::uint32_t height, bool from) {
  const std::int32_t x = from ? piece.from_x : piece.x,
                     y = from ? piece.from_y : piece.y;
  return x >= 0 && y >= 0 &&
         static_cast<std::uint32_t>(x) + piece.width <= width &&
         static_cast<std::uint32_t>(y) + piece.height <= height;
}

TEST(KeysPictureTest, EveryPieceIsInsideTheBitmapAndTheOverlay) {
  for (const KeyStyle style :
       {KeyStyle::kKeycaps, KeyStyle::kOutline, KeyStyle::kPill}) {
    for (const KeyPreset preset :
         {KeyPreset::kMovement, KeyPreset::kAction, KeyPreset::kFull}) {
      for (const float scale : {0.5F, 1.0F, 1.35F, 2.5F}) {
        SCOPED_TRACE(testing::Message()
                     << static_cast<int>(style) << ' '
                     << static_cast<int>(preset) << ' ' << scale);
        const auto picture =
            PaintKeys({style, preset, MouseParts::kMovement, scale}, Block, 1);
        ASSERT_TRUE(picture);
        std::vector<OverlayPiece> pieces{*picture->dot};
        for (const KeysPicture::Lit& lit : picture->lit)
          pieces.push_back(lit.piece);
        for (const OverlayPiece& piece : pieces) {
          EXPECT_GT(piece.width * piece.height, 0U);
          EXPECT_TRUE(Inside(piece, picture->bitmap->width,
                             picture->bitmap->height, true));
          EXPECT_TRUE(
              Inside(piece, picture->size.width, picture->size.height, false));
        }
      }
    }
  }
}

TEST(KeysPictureTest, ThePresetAndTheMousePickWhatIsThere) {
  const auto count = [](KeyPreset preset, MouseParts mouse) {
    return PaintKeys({KeyStyle::kKeycaps, preset, mouse}, Block, 1)->lit.size();
  };
  EXPECT_EQ(count(KeyPreset::kMovement, MouseParts::kOff), 5U);
  EXPECT_EQ(count(KeyPreset::kAction, MouseParts::kOff), 9U);
  EXPECT_EQ(count(KeyPreset::kFull, MouseParts::kOff), 16U);
  EXPECT_EQ(count(KeyPreset::kFull, MouseParts::kClicks), 19U);
  EXPECT_FALSE(PaintKeys({.mouse = MouseParts::kClicks}, Block, 1)->dot);
  EXPECT_FALSE(PaintKeys({}, {}, 1));
}

class LiveKeysTest : public ::testing::Test {
 protected:
  LiveKeysTest() {
    feed_->Watch(true, true);
    pose_->wanted = true;
    pose_->shown = 1.0F;
    live_.Step(0.0F, pieces_);
    rest_ = pieces_->size();
  }

  std::shared_ptr<Feed> feed_ = std::make_shared<Feed>([] {}, [] {});
  std::shared_ptr<KeysPose> pose_ = std::make_shared<KeysPose>();
  LiveKeys live_{*PaintKeys({}, Block, 1), pose_, feed_};
  OverlayPieces pieces_;
  std::size_t rest_ = 0;
};

TEST_F(LiveKeysTest, AHeldKeyIsLitAndNeedsNoMoreFrames) {
  EXPECT_EQ(rest_, 2U);
  feed_->Press(26, true, false);
  EXPECT_FALSE(live_.Step(0.01F, pieces_));
  ASSERT_EQ(pieces_->size(), rest_ + 1);
  EXPECT_FLOAT_EQ((*pieces_)[1].opacity, 1.0F);
  const OverlayPieces held = pieces_;
  live_.Step(0.01F, pieces_);
  EXPECT_EQ(pieces_, held);
}

TEST_F(LiveKeysTest, AQuickTapIsShownThenFades) {
  feed_->Press(26, true, false);
  feed_->Press(26, false, false);
  EXPECT_TRUE(live_.Step(0.01F, pieces_));
  EXPECT_FLOAT_EQ((*pieces_)[1].opacity, 1.0F);
  EXPECT_TRUE(live_.Step(0.05F, pieces_));
  EXPECT_LT((*pieces_)[1].opacity, 1.0F);
  live_.Step(0.2F, pieces_);
  EXPECT_FALSE(live_.Step(0.2F, pieces_));
  EXPECT_EQ(pieces_->size(), rest_);
}

TEST_F(LiveKeysTest, TheDotGoesWithTheMouseStaysInItsRingAndComesBack) {
  const OverlayPiece rest = pieces_->back();
  feed_->Move(40.0F, 0.0F);
  live_.Step(0.008F, pieces_);
  EXPECT_GT(pieces_->back().x, rest.x);
  EXPECT_EQ(pieces_->back().y, rest.y);
  for (int i = 0; i < 100; ++i) {
    feed_->Move(5000.0F, 0.0F);
    live_.Step(0.008F, pieces_);
  }
  EXPECT_LE(pieces_->back().x - rest.x, 18);
  EXPECT_GE(pieces_->back().x - rest.x, 16);
  int frames = 0;
  while (live_.Step(0.008F, pieces_)) ASSERT_LT(++frames, 200);
  EXPECT_EQ(pieces_->back(), rest);
}

TEST_F(LiveKeysTest, FadesOutToNothing) {
  pose_->wanted = false;
  EXPECT_TRUE(live_.Step(0.1F, pieces_));
  EXPECT_LT(pieces_->front().opacity, 1.0F);
  live_.Step(0.2F, pieces_);
  EXPECT_TRUE(pieces_->empty());
}

class KeysOverlayTest : public ::testing::Test {
 protected:
  ~KeysOverlayTest() override { graphics::SetOverlaySource(nullptr); }

  // Its own thread draws, so frames go by until it has.
  bool Until(const std::function<bool()>& done) {
    for (int i = 0; i < 500; ++i) {
      stack_->NoteView(1920, 1080, 1.0F);
      if (done()) return true;
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return false;
  }
  std::size_t Draws() const {
    const auto frame = stack_->Frame();
    return frame == nullptr
               ? 0
               : graphics::DrawCount(frame->layers[LayerOf(Item::kKeys)]);
  }

  std::shared_ptr<Stack> stack_ = Stack::Create();
  KeysOverlay keys_{stack_, Block};
};

TEST_F(KeysOverlayTest, OffItLeavesTheRendererAlone) {
  keys_.Apply({});
  keys_.SetInGame(true);
  EXPECT_EQ(graphics::CurrentOverlaySource(), nullptr);
  EXPECT_EQ(CurrentFeed(), nullptr);
}

TEST_F(KeysOverlayTest, ShowsInAGameAndLightsWhatIsPressed) {
  keys_.Apply({.on = true});
  EXPECT_EQ(Draws(), 0U);
  keys_.SetInGame(true);
  ASSERT_TRUE(Until([&] { return Draws() == 2; }));
  CurrentFeed()->Press(26, true, false);
  stack_->NoteView(1920, 1080, 1.0F);
  EXPECT_EQ(Draws(), 3U);
  const Rect at = *stack_->Where(Item::kKeys);
  EXPECT_EQ(at.x, 24);
  EXPECT_EQ(at.y + static_cast<std::int32_t>(at.height), 1080 - 24);
  keys_.SetInGame(false);
  // No frame at all, or the renderer composites nothing over every menu frame.
  EXPECT_TRUE(Until([&] { return stack_->Frame() == nullptr; }));
  EXPECT_FALSE(CurrentFeed()->watching());
  keys_.SetInGame(true);
  EXPECT_TRUE(Until([&] { return Draws() >= 2; }));
}

TEST_F(KeysOverlayTest, GoesAwayWhenSwitchedOff) {
  keys_.SetInGame(true);
  keys_.Apply({.on = true});
  ASSERT_TRUE(Until([&] { return Draws() == 2; }));
  const Rect at = *stack_->Where(Item::kKeys);
  EXPECT_EQ(at.y + static_cast<std::int32_t>(at.height), 1080 - 24);
  keys_.Apply({});
  EXPECT_EQ(CurrentFeed(), nullptr);
  EXPECT_EQ(graphics::CurrentOverlaySource(), nullptr);
  EXPECT_FALSE(stack_->Where(Item::kKeys));
}

TEST_F(KeysOverlayTest, WhileOffItIsAnOutlineInEditModeAndNothingInTheGame) {
  const auto slot = [&] {
    const auto frame = stack_->Frame();
    const auto at = kFirstSlotLayer + static_cast<std::size_t>(Item::kKeys);
    return frame == nullptr ? graphics::OverlayLayer{} : frame->layers[at];
  };
  stack_->SetOn(Item::kKeys, false);
  keys_.SetInGame(true);
  const auto editor = stack_->Attach([] {});
  stack_->Edit(EditLook{});
  keys_.Apply({});
  ASSERT_TRUE(Until(
      [&] { return slot().bitmap != nullptr && slot().opacity > 0.59F; }));
  EXPECT_EQ(stack_->Frame()->layers[LayerOf(Item::kKeys)].bitmap, nullptr);
  const Rect at = *stack_->Where(Item::kKeys);
  EXPECT_EQ(slot().bitmap->width, at.width);
  EXPECT_EQ(slot().y, at.y);
  stack_->Edit(std::nullopt);
  keys_.Apply({});
  EXPECT_EQ(CurrentFeed(), nullptr);
  EXPECT_TRUE(Until([&] { return stack_->Frame() == nullptr; }));
}

TEST_F(KeysOverlayTest, ANewKeyboardLayoutRedrawsIt) {
  keys_.SetInGame(true);
  keys_.Apply({.on = true});
  ASSERT_TRUE(Until([&] { return Draws() == 2; }));
  const auto before = stack_->Frame()->layers[LayerOf(Item::kKeys)].bitmap;
  const Letters usual = CurrentLetters();
  CurrentFeed()->Relabel({'z', 'q', 's', 'd', 'a', 'e', 'r', 'f'});
  EXPECT_TRUE(Until([&] {
    return stack_->Frame()->layers[LayerOf(Item::kKeys)].bitmap != before;
  }));
  SetLetters(usual);
}

}  // namespace
}  // namespace nightcap::overlay
