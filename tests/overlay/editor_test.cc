#include "overlay/editor.h"

#include <gtest/gtest.h>

#include <array>
#include <chrono>
#include <cmath>
#include <memory>
#include <thread>
#include <vector>

#include "scratch.h"

namespace nightcap::overlay {
namespace {

constexpr std::uint32_t kF8 = 65, kInsert = 73, kEsc = 41, kW = 26;
using Kind = PointerInput::Kind;

std::shared_ptr<const graphics::OverlayBitmap> Bitmap(std::uint32_t width,
                                                      std::uint32_t height) {
  auto bitmap = std::make_shared<graphics::OverlayBitmap>();
  bitmap->id = 1;
  bitmap->width = width;
  bitmap->height = height;
  bitmap->rgba.assign(std::size_t{width} * height * 4, 255);
  return bitmap;
}

std::optional<TextMask> Letters(const std::string& text, float size) {
  const auto wide =
      static_cast<std::uint32_t>(size / 2.0F * static_cast<float>(text.size()));
  const auto high = static_cast<std::uint32_t>(size);
  return TextMask{wide, high,
                  std::vector<std::uint8_t>(std::size_t{wide} * high, 255)};
}

class EditorTest : public ::testing::Test {
 protected:
  void SetUp() override {
    editor_.SetKey(kF8);
    Frame();
    ShowStats();
    stack_->SetBase(Item::kStats, "bottom_left");
  }
  void TearDown() override {
    editor_.Close();
    overlay_.reset();
    graphics::SetOverlaySource(nullptr);
  }

  // 100 by 40 at 24,536, as large as its style says.
  void ShowStats() {
    const float size = stack_->StyleOf(Item::kStats).size;
    const ItemLayer stats{
        .item = Item::kStats,
        .layer = {Bitmap(static_cast<std::uint32_t>(100 * size),
                         static_cast<std::uint32_t>(40 * size)),
                  24, 536},
        .radius = 20.0F * size,
        .solid = solid_,
        .name = "FPS",
        .slot = slot_};
    stack_->Show(stats);
  }
  void ShowLocation(std::int32_t x, std::int32_t y) {
    const ItemLayer location{.item = Item::kLocation,
                             .layer = {Bitmap(160, 40), x, y},
                             .radius = 20.0F};
    stack_->Show(location);
  }

  void Frame() { stack_->NoteView(1000, 600, 1.0F); }
  // Frames until `done`, or for 3 seconds.
  template <typename Done>
  bool Settle(const Done& done) {
    const auto until =
        std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (!done() && std::chrono::steady_clock::now() < until) {
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
      Frame();
    }
    return done();
  }
  graphics::OverlayLayer Layer(std::size_t layer) const {
    const auto frame = stack_->Frame();
    return frame == nullptr ? graphics::OverlayLayer{} : frame->layers[layer];
  }
  static std::size_t Of(std::size_t first, Item item) {
    return first + static_cast<std::size_t>(item);
  }

  bool Down(std::uint32_t code) {
    return editor_.OnKey({.scancode = code, .pressed = true});
  }
  bool Up(std::uint32_t code) { return editor_.OnKey({.scancode = code}); }
  void Open() {
    Down(kF8);
    Up(kF8);
    Frame();
  }
  void Mouse(Kind kind, float x, float y, bool left = true) {
    editor_.OnPointer(
        {.kind = kind, .left = left, .x = x / 1000.0F, .y = y / 600.0F});
  }
  void Point(float x, float y) { Mouse(Kind::kMove, x, y, false); }
  void Click(float x, float y) {
    Mouse(Kind::kPress, x, y);
    Mouse(Kind::kRelease, x, y);
  }
  void Scroll(float x, float y, float notches) {
    editor_.OnPointer({.kind = Kind::kScroll,
                       .x = x / 1000.0F,
                       .y = y / 600.0F,
                       .scroll = notches});
    ShowStats();
  }
  void Shift(bool held) {
    editor_.OnKey({.scancode = 225, .pressed = held, .shift = held});
  }
  void ShiftMove(float x, float y) {
    editor_.OnPointer(
        {.left = true, .shift = true, .x = x / 1000.0F, .y = y / 600.0F});
  }
  Rect Stats() const { return stack_->Where(Item::kStats).value_or(Rect{}); }
  Style StatsStyle() const { return stack_->StyleOf(Item::kStats); }

  Saved SavedNow() const {
    std::string error;
    return Load(file_, &error).value_or(Saved{});
  }

