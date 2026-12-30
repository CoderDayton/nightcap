#include "overlay/spot.h"

#include <gtest/gtest.h>

namespace nightcap::overlay {
namespace {

constexpr Size kItem{100, 40};

TEST(Spot, GoesBackToWhereItWasDropped) {
  const Size view{1920, 1080};
  for (const Rect at : {Rect{0, 0, 100, 40}, Rect{910, 520, 100, 40},
                        Rect{1820, 1040, 100, 40}, Rect{37, 611, 100, 40}}) {
    EXPECT_EQ(PlaceAt(SpotOf(at, view, 1.0F), kItem, view, 1.0F), at)
        << at.x << "," << at.y;
  }
}

TEST(Spot, KeepsItsDistanceFromTheClosestEdge) {
  const Spot corner = SpotOf({1796, 1016, 100, 40}, {1920, 1080}, 1.0F);
  EXPECT_EQ(PlaceAt(corner, kItem, {1280, 720}, 1.0F),
            (Rect{1156, 656, 100, 40}));
  EXPECT_EQ(PlaceAt(corner, {200, 80}, {3840, 2160}, 2.0F),
            (Rect{3592, 2032, 200, 80}));
  const Spot middle = SpotOf({910, 24, 100, 40}, {1920, 1080}, 1.0F);
  EXPECT_EQ(PlaceAt(middle, {60, 40}, {1280, 720}, 1.0F),
            (Rect{610, 24, 60, 40}));
}

TEST(Spot, StaysInsideASmallerView) {
  const Spot spot = SpotOf({500, 300, 100, 40}, {1920, 1080}, 1.0F);
  EXPECT_EQ(PlaceAt(spot, kItem, {320, 200}, 1.0F).x, 220);
  EXPECT_EQ(PlaceAt(spot, {400, 40}, {320, 200}, 1.0F).x, 0);
}

TEST(Spot, HoldsACornerWhileTheItemChangesSize) {
  const Rect at{500, 300, 100, 40};
  const Size view{1000, 600};
  EXPECT_EQ(PlaceAt(SpotHolding(at, Corner::kTopLeft, view, 2.0F), {200, 80},
                    view, 2.0F),
            (Rect{500, 300, 200, 80}));
  EXPECT_EQ(PlaceAt(SpotHolding(at, Corner::kBottomRight, view, 1.0F),
                    {200, 80}, view, 1.0F),
            (Rect{400, 260, 200, 80}));
}

TEST(Spot, HoldsTheMiddleUntilTheScreensEdgeIsInTheWay) {
  const Size view{1000, 600};
  const Spot spot = SpotHolding({500, 300, 100, 40}, std::nullopt, view, 2.0F);
  EXPECT_EQ(PlaceAt(spot, {200, 80}, view, 2.0F), (Rect{450, 280, 200, 80}));
  EXPECT_EQ(PlaceAt(spot, {50, 20}, view, 2.0F), (Rect{525, 310, 50, 20}));
  const Spot corner = SpotHolding({0, 560, 100, 40}, std::nullopt, view, 1.0F);
  EXPECT_EQ(PlaceAt(corner, {200, 80}, view, 1.0F), (Rect{0, 520, 200, 80}));
}

}  // namespace
}  // namespace nightcap::overlay
