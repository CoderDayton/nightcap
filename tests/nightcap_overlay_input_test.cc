#include "window/nightcap_overlay_input.h"

#include <gtest/gtest.h>

#include <memory>
#include <variant>
#include <vector>

#include "overlay/editor.h"
#include "overlay/stack.h"

namespace mocktail::window {
namespace {

using nightcap::overlay::Editor;
using nightcap::overlay::Item;
using nightcap::overlay::ItemLayer;
using nightcap::overlay::Rect;
using nightcap::overlay::Stack;

class NightcapOverlayInputTest : public testing::Test {
 protected:
  void SetUp() override {
    ASSERT_TRUE(SDL_SetHintWithPriority(SDL_HINT_VIDEO_DRIVER, "dummy",
                                        SDL_HINT_OVERRIDE));
    ASSERT_TRUE(SDL_Init(SDL_INIT_VIDEO)) << SDL_GetError();
    window_ = SDL_CreateWindow("overlay input", 1000, 600, 0);
    ASSERT_NE(window_, nullptr) << SDL_GetError();
    stack_ = Stack::Create();
    editor_ = std::make_shared<Editor>(
        stack_, [](const std::string&, float) { return std::nullopt; },
        nullptr);
    editor_->SetKey(SDL_SCANCODE_F8);
    nightcap::overlay::SetEditor(editor_);
  }

  void TearDown() override {
    nightcap::overlay::SetEditor(nullptr);
    editor_.reset();
    if (window_ != nullptr) SDL_DestroyWindow(window_);
    SDL_Quit();
  }

  bool Key(SDL_Scancode code, bool down, bool repeat = false,
           bool typing = false) {
    SDL_Event event{};
    event.type = down ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP;
    event.key.scancode = code;
    event.key.down = down;
    event.key.repeat = repeat;
    return input_.Take(window_, event, typing);
  }

  bool Button(bool down, float x, float y, Uint8 button = SDL_BUTTON_LEFT) {
    SDL_Event event{};
    event.type = down ? SDL_EVENT_MOUSE_BUTTON_DOWN : SDL_EVENT_MOUSE_BUTTON_UP;
    event.button.button = button;
    event.button.down = down;
    event.button.x = x;
    event.button.y = y;
    return input_.Take(window_, event, false);
  }

  bool Move(float x, float y) {
    SDL_Event event{};
    event.type = SDL_EVENT_MOUSE_MOTION;
    event.motion.state = SDL_BUTTON_LMASK;
    event.motion.x = x;
    event.motion.y = y;
    return input_.Take(window_, event, false);
  }

