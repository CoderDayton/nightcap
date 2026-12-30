#include "overlay/stack.h"

#include <gtest/gtest.h>

#include <memory>

namespace nightcap::overlay {
namespace {

graphics::OverlayLayer Layer(std::uint64_t id, std::int32_t x) {
  auto bitmap = std::make_shared<graphics::OverlayBitmap>();
  bitmap->id = id;
  bitmap->width = bitmap->height = 1;
  bitmap->rgba.assign(4, 0);
  return {bitmap, x, 0, 1.0F};
}

class StackTest : public ::testing::Test {
 protected:
  void TearDown() override { graphics::SetOverlaySource(nullptr); }

  std::shared_ptr<Stack> stack_ = Stack::Create();
};

TEST_F(StackTest, IsTheSourceOnlyWhileSomethingIsAttached) {
  EXPECT_EQ(graphics::CurrentOverlaySource(), nullptr);
  auto first = stack_->Attach([] {});
  auto second = stack_->Attach([] {});
  first.reset();
  EXPECT_EQ(graphics::CurrentOverlaySource(), stack_);
  second.reset();
  EXPECT_EQ(graphics::CurrentOverlaySource(), nullptr);
}

TEST_F(StackTest, ItemsKeepTheirLayerWhenOthersComeAndGo) {
  const ItemLayer stats{Item::kStats, Layer(1, 10)};
  stack_->Show(stats);
  ASSERT_NE(stack_->Frame(), nullptr);
  EXPECT_EQ(stack_->Frame()->layers[LayerOf(Item::kLocation)].bitmap, nullptr);
  EXPECT_EQ(stack_->Frame()->layers[LayerOf(Item::kStats)].x, 10);
  const ItemLayer location{Item::kLocation, Layer(2, 20)};
  stack_->Show(location);
  EXPECT_EQ(stack_->Frame()->layers[LayerOf(Item::kLocation)].x, 20);
  EXPECT_EQ(stack_->Frame()->layers[LayerOf(Item::kStats)].x, 10);
  const ItemLayer none[] = {{Item::kLocation, {}}, {Item::kStats, {}}};
  stack_->Show(none, 2);
  EXPECT_EQ(stack_->Frame(), nullptr);
}

TEST_F(StackTest, ShowingTheSameThingAgainKeepsTheFrame) {
  const ItemLayer stats{Item::kStats, Layer(1, 10)};
  stack_->Show(stats);
  const auto frame = stack_->Frame();
  stack_->Show(stats);
  EXPECT_EQ(stack_->Frame(), frame);
}

TEST_F(StackTest, TellsEveryOverlayWhenTheViewChanges) {
  int first = 0, second = 0;
  const auto one = stack_->Attach([&] { ++first; });
  auto two = stack_->Attach([&] { ++second; });
  stack_->NoteView(1280, 720, 1.0F);
  stack_->NoteView(1280, 720, 1.0F);
  EXPECT_EQ(first, 1);
  EXPECT_EQ(second, 1);
  two.reset();
  stack_->NoteView(1280, 720, 1.5F);
  EXPECT_EQ(first, 2);
  EXPECT_EQ(second, 1);
  EXPECT_EQ(stack_->width(), 1280U);
  EXPECT_EQ(stack_->height(), 720U);
  EXPECT_FLOAT_EQ(stack_->scale(), 1.5F);
}

TEST_F(StackTest, CountsFramesFromTheFirstOverlayAttached) {
  auto one = stack_->Attach([] {});
  stack_->NoteView(1280, 720, 1.0F);
  const auto two = stack_->Attach([] {});
  EXPECT_EQ(stack_->presented(), 1U);
  one.reset();
  EXPECT_EQ(stack_->presented(), 1U);
}

TEST_F(StackTest, StartsTheFrameCountOverAfterEverythingWasOff) {
  auto one = stack_->Attach([] {});
  stack_->NoteView(1280, 720, 1.0F);
  one.reset();
  one = stack_->Attach([] {});
  EXPECT_EQ(stack_->presented(), 0U);
}

}  // namespace
}  // namespace nightcap::overlay
