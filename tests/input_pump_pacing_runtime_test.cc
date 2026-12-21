// Drives the real PaceInputPump() against an SDL window, so the pacing
// decision is exercised end to end rather than only as pacer arithmetic.
// Runs on SDL's dummy video driver, so it needs no display.
#include <SDL3/SDL.h>
#include <gtest/gtest.h>

#include <cstdint>
#include <cstdlib>

#include "window/input_pump_pacer.h"
#include "window/window.h"

namespace mocktail {
namespace window {
namespace {

// Unthrottled presentation polls the engine as fast as
// runtime/engine_pump_rest allows, which takes a whole core. A window that
// presents nothing must fall back to the 240 Hz pacer. The stub window cannot
// present, so NightcapDrawingGateTest covers the drawing side.
TEST(InputPumpPacingRuntimeTest, UnthrottledIdleWindowPacesThePump) {
  ASSERT_EQ(setenv("MOCKTAIL_VSYNC", "off", 1), 0);
  ASSERT_EQ(setenv("MOCKTAIL_ENABLE_TEST_GRAPHICS_STUBS", "1", 1), 0);
  ASSERT_TRUE(Init(320, 180, "input pump pacing test"));
  ASSERT_TRUE(UnthrottledPresentationRequested());

  constexpr int kTicks = 60;
  uint64_t slept_ns = 0;
  for (int tick = 0; tick < kTicks; ++tick) {
    PumpEvents();
    slept_ns += PaceInputPump();
  }
  Shutdown();

  EXPECT_GT(slept_ns, 0U) << "an idle window polls the engine at full speed";
}

// Without an explicit present_mode, eglSwapInterval stays a successful no-op,
// as it was before present_mode existed. Needs no window.
TEST(SwapIntervalTest, AutoPresentModeAcceptsSwapIntervalAsNoOp) {
  ASSERT_EQ(unsetenv("MOCKTAIL_PRESENT_MODE"), 0);
  EXPECT_TRUE(SetSwapInterval(0));
  EXPECT_TRUE(SetSwapInterval(1));
}

// The present mode policy is cached process-wide on first use, so a second
// Init in this binary reports the mode selected above. The throttled cadence
// is covered by the pacer's own arithmetic tests.

}  // namespace
}  // namespace window
}  // namespace mocktail