  test_support::ScratchDir scratch_;
  std::filesystem::path file_ = scratch_.path() / "overlay.json";
  std::shared_ptr<Stack> stack_ = Stack::Create(file_);
  std::unique_ptr<Stack::Attachment> overlay_ = stack_->Attach([] {});
  std::shared_ptr<const graphics::OverlayBitmap> solid_ = Bitmap(100, 40);
  std::shared_ptr<const graphics::OverlayBitmap> slot_ = Bitmap(100, 40);
  Editor editor_{stack_, &Letters,
                 [](std::uint32_t code) { return code == kF8 ? "F8" : ""; }};
};

TEST_F(EditorTest, TheKeyOpensAndClosesItAndTheGameSeesNeither) {
  EXPECT_FALSE(Down(kW));
  EXPECT_TRUE(Down(kF8));
  EXPECT_TRUE(editor_.open());
  EXPECT_TRUE(Up(kF8));
  EXPECT_TRUE(Down(kW));
  EXPECT_TRUE(Down(kF8));
  EXPECT_FALSE(editor_.open());
  EXPECT_TRUE(Up(kF8));
  EXPECT_FALSE(Up(kF8));
  Open();
  EXPECT_TRUE(Down(kEsc));
  EXPECT_FALSE(editor_.open());
  EXPECT_TRUE(Up(kEsc));
  EXPECT_FALSE(Down(kEsc));
}

TEST_F(EditorTest, ATextBoxKeepsTheKeysItUses) {
  editor_.SetKey(kInsert);
  EXPECT_FALSE(
      editor_.OnKey({.scancode = kInsert, .pressed = true, .typing = true}));
  EXPECT_TRUE(editor_.OnKey({.scancode = kInsert, .pressed = true}));
  editor_.Close();
  editor_.SetKey(kF8);
  EXPECT_TRUE(
      editor_.OnKey({.scancode = kF8, .pressed = true, .typing = true}));
  editor_.Close();
  EXPECT_FALSE(
      editor_.OnKey({.scancode = kF8, .pressed = true, .modified = true}));
  editor_.SetKey(0);
  EXPECT_FALSE(Down(kF8));
  EXPECT_FALSE(editor_.OnKey({.scancode = 0, .pressed = true}));
}

TEST_F(EditorTest, AModifierOrAMouseButtonCanBeTheKey) {
  constexpr std::uint32_t kLeftAlt = 226;
  editor_.SetKey(kLeftAlt);
  EXPECT_TRUE(
      editor_.OnKey({.scancode = kLeftAlt, .pressed = true, .modified = true}));
  EXPECT_TRUE(editor_.open());
  EXPECT_TRUE(Up(kLeftAlt));
  editor_.Close();
  editor_.SetKey(kMouseKeys + 4);
  EXPECT_TRUE(editor_.OnKey(
      {.scancode = kMouseKeys + 4, .pressed = true, .typing = true}));
  EXPECT_TRUE(Up(kMouseKeys + 4));
  EXPECT_TRUE(Down(kMouseKeys + 4));
  EXPECT_FALSE(editor_.open());
  EXPECT_TRUE(Up(kMouseKeys + 4));
}

TEST_F(EditorTest, DraggingMovesAnItemAndSavesItWhenDropped) {
  Open();
  Mouse(Kind::kPress, 60, 550);
  Mouse(Kind::kMove, 236, 164);
  EXPECT_EQ(Stats(), (Rect{200, 150, 100, 40}));
  stack_->FinishSaving();
  EXPECT_FALSE(std::filesystem::exists(file_));
  Mouse(Kind::kRelease, 236, 164);
  Point(700, 400);
  EXPECT_EQ(Stats(), (Rect{200, 150, 100, 40}));

  stack_->FinishSaving();
  const auto again = Stack::Create(file_);
  again->NoteView(1000, 600, 1.0F);
  again->SetBase(Item::kStats, "bottom_left");
  const ItemLayer stats{Item::kStats, {Bitmap(100, 40), 24, 536, 1.0F}};
  again->Show(stats);
  EXPECT_EQ(again->Where(Item::kStats), (Rect{200, 150, 100, 40}));
  again->SetBase(Item::kStats, "top_right");
  EXPECT_EQ(again->Where(Item::kStats), (Rect{24, 536, 100, 40}));
}

TEST_F(EditorTest, SnapsToTheMiddleAndTheMarginsAndStaysInside) {
  Open();
  Mouse(Kind::kPress, 74, 556);
  Mouse(Kind::kMove, 505, 170);
  EXPECT_EQ(Stats().x, 450);
  EXPECT_NE(Layer(kFirstGuideLayer).bitmap, nullptr);
  EXPECT_EQ(Layer(kFirstGuideLayer + 1).bitmap, nullptr);
  Mouse(Kind::kMove, 80, 170);
  EXPECT_EQ(Stats().x, 24);
  EXPECT_EQ(Layer(kFirstGuideLayer).bitmap, nullptr);
  Mouse(Kind::kMove, 2000, -90);
  EXPECT_EQ(Stats(), (Rect{900, 0, 100, 40}));
}

TEST_F(EditorTest, LinesUpWithTheOtherItemButNotOneThatIsOff) {
  ShowLocation(600, 200);
  Open();
  Mouse(Kind::kPress, 74, 556);
  Mouse(Kind::kMove, 655, 370);
  EXPECT_EQ(Stats().x, 600);
  EXPECT_EQ(Layer(kFirstGuideLayer).x, 600);
  Mouse(Kind::kMove, 815, 224);
  EXPECT_EQ(Stats(), (Rect{768, 200, 100, 40})) << "beside it, with a gap";
  stack_->SetOn(Item::kLocation, false);
  Mouse(Kind::kMove, 655, 370);
  EXPECT_EQ(Stats().x, 605);
}

TEST_F(EditorTest, ShiftSnapsToTheGridAndSwitchesMidDrag) {
  Open();
  Mouse(Kind::kPress, 74, 556);
  Mouse(Kind::kMove, 257, 170);
  EXPECT_EQ(Stats().x, 207);
  Shift(true);
  // Lines at 500 - 12 * 24 = 212 and 300 - 6 * 24 = 156.
  EXPECT_EQ(Stats(), (Rect{212, 156, 100, 40}));
  ShiftMove(893, 170);
  EXPECT_EQ(Stats().x + 100, 500 + 18 * 24)
      << "the right edge lines up on the right";
  ShiftMove(496, 303);
  EXPECT_EQ(Stats(), (Rect{450, 280, 100, 40})) << "the middle is on the grid";
  Shift(false);
  Mouse(Kind::kMove, 257, 170);
  EXPECT_EQ(Stats().x, 207);
}

TEST_F(EditorTest, TheBorderGrowsFromHoverToDragAndGoesWithThePointer) {
  const auto border = [&] {
    return Layer(Of(kFirstBorderLayer, Item::kStats));
  };
  Open();
  Point(300, 300);
  EXPECT_TRUE(Settle([&] { return Layer(0).opacity >= 0.6F; }));
  EXPECT_EQ(border().bitmap, nullptr);
  const auto hovered = [&] {
    return border().bitmap != nullptr && border().bitmap->width == 106;
  };
  Point(60, 550);
  EXPECT_TRUE(Settle([&] { return hovered() && border().opacity > 0.54F; }));
  EXPECT_LT(border().opacity, 0.56F);
  Mouse(Kind::kPress, 60, 550);
  // Hovering rounds up to the same picture size, so only the full opacity tells
  // them apart.
  EXPECT_TRUE(Settle([&] { return hovered() && border().opacity == 1.0F; }));
  EXPECT_EQ(border().x, 21);
  Mouse(Kind::kRelease, 60, 550);
  EXPECT_TRUE(Settle([&] { return hovered() && border().opacity < 0.56F; }));
  Point(300, 300);
  EXPECT_TRUE(Settle([&] { return border().bitmap == nullptr; }));
}

TEST_F(EditorTest, AReleaseTheWindowNeverSawEndsTheDrag) {
  Open();
  Mouse(Kind::kPress, 60, 550);
  Mouse(Kind::kMove, 236, 164);
  Point(600, 154);
  EXPECT_EQ(Stats().x, 200);
  stack_->FinishSaving();
  EXPECT_TRUE(std::filesystem::exists(file_));
}

TEST_F(EditorTest, EverythingFadesInAndOutTogetherAndThenCostsNothing) {
  Open();
  EXPECT_LT(Layer(0).opacity, 0.6F);
  Point(60, 550);
  const auto all = [&] {
    return Layer(0).opacity >= 0.6F && Layer(kToolbarLayer).opacity == 1.0F &&
           Layer(kCardLayer).opacity == 1.0F &&
           Layer(Of(kFirstSolidLayer, Item::kStats)).opacity == 1.0F;
  };
  EXPECT_TRUE(Settle(all));
  editor_.Close();
  EXPECT_FALSE(stack_->editing());
  EXPECT_FALSE(editor_.OnPointer({.kind = Kind::kPress, .left = true}));
  std::this_thread::sleep_for(std::chrono::milliseconds(60));
  Frame();
  const float dim = Layer(0).opacity;
  EXPECT_GT(dim, 0.0F);
  EXPECT_LT(dim, 0.6F);
  EXPECT_NE(Layer(kToolbarLayer).bitmap, nullptr);
  EXPECT_NE(Layer(Of(kFirstSolidLayer, Item::kStats)).bitmap, nullptr);
  EXPECT_TRUE(
      Settle([&] { return stack_->Frame()->count == kFirstBorderLayer; }));
  EXPECT_TRUE(Settle([&] {
    return Layer(Of(kFirstSolidLayer, Item::kStats)).bitmap == nullptr;
  }));
  Frame();
  const auto still = stack_->Frame();
  Frame();
  Frame();
  EXPECT_EQ(stack_->Frame(), still);
}

TEST_F(EditorTest, TheCardStaysWhileThePointerCrossesToItAndGoesDuringADrag) {
  Open();
  EXPECT_EQ(stack_->CardRect(), std::nullopt);
  Point(74, 550);
  const std::optional<Rect> card = stack_->CardRect();
  ASSERT_TRUE(card);
  EXPECT_LT(card->y + static_cast<int>(card->height), 536);
  EXPECT_GE(card->x, 0);
  Point(74, 531);
  EXPECT_EQ(stack_->CardRect(), card);
  Point(static_cast<float>(card->x) + 20, static_cast<float>(card->y) + 5);
  EXPECT_EQ(stack_->CardRect(), card);
  Point(700, 200);
  EXPECT_EQ(stack_->CardRect(), std::nullopt);
  Mouse(Kind::kPress, 74, 550);
  EXPECT_EQ(stack_->CardRect(), std::nullopt);
  Mouse(Kind::kRelease, 74, 550);
  EXPECT_NE(stack_->CardRect(), std::nullopt);
}

TEST_F(EditorTest, HighlightsFadeFromOneButtonToTheNext) {
  const auto now = [&] { return Layer(kFirstGlowLayer + 1); };
  const auto before = [&] { return Layer(kFirstGlowLayer); };
  Open();
  const float close = 1000 - 16 - 25, reset = close - 25 - 12 - 20, y = 16 + 25;
  Point(reset, y);
  EXPECT_EQ(now().bitmap, nullptr) << "starts from nothing";
  EXPECT_TRUE(
      Settle([&] { return now().bitmap != nullptr && now().opacity == 1.0F; }));
  const auto on_reset = now();
  const Rect bar = *stack_->ToolbarRect();
  EXPECT_EQ(on_reset.y, bar.y + 8) << "exactly over the button";
  Point(close, y);
  std::this_thread::sleep_for(std::chrono::milliseconds(30));
  Frame();
  EXPECT_EQ(before().bitmap, on_reset.bitmap);
  EXPECT_EQ(before().x, on_reset.x);
  EXPECT_NE(now().bitmap, on_reset.bitmap);
  EXPECT_TRUE(Settle(
      [&] { return now().opacity == 1.0F && before().bitmap == nullptr; }));
  EXPECT_EQ(now().y, bar.y);
  Point(300, 300);
  EXPECT_TRUE(Settle([&] { return now().bitmap == nullptr; }));
}

TEST_F(EditorTest, TheHighlightFollowsTheKnobWhileItSlides) {
  Open();
  Point(74, 550);
  const Rect card = *stack_->CardRect();
  const float y = static_cast<float>(card.y) + 76,
              left = static_cast<float>(card.x) + 74;
  Mouse(Kind::kPress, left + 52, y);
  const auto glow = [&] { return Layer(kFirstGlowLayer + 1); };
  EXPECT_TRUE(Settle(
      [&] { return glow().opacity == 1.0F && glow().bitmap != nullptr; }));
  const std::int32_t from = glow().x;
  Mouse(Kind::kMove, left + 104, 20);
  EXPECT_EQ(glow().x, from + 52);
  EXPECT_EQ(glow().opacity, 1.0F);
  Mouse(Kind::kRelease, left + 104, 20);
  EXPECT_TRUE(Settle([&] { return glow().bitmap == nullptr; }));
}

TEST_F(EditorTest, TheControlsGrowWithTheScreen) {
  const auto high = [&] {
    return stack_->ToolbarRect().value_or(Rect{}).height;
  };
  Open();
  EXPECT_EQ(high(), 77U);
  stack_->NoteView(3440, 1440, 1.0F);
  Point(500, 300);
  EXPECT_EQ(high(), 103U);
  stack_->NoteView(3440, 1440, 2.0F);
  Point(500, 301);
  EXPECT_EQ(high(), 154U) << "a larger display scale wins";
  editor_.Close();
  editor_.OnKey({.scancode = kF8, .pressed = true, .height = 1440});
  EXPECT_EQ(high(), 103U) << "before the first frame";
}

TEST_F(EditorTest, TheCardOpensTowardsTheMiddleOfTheScreen) {
  Open();
  const auto opens_up = [&](std::int32_t y) {
    stack_->Move(Item::kStats, {400, y, 100, 40});
    Point(700, 20);
    Point(450, static_cast<float>(y) + 20);
    const Rect card = stack_->CardRect().value_or(Rect{});
    EXPECT_GT(card.height, 0U);
    const bool up = card.y + static_cast<int>(card.height) <= y;
    EXPECT_TRUE(up || card.y >= y + 40) << "never over the item";
    return up;
  };
  EXPECT_FALSE(opens_up(0));
  EXPECT_FALSE(opens_up(240));
  EXPECT_TRUE(opens_up(320)) << "with room on both sides";
  EXPECT_TRUE(opens_up(560));
}

TEST_F(EditorTest,
       TheSwitchTurnsAnItemOffIntoItsOutlineAndAClickTurnsItOnAgain) {
  std::vector<bool> turned;
  int toggled = 0;
  editor_.SetControls({.toggled = [&] { ++toggled; },
                       .turn = [&](Item, bool on) { turned.push_back(on); }});
  const auto item = [&] { return Layer(LayerOf(Item::kStats)); };
  const auto slot = [&] { return Layer(Of(kFirstSlotLayer, Item::kStats)); };
  Open();
  EXPECT_EQ(toggled, 1);
  Point(74, 550);
  EXPECT_TRUE(Settle([&] { return Layer(0).opacity >= 0.6F; }));
  EXPECT_EQ(slot().bitmap, nullptr) << "no outline on one that is on";
  const Rect card = *stack_->CardRect();
  Click(static_cast<float>(card.x) + 207, static_cast<float>(card.y) + 21);
  EXPECT_FALSE(stack_->on(Item::kStats));
  EXPECT_EQ(stack_->CardRect(), std::nullopt);
  Point(700, 200);
  EXPECT_TRUE(Settle([&] {
    return item().bitmap == nullptr && std::abs(slot().opacity - 0.6F) < 0.01F;
  }));
  EXPECT_EQ(slot().bitmap, slot_);
  EXPECT_EQ(slot().x, 24);
  Point(74, 550);
  EXPECT_TRUE(Settle([&] { return slot().opacity > 0.89F; }))
      << "brighter under the pointer";
  EXPECT_EQ(stack_->CardRect(), std::nullopt);
  Scroll(74, 550, 2.0F);
  EXPECT_FLOAT_EQ(StatsStyle().size, 1.0F);
  Click(74, 550);
  EXPECT_TRUE(stack_->on(Item::kStats));
  EXPECT_NE(stack_->CardRect(), std::nullopt);
  EXPECT_TRUE(Settle(
      [&] { return item().opacity == 1.0F && slot().bitmap == nullptr; }));
  EXPECT_EQ(turned, (std::vector{false, true}));
  stack_->SetOn(Item::kStats, false);
  editor_.Close();
  EXPECT_EQ(toggled, 2);
  EXPECT_TRUE(Settle([&] { return stack_->Frame() == nullptr; }));
}

TEST_F(EditorTest, AnOutlineCanBeDraggedAsItIsTurnedOn) {
  stack_->SetOn(Item::kStats, false);
  Open();
  Mouse(Kind::kPress, 74, 556);
  Mouse(Kind::kMove, 257, 170);
  Mouse(Kind::kRelease, 257, 170);
  EXPECT_TRUE(stack_->on(Item::kStats));
  EXPECT_EQ(Stats().x, 207);
}

TEST_F(EditorTest, TheOutlineFadesOutEvenOnceTheItemIsGone) {
  stack_->SetOn(Item::kStats, false);
  Open();
  const auto slot = [&] { return Layer(Of(kFirstSlotLayer, Item::kStats)); };
  EXPECT_TRUE(Settle([&] { return slot().opacity > 0.59F; }));
  editor_.Close();
  const ItemLayer gone{.item = Item::kStats, .layer = {}};
  stack_->Show(gone);
  Frame();
  EXPECT_EQ(slot().bitmap, slot_);
  EXPECT_EQ(slot().y, 536);
  EXPECT_TRUE(Settle([&] { return stack_->Frame() == nullptr; }));
}

// The keys, 300 by 100 or wider, and the 100 by 40 stats, both starting in the
// bottom left.
class CornerTest : public EditorTest {
 protected:
  static constexpr std::int32_t kStatsRight = 1000 - 24 - 100,
                                kKeysRight = 1000 - 24 - 300;

