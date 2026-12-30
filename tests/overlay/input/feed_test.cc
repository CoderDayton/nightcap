#include "overlay/input/feed.h"

#include <gtest/gtest.h>

namespace nightcap::overlay {
namespace {

constexpr std::uint32_t kW = 26, kLeftShift = 225, kRightShift = 229;

std::uint32_t Bit(Key key) { return 1U << static_cast<unsigned>(key); }

class FeedTest : public ::testing::Test {
 protected:
  FeedTest() { feed_.Watch(true, true); }

  int stirs_ = 0;
  int relabels_ = 0;
  Feed feed_{[this] { ++stirs_; }, [this] { ++relabels_; }};
};

TEST_F(FeedTest, KnowsTheKeysItShows) {
  EXPECT_EQ(KeyOf(kW), Key::kW);
  EXPECT_EQ(KeyOf(4), Key::kA);
  EXPECT_EQ(KeyOf(33), Key::kFour);
  EXPECT_EQ(KeyOf(kRightShift), Key::kShift);
  EXPECT_FALSE(KeyOf(41));
}

TEST_F(FeedTest, ATapShorterThanAFrameIsStillSeen) {
  feed_.Press(kW, true, false);
  feed_.Press(kW, false, false);
  const Feed::Taken taken = feed_.Take();
  EXPECT_EQ(taken.held, 0U);
  EXPECT_EQ(taken.tapped, Bit(Key::kW));
  EXPECT_EQ(feed_.Take().tapped, 0U);
}

TEST_F(FeedTest, EitherShiftKeepsItHeld) {
  feed_.Press(kLeftShift, true, false);
  feed_.Press(kRightShift, true, false);
  feed_.Press(kLeftShift, false, false);
  EXPECT_EQ(feed_.Take().held, Bit(Key::kShift));
  feed_.Press(kRightShift, false, false);
  EXPECT_EQ(feed_.Take().held, 0U);
}

TEST_F(FeedTest, TypingShowsNothingAndLetsGoOfTheKeys) {
  feed_.Press(kW, true, false);
  feed_.Click(1, true);
  feed_.Take();
  feed_.Press(4, true, true);
  const Feed::Taken taken = feed_.Take();
  EXPECT_EQ(taken.held, Bit(Key::kLeftButton));
  EXPECT_EQ(taken.tapped, 0U);
}

TEST_F(FeedTest, AddsUpTheMouseUntilTheNextFrame) {
  feed_.Move(3.0F, -1.0F);
  feed_.Move(2.0F, -1.0F);
  const Feed::Taken taken = feed_.Take();
  EXPECT_FLOAT_EQ(taken.x, 5.0F);
  EXPECT_FLOAT_EQ(taken.y, -2.0F);
  EXPECT_FLOAT_EQ(feed_.Take().x, 0.0F);
}

TEST_F(FeedTest, TakesNothingInWhileUnwatched) {
  feed_.Press(kW, true, false);
  feed_.Watch(false, true);
  stirs_ = 0;
  feed_.Press(kW, true, false);
  feed_.Click(1, true);
  feed_.Scroll();
  feed_.Move(5.0F, 5.0F);
  const Feed::Taken taken = feed_.Take();
  EXPECT_EQ(taken.held | taken.tapped, 0U);
  EXPECT_FLOAT_EQ(taken.x, 0.0F);
  EXPECT_EQ(stirs_, 0);
}

TEST_F(FeedTest, TheMouseWakesNothingWithoutItsMovementShown) {
  feed_.Watch(true, false);
  stirs_ = 0;
  feed_.Move(5.0F, 5.0F);
  EXPECT_EQ(stirs_, 0);
  feed_.Click(3, true);
  EXPECT_EQ(stirs_, 1);
}

TEST_F(FeedTest, LabelsFollowTheKeyboardLayout) {
  const Letters usual = CurrentLetters();
  feed_.Relabel({'z', 'q', 's', 'd', 'a', 'e', 'r', '\0'});
  EXPECT_EQ(CurrentLetters(),
            (Letters{'Z', 'Q', 'S', 'D', 'A', 'E', 'R', 'F'}));
  EXPECT_EQ(relabels_, 1);
  feed_.Relabel({'z', 'q', 's', 'd', 'a', 'e', 'r', '\0'});
  EXPECT_EQ(relabels_, 1);
  SetLetters(usual);
}

}  // namespace
}  // namespace nightcap::overlay
