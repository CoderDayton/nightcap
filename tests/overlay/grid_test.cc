#include "overlay/grid.h"

#include <gtest/gtest.h>

namespace nightcap::overlay {
namespace {

TEST(Grid, BothSidesOfTheViewMatch) {
  for (const std::uint32_t view : {1920U, 3440U, 1360U}) {
    for (std::int32_t at = 0; at < 300; at += 7) {
      const std::int32_t left = SnapToGrid(at, 100, view, 1.0F);
      const std::int32_t right = SnapToGrid(
          static_cast<std::int32_t>(view) - 100 - at, 100, view, 1.0F);
      EXPECT_EQ(left, static_cast<std::int32_t>(view) - 100 - right)
          << view << " " << at;
      EXPECT_TRUE((static_cast<std::int32_t>(view / 2) - left) % 24 == 0 ||
                  left == 0)
          << view << " " << at;
    }
  }
}

TEST(Grid, StaysInsideTheView) {
  EXPECT_EQ(SnapToGrid(-500, 100, 1000, 1.0F), 0);
  EXPECT_EQ(SnapToGrid(5000, 100, 1000, 1.0F), 900);
  EXPECT_EQ(SnapToGrid(10, 400, 300, 1.0F), 0);
}

}  // namespace
}  // namespace nightcap::overlay