  SDL_Window* window_ = nullptr;
  std::shared_ptr<Stack> stack_;
  std::shared_ptr<Editor> editor_;
  NightcapOverlayInput input_;
};

TEST_F(NightcapOverlayInputTest, EditModeKeepsInputFromTheGame) {
  EXPECT_TRUE(Key(SDL_SCANCODE_F8, true));
  ASSERT_TRUE(editor_->open());
  EXPECT_EQ(input_.TakeToggle(), std::optional<bool>(true));
  EXPECT_EQ(input_.TakeToggle(), std::nullopt);
  // The view is twice the window's size, as with high DPI.
  stack_->NoteView(2000, 1200, 2.0F);
  auto bitmap = std::make_shared<nightcap::graphics::OverlayBitmap>();
  bitmap->id = 1;
  bitmap->width = bitmap->height = 100;
  bitmap->rgba.assign(100 * 100 * 4, 255);
  ItemLayer stats;
  stats.item = Item::kStats;
  stats.layer.bitmap = bitmap;
  stats.layer.x = stats.layer.y = 100;
  stack_->Show(&stats, 1);

  EXPECT_TRUE(Key(SDL_SCANCODE_F8, false));
  EXPECT_TRUE(Key(SDL_SCANCODE_W, true));
  EXPECT_TRUE(Key(SDL_SCANCODE_W, false));
  EXPECT_TRUE(Button(true, 60, 60));
  EXPECT_TRUE(Move(310, 210));
  EXPECT_EQ(stack_->Where(Item::kStats), (Rect{600, 400, 100, 100}));
  EXPECT_TRUE(Button(false, 310, 210));

  SDL_Event wheel{};
  wheel.type = SDL_EVENT_MOUSE_WHEEL;
  wheel.wheel.y = 2.0F;
  wheel.wheel.mouse_x = 320;
  wheel.wheel.mouse_y = 220;
  EXPECT_TRUE(input_.Take(window_, wheel, false));
  EXPECT_FLOAT_EQ(stack_->StyleOf(Item::kStats).size, 1.1F);

  SDL_Event text{};
  text.type = SDL_EVENT_TEXT_INPUT;
  EXPECT_TRUE(input_.Take(window_, text, false));
  EXPECT_FALSE(Key(SDL_SCANCODE_F11, true)) << "F11 stays fullscreen";
  EXPECT_FALSE(Key(SDL_SCANCODE_F11, false));

  EXPECT_TRUE(Key(SDL_SCANCODE_ESCAPE, true));
  EXPECT_FALSE(editor_->open());
  EXPECT_EQ(input_.TakeToggle(), std::optional<bool>(false));
  EXPECT_TRUE(Key(SDL_SCANCODE_ESCAPE, false));
  EXPECT_FALSE(Key(SDL_SCANCODE_W, true));
  EXPECT_FALSE(input_.Take(window_, text, false));
}

TEST_F(NightcapOverlayInputTest, TheGameLetsGoOfWhatWasHeldWhenItOpens) {
  EXPECT_FALSE(Key(SDL_SCANCODE_W, true));
  EXPECT_FALSE(Button(true, 10, 10, SDL_BUTTON_RIGHT));
  EXPECT_TRUE(Key(SDL_SCANCODE_F8, true));

  const std::vector<platform::PlatformEvent> releases = input_.ReleaseHeld();
  ASSERT_EQ(releases.size(), 2U);
  const auto* key = std::get_if<platform::KeyEvent>(&releases[0].payload);
  ASSERT_NE(key, nullptr);
  EXPECT_FALSE(key->pressed);
  EXPECT_EQ(key->scancode, static_cast<std::uint32_t>(SDL_SCANCODE_W));
  const auto* button =
      std::get_if<platform::MouseButtonEvent>(&releases[1].payload);
  ASSERT_NE(button, nullptr);
  EXPECT_FALSE(button->pressed);
  EXPECT_EQ(button->button, SDL_BUTTON_RIGHT);
  EXPECT_TRUE(input_.ReleaseHeld().empty());

  // Still held when edit mode closes.
  EXPECT_TRUE(Key(SDL_SCANCODE_F8, false));
  EXPECT_TRUE(Key(SDL_SCANCODE_F8, true));
  ASSERT_FALSE(editor_->open());
  EXPECT_TRUE(Key(SDL_SCANCODE_W, true, true)) << "a repeat is no new press";
  EXPECT_TRUE(Key(SDL_SCANCODE_W, false));
  EXPECT_TRUE(Button(false, 10, 10, SDL_BUTTON_RIGHT));
  EXPECT_FALSE(Key(SDL_SCANCODE_W, true));
  EXPECT_FALSE(Key(SDL_SCANCODE_W, false));
}

TEST_F(NightcapOverlayInputTest, AMouseButtonOpensItAndNeverReachesTheGame) {
  editor_->SetKey(nightcap::overlay::kMouseKeys + SDL_BUTTON_X1);
  EXPECT_FALSE(Key(SDL_SCANCODE_F8, true));
  EXPECT_TRUE(Button(true, 10, 10, SDL_BUTTON_X1));
  EXPECT_TRUE(editor_->open());
  EXPECT_TRUE(Button(false, 10, 10, SDL_BUTTON_X1));
}

TEST_F(NightcapOverlayInputTest, WithoutAnEditorEverythingReachesTheGame) {
  nightcap::overlay::SetEditor(nullptr);
  EXPECT_FALSE(Key(SDL_SCANCODE_F8, true));
  EXPECT_FALSE(Key(SDL_SCANCODE_F8, false));
  EXPECT_FALSE(Button(true, 10, 10));
  EXPECT_FALSE(Move(20, 20));
  EXPECT_FALSE(Button(false, 20, 20));
}

}  // namespace
}  // namespace mocktail::window