  void SetUp() override {
    EditorTest::SetUp();
    stack_->SetOn(Item::kStats, false);
    stack_->SetOn(Item::kKeys, false);
    ShowBoth(300);
  }
  void ShowBoth(std::uint32_t keys_wide) {
    const std::array<ItemLayer, 2> layers{
        {{.item = Item::kStats,
          .layer = {Bitmap(100, 40), 24, 536},
          .corner = true},
         {.item = Item::kKeys,
          .layer = {Bitmap(keys_wide, 100), 24, 476},
          .corner = true}}};
    stack_->Show(layers.data(), layers.size());
  }
  Rect Keys() const { return stack_->Where(Item::kKeys).value_or(Rect{}); }
};

TEST_F(CornerTest, WithBothOffTheStatsAreOnTheRightAndStayThereWhenTurnedOn) {
  Open();
  EXPECT_EQ(Keys(), (Rect{24, 476, 300, 100}));
  EXPECT_EQ(Stats(), (Rect{kStatsRight, 536, 100, 40}));
  Click(kStatsRight + 50, 556);
  EXPECT_TRUE(stack_->on(Item::kStats));
  EXPECT_EQ(Stats().x, kStatsRight);
  EXPECT_EQ(Keys().x, 24);
  editor_.Close();
  EXPECT_TRUE(
      Settle([&] { return stack_->Frame()->count == kFirstBorderLayer; }));
  EXPECT_EQ(Stats().x, kStatsRight);
  Open();
  Click(100, 500);
  EXPECT_EQ(Keys().x, 24);
  ShowBoth(360);
  EXPECT_EQ(Stats().x, kStatsRight) << "however wide the keys are";
}

TEST_F(CornerTest, StatsThatAreOnKeepTheCorner) {
  stack_->SetOn(Item::kStats, true);
  EXPECT_EQ(Stats().x, 24);
  Open();
  EXPECT_EQ(Stats().x, 24);
  EXPECT_EQ(Keys().x, kKeysRight);
  Click(kKeysRight + 100, 500);
  EXPECT_TRUE(stack_->on(Item::kKeys));
  EXPECT_EQ(Stats().x, 24);
  EXPECT_EQ(Keys().x, kKeysRight);
}

TEST_F(CornerTest, TurningOneOffMovesNeither) {
  stack_->SetOn(Item::kStats, true);
  stack_->SetOn(Item::kKeys, true);
  Open();
  EXPECT_EQ(Stats().x, kStatsRight);
  stack_->Switch(Item::kKeys, false);
  EXPECT_EQ(Stats().x, kStatsRight);
  EXPECT_EQ(Keys().x, 24);
}

TEST_F(CornerTest, OnesThatAreTooWideGoOnTopOfEachOther) {
  ShowBoth(900);
  Open();
  EXPECT_EQ(Stats(), (Rect{24, 476 - 8 - 40, 100, 40}));
}

TEST_F(EditorTest, TheCardChangesAnItemsSettingsAndStaysPut) {
  std::size_t chosen = 0;
  editor_.SetControls(
      {.choices =
           [&](Item) {
             return std::vector<Choice>{{"Style", {"A", "B", "C"}, chosen}};
           },
       .choose =
           [&](Item item, std::size_t choice, std::size_t option) {
             EXPECT_EQ(item, Item::kStats);
             EXPECT_EQ(choice, 0U);
             chosen = option;
           }});
  Open();
  Point(74, 550);
  const Rect card = *stack_->CardRect();
  EXPECT_EQ(card.height, 128U);
  EXPECT_TRUE(Settle([&] {
    return Layer(kCardLayer).opacity == 1.0F &&
           Layer(kCardLayer).bitmap != nullptr;
  }));
  const auto before = Layer(kCardLayer).bitmap;
  Click(static_cast<float>(card.x) + 74 + 2.5F * 76,
        static_cast<float>(card.y) + 106);
  EXPECT_EQ(chosen, 2U);
  EXPECT_NE(Layer(kCardLayer).bitmap, before);
  const ItemLayer larger{.item = Item::kStats,
                         .layer = {Bitmap(300, 90), 24, 486},
                         .radius = 20.0F};
  stack_->Show(larger);
  EXPECT_EQ(stack_->CardRect(), card);
  Point(74, 570);
  EXPECT_NE(stack_->CardRect(), std::nullopt);
  EXPECT_NE(stack_->CardRect(), card)
      << "out of the item's way once the pointer has left it";
}

TEST_F(EditorTest, ASettingWithoutOptionsIsASwitchThatMayTurnTheItemOff) {
  std::vector<std::size_t> asked;
  editor_.SetControls(
      {.choices =
           [&](Item) {
             return std::vector<Choice>{{"Ping", {}, 1}, {"FPS", {}, 0}};
           },
       .choose =
           [&](Item item, std::size_t choice, std::size_t option) {
             asked.insert(asked.end(), {choice, option});
             if (choice == 0) stack_->Switch(item, false);
           }});
  Open();
  Point(74, 550);
  const Rect card = *stack_->CardRect();
  EXPECT_EQ(card.height, 158U);
  const float x =
      static_cast<float>(card.x + static_cast<std::int32_t>(card.width)) - 29;
  Click(x, static_cast<float>(card.y) + 136);
  EXPECT_EQ(asked, (std::vector<std::size_t>{1, 1}));
  Click(x, static_cast<float>(card.y) + 106);
  EXPECT_EQ(asked, (std::vector<std::size_t>{1, 1, 0, 0}));
  EXPECT_EQ(stack_->CardRect(), std::nullopt);
}

TEST_F(EditorTest, TheOpacitySliderShowsTheRealThingWhileItIsHeld) {
  const auto solid = [&] { return Layer(Of(kFirstSolidLayer, Item::kStats)); };
  Open();
  Point(74, 550);
  EXPECT_TRUE(Settle([&] { return solid().opacity == 1.0F; }));
  const Rect card = *stack_->CardRect();
  const auto track = [&](float along) {
    return static_cast<float>(card.x) + 74 + 104 * along;
  };
  const float y = static_cast<float>(card.y) + 76;
  Mouse(Kind::kPress, track(0.5F), y);
  EXPECT_FLOAT_EQ(StatsStyle().opacity, 0.5F);
  EXPECT_TRUE(Settle([&] { return solid().bitmap == nullptr; }));
  Mouse(Kind::kMove, track(-1.0F), 10);
  EXPECT_FLOAT_EQ(StatsStyle().opacity, 0.0F);
  Mouse(Kind::kMove, track(0.3F), y);
  Mouse(Kind::kRelease, track(0.3F), y);
  EXPECT_FLOAT_EQ(StatsStyle().opacity, 0.3F);
  EXPECT_TRUE(Settle([&] { return solid().opacity == 1.0F; }));
}

TEST_F(EditorTest, TheCardHoldsStillWhileTheSizeSliderMovesTheItem) {
  Open();
  Point(74, 550);
  const Rect card = *stack_->CardRect();
  const float y = static_cast<float>(card.y) + 50,
              left = static_cast<float>(card.x) + 74;
  Mouse(Kind::kPress, left + 104, y);
  EXPECT_FLOAT_EQ(StatsStyle().size, kLargestSize);
  ShowStats();
  EXPECT_EQ(stack_->CardRect(), card);
  Mouse(Kind::kMove, left + 28, y);
  EXPECT_FLOAT_EQ(StatsStyle().size, 1.0F) << "sticks at 100%";
  Mouse(Kind::kRelease, left + 28, y);
}

TEST_F(EditorTest, ScrollingResizesAndPartsOfANotchAddUp) {
  Open();
  Scroll(74, 550, 2.0F);
  EXPECT_FLOAT_EQ(StatsStyle().size, 1.1F);
  Scroll(74, 550, -0.5F);
  EXPECT_FLOAT_EQ(StatsStyle().size, 1.1F);
  Scroll(74, 550, -0.5F);
  EXPECT_FLOAT_EQ(StatsStyle().size, 1.05F);
  Scroll(700, 200, 5.0F);
  EXPECT_FLOAT_EQ(StatsStyle().size, 1.05F) << "nothing is there";
  editor_.Close();
  stack_->FinishSaving();
  EXPECT_FLOAT_EQ(Stack::Create(file_)->StyleOf(Item::kStats).size, 1.05F);
}

TEST_F(EditorTest, PullingACornerKeepsTheOneAcrossFromIt) {
  Open();
  Mouse(Kind::kPress, 74, 556);
  Mouse(Kind::kMove, 350, 320);
  Mouse(Kind::kRelease, 350, 320);
  const Rect before = Stats();
  const auto right = static_cast<float>(before.x + 100),
             bottom = static_cast<float>(before.y + 40);
  // On the curve, where the handle is.
  Point(right - 6, bottom - 6);
  EXPECT_TRUE(Settle([&] {
    return Layer(kGripLayer).bitmap != nullptr &&
           Layer(kGripLayer).opacity == 1.0F;
  }));
  Mouse(Kind::kPress, right - 6, bottom - 6);
  Mouse(Kind::kMove, right - 6 + 94, bottom - 6 + 34);
  ShowStats();
  EXPECT_FLOAT_EQ(StatsStyle().size, 2.0F);
  EXPECT_EQ(Stats(), (Rect{before.x, before.y, 200, 80}));
  Mouse(Kind::kRelease, right + 88, bottom + 28);
  EXPECT_EQ(Stats(), (Rect{before.x, before.y, 200, 80}));
}

TEST_F(EditorTest, ShiftResizesFromTheMiddleForAsLongAsItIsHeld) {
  Open();
  stack_->Move(Item::kStats, {400, 200, 100, 40});
  Point(494, 234);
  const auto hint = Layer(kToolbarLayer).bitmap;
  Mouse(Kind::kPress, 494, 234);
  EXPECT_NE(Layer(kToolbarLayer).bitmap, hint);
  Mouse(Kind::kMove, 538, 248);
  ShowStats();
  EXPECT_EQ(Stats(), (Rect{400, 200, 145, 58}));
  Shift(true);
  ShowStats();
  EXPECT_FLOAT_EQ(StatsStyle().size, 2.0F);
  EXPECT_EQ(Stats(), (Rect{350, 180, 200, 80}));
  Shift(false);
  ShowStats();
  EXPECT_EQ(Stats(), (Rect{400, 200, 145, 58}));
  ShiftMove(538, 248);
  ShowStats();
  EXPECT_EQ(Stats(), (Rect{350, 180, 200, 80}));
  Mouse(Kind::kRelease, 538, 248);
  ShowStats();
  EXPECT_EQ(Stats(), (Rect{350, 180, 200, 80}));
  editor_.Close();
  stack_->FinishSaving();
  const std::optional<Spot> saved =
      SavedNow().spots[static_cast<std::size_t>(Item::kStats)];
  ASSERT_TRUE(saved);
  EXPECT_EQ(PlaceAt(*saved, {200, 80}, {1000, 600}, 1.0F),
            (Rect{350, 180, 200, 80}));
}

TEST_F(EditorTest, TheCornerAcrossStaysWhenTheItemIsRedrawnAfterTheRelease) {
  Open();
  stack_->Move(Item::kStats, {100, 100, 100, 40});
  Point(106, 106);
  Mouse(Kind::kPress, 106, 106);
  Mouse(Kind::kMove, 200 - 141, 140 - 51);
  Mouse(Kind::kRelease, 200 - 141, 140 - 51);
  EXPECT_FLOAT_EQ(StatsStyle().size, 1.5F);
  ShowStats();
  EXPECT_EQ(Stats(), (Rect{50, 80, 150, 60}));
  editor_.Close();
  stack_->FinishSaving();
  const std::optional<Spot> saved =
      SavedNow().spots[static_cast<std::size_t>(Item::kStats)];
  ASSERT_TRUE(saved);
  EXPECT_EQ(PlaceAt(*saved, {150, 60}, {1000, 600}, 1.0F),
            (Rect{50, 80, 150, 60}));
}

TEST_F(EditorTest, SavesCloseTogetherLeaveTheNewestOnDisk) {
  Style style;
  for (int i = 0; i < 20; ++i) {
    style.size = 1.0F + 0.05F * static_cast<float>(i);
    stack_->SetStyle(Item::kStats, style);
    stack_->SaveChanges();
  }
  stack_->FinishSaving();
  EXPECT_EQ(SavedNow().styles[static_cast<std::size_t>(Item::kStats)],
            StatsStyle());
}

TEST_F(EditorTest, ResetPutsBackEverythingAndTheXCloses) {
  Open();
  Scroll(74, 550, 4.0F);
  stack_->SetStyle(Item::kStats, {.size = 1.2F, .opacity = 0.2F});
  stack_->SetParts(Item::kStats, 2);
  Mouse(Kind::kPress, 90, 556);
  Mouse(Kind::kMove, 300, 170);
  Mouse(Kind::kRelease, 300, 170);
  EXPECT_TRUE(stack_->moved(Item::kStats));
  const Rect bar = *stack_->ToolbarRect();
  EXPECT_EQ(bar.x + static_cast<int>(bar.width), 1000 - 16);
  const float close = 1000 - 16 - 25, reset = close - 25 - 12 - 20, y = 16 + 25;
  Click(reset, y);
  ShowStats();
  EXPECT_EQ(Stats(), (Rect{24, 536, 100, 40}));
  EXPECT_EQ(StatsStyle(), Style{});
  EXPECT_EQ(stack_->PartsOf(Item::kStats), 2U);
  Mouse(Kind::kPress, close, y);
  Mouse(Kind::kRelease, 500, 300);
  EXPECT_TRUE(editor_.open());
  Click(close, y);
  EXPECT_FALSE(editor_.open());
}

TEST_F(EditorTest, OpensWithNothingSwitchedOnAndLetsGoOnceItHasFaded) {
  const ItemLayer none{Item::kStats, {}};
  stack_->Show(none);
  overlay_.reset();
  EXPECT_EQ(graphics::CurrentOverlaySource(), nullptr);
  Open();
  ASSERT_NE(stack_->Frame(), nullptr);
  EXPECT_EQ(Layer(0).width, 1000U);
  EXPECT_TRUE(Settle([&] { return Layer(0).opacity >= 0.6F; }));
  editor_.Close();
  EXPECT_EQ(graphics::CurrentOverlaySource(), stack_);
  EXPECT_TRUE(
      Settle([&] { return graphics::CurrentOverlaySource() == nullptr; }));
  EXPECT_EQ(stack_->Frame(), nullptr);
}

TEST_F(EditorTest, StillClosesWithoutAFont) {
  Editor plain(
      stack_, [](const std::string&, float) { return std::nullopt; }, nullptr);
  plain.SetKey(kF8);
  EXPECT_TRUE(plain.OnKey({.scancode = kF8, .pressed = true}));
  EXPECT_TRUE(plain.OnPointer(
      {.kind = Kind::kPress, .left = true, .x = 0.074F, .y = 0.92F}));
  EXPECT_TRUE(plain.OnPointer(
      {.kind = Kind::kRelease, .left = true, .x = 0.074F, .y = 0.92F}));
  EXPECT_EQ(stack_->ToolbarRect(), std::nullopt);
  EXPECT_TRUE(plain.OnKey({.scancode = kEsc, .pressed = true}));
  EXPECT_FALSE(plain.open());
}

}  // namespace
}  // namespace nightcap::overlay
