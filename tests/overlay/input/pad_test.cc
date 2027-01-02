// Copyright 2026 CoderDayton
// SPDX-License-Identifier: GPL-3.0-or-later

#include "overlay/input/pad.h"

#include <gtest/gtest.h>

#include <chrono>
#include <functional>
#include <thread>

#include "overlay/input/keys_overlay.h"

namespace nightcap::overlay {
namespace {

using graphics::OverlayPiece;
using graphics::OverlayPieces;
using mocktail::platform::GamepadFamily;

constexpr std::uint32_t kW = 26;
constexpr std::uint8_t kSouth = 0, kLeftX = 0, kLeftY = 1, kLeftTrigger = 4;

std::uint32_t Bit(PadKey key) { return 1U << static_cast<unsigned>(key); }

std::optional<TextMask> Block(const std::string& text, float size) {
    TextMask mask;
    mask.width = static_cast<std::uint32_t>(static_cast<float>(text.size()) * size) + 1;
    mask.height = static_cast<std::uint32_t>(size) + 1;
    mask.alpha.assign(std::size_t{mask.width} * mask.height, 255);
    return mask;
}

TEST(PadPictureTest, EveryPieceIsInsideTheBitmapAndTheOverlay) {
    for (const KeyStyle style : {KeyStyle::kKeycaps, KeyStyle::kOutline, KeyStyle::kPill}) {
        for (const PadKind kind : {PadKind::kXbox, PadKind::kPlayStation}) {
            for (const float scale : {0.5F, 1.0F, 1.35F, 2.5F}) {
                SCOPED_TRACE(testing::Message()
                             << static_cast<int>(style) << ' ' << static_cast<int>(kind) << ' ' << scale);
                const PadPicture picture = PaintPad({style, kind, scale}, 1);
                std::vector<OverlayPiece> pieces;
                for (const PadPicture::Part& part : picture.lit) pieces.push_back(part.piece);
                for (const PadPicture::Part& part : picture.loose) pieces.push_back(part.piece);
                for (const PadPicture::Stick& stick : picture.sticks) {
                    pieces.insert(pieces.end(), {stick.rest, stick.pressed});
                }
                for (const OverlayPiece& piece : pieces) {
                    EXPECT_GT(piece.width * piece.height, 0U);
                    EXPECT_GE(std::min({piece.x, piece.y, piece.from_x, piece.from_y}), 0);
                    EXPECT_LE(piece.x + static_cast<std::int32_t>(piece.width), picture.size.width);
                    EXPECT_LE(piece.y + static_cast<std::int32_t>(piece.height), picture.size.height);
                    EXPECT_LE(piece.from_x + static_cast<std::int32_t>(piece.width), picture.bitmap->width);
                    EXPECT_LE(piece.from_y + static_cast<std::int32_t>(piece.height), picture.bitmap->height);
                }
            }
        }
    }
}

class PadTest : public ::testing::Test {
protected:
    ~PadTest() override {
        SetFeed(nullptr);
        SetPadKind(PadKind::kXbox);
    }

    void Follow(std::shared_ptr<Feed> feed) { SetFeed(std::move(feed)); }
    void Connect(std::int64_t id, mocktail::platform::GamepadFamily family, bool connected = true) {
        reader_.Handle({0, mocktail::platform::GamepadConnectionEvent{id, connected, {.family = family, .name = {}}}}, 0.0);
    }
    void Press(std::uint8_t button, bool down, std::int64_t id = 1) {
        reader_.Handle({0, mocktail::platform::GamepadButtonEvent{id, button, down}}, 0.0);
    }
    void Push(std::uint8_t axis, double value, std::int64_t id = 1, double deadzone = 0.0) {
        reader_.Handle({0, mocktail::platform::GamepadAxisEvent{id, axis, static_cast<std::int16_t>(value * 32767.0)}}, deadzone);
    }

    PadReader reader_;
};

class PadFeedTest : public PadTest {
protected:
    PadFeedTest() {
        feed_->Watch(true, true);
        Follow(feed_);
        Connect(1, mocktail::platform::GamepadFamily::kXbox);
        nudges_ = stirs_ = 0;
    }

    int stirs_ = 0;
    int nudges_ = 0;
    std::shared_ptr<Feed> feed_ = std::make_shared<Feed>([this] { ++stirs_; }, [this] { ++nudges_; });
};

TEST_F(PadFeedTest, AButtonTakesTheOverlayAndAKeyTakesItBack) {
    EXPECT_FALSE(feed_->shows_pad());
    Press(kSouth, true);
    EXPECT_TRUE(feed_->shows_pad());
    EXPECT_EQ(nudges_, 1);
    Press(kSouth, false);
    const Feed::TakenPad taken = feed_->TakePad();
    EXPECT_EQ(taken.now.held, 0U);
    EXPECT_EQ(taken.tapped, Bit(PadKey::kSouth));
    feed_->Press(kW, true, false);
    EXPECT_FALSE(feed_->shows_pad());
    EXPECT_EQ(nudges_, 2);
}

TEST_F(PadFeedTest, ADriftingStickOrTriggerDoesNothing) {
    for (const double drift : {0.1, 0.25, 0.05, 0.2}) {
        Push(kLeftX, drift);
        Push(kLeftTrigger, drift);
    }
    EXPECT_FALSE(feed_->shows_pad());
    EXPECT_EQ(stirs_, 0);
    Push(kLeftX, 0.6);
    EXPECT_TRUE(feed_->shows_pad());
}

TEST_F(PadFeedTest, AHeldStickDoesNotFightTheMouse) {
    Push(kLeftY, -1.0);
    feed_->Move(5.0F, 0.0F);
    EXPECT_TRUE(feed_->shows_pad()) << "a bumped desk";
    for (int i = 0; i < 20; ++i) feed_->Move(5.0F, 0.0F);
    EXPECT_FALSE(feed_->shows_pad());
    Push(kLeftY, -0.95);
    EXPECT_FALSE(feed_->shows_pad());
    Push(kLeftY, 0.0);
    Push(kLeftY, -1.0);
    EXPECT_TRUE(feed_->shows_pad());
}

TEST_F(PadFeedTest, TheMouseLeavesItAloneInEditModeAndTypingAlways) {
    feed_->Watch(true, true, Device::kAuto, true);
    Press(kSouth, true);
    feed_->Move(500.0F, 0.0F);
    feed_->Click(1, true);
    feed_->Press(kW, true, true);
    EXPECT_TRUE(feed_->shows_pad());
    EXPECT_EQ(feed_->Take().tapped, 0U);
    feed_->Press(kW, true, false);
    EXPECT_FALSE(feed_->shows_pad());
}

TEST_F(PadFeedTest, TheSettingKeepsItOnOne) {
    feed_->Watch(true, true, Device::kKeys);
    Press(kSouth, true);
    EXPECT_FALSE(feed_->shows_pad());
    feed_->Watch(true, true, Device::kController);
    feed_->Press(kW, true, false);
    EXPECT_TRUE(feed_->shows_pad());
    EXPECT_EQ(nudges_, 0);
}

TEST_F(PadFeedTest, UnwatchedItOnlyRemembersWhichWasUsed) {
    feed_->Watch(false, false);
    stirs_ = 0;
    Press(kSouth, true);
    EXPECT_TRUE(feed_->shows_pad());
    EXPECT_EQ(feed_->TakePad().now.held, 0U);
    feed_->Press(kW, true, false);
    EXPECT_FALSE(feed_->shows_pad());
    EXPECT_EQ(stirs_, 0);
}

TEST_F(PadFeedTest, ThePictureFollowsTheControllerInUse) {
    Connect(2, mocktail::platform::GamepadFamily::kPlayStation4);
    EXPECT_EQ(CurrentPadKind(), PadKind::kPlayStation);
    Press(kSouth, true, 1);
    EXPECT_EQ(CurrentPadKind(), PadKind::kXbox);
    Press(3, true, 2);
    EXPECT_EQ(CurrentPadKind(), PadKind::kPlayStation);
    EXPECT_EQ(feed_->TakePad().now.held, Bit(PadKey::kNorth));
    Push(kLeftX, 0.1, 1);
    EXPECT_EQ(feed_->TakePad().now.held, Bit(PadKey::kNorth));
}

TEST_F(PadFeedTest, UnpluggingLetsGoOfEverything) {
    Press(kSouth, true);
    Push(kLeftX, 1.0);
    Connect(1, mocktail::platform::GamepadFamily::kUnknown, false);
    const PadState now = feed_->TakePad().now;
    EXPECT_EQ(now.held, 0U);
    EXPECT_EQ(now.sticks, (std::array<std::int16_t, 4>{}));
}

TEST_F(PadFeedTest, UnpluggingThePictureGoesToTheControllerLeft) {
    Connect(2, mocktail::platform::GamepadFamily::kPlayStation4);
    Press(kSouth, true, 2);
    Connect(2, mocktail::platform::GamepadFamily::kUnknown, false);
    EXPECT_EQ(CurrentPadKind(), PadKind::kXbox);
}

TEST_F(PadFeedTest, BumpsFarApartDoNotAddUpToAMouseInUse) {
    Press(kSouth, true);
    feed_->Move(40.0F, 0.0F);
    std::this_thread::sleep_for(std::chrono::milliseconds(600));
    feed_->Move(40.0F, 0.0F);
    EXPECT_TRUE(feed_->shows_pad());
}

TEST_F(PadFeedTest, TheSticksUseThePlayersDeadzoneAndStayInTheirRing) {
    Press(kSouth, true);
    Push(kLeftX, 0.3, 1, 0.4);
    EXPECT_EQ(feed_->TakePad().now.sticks[0], 0);
    Push(kLeftX, 1.0);
    Push(kLeftY, 1.0);
    const PadState now = feed_->TakePad().now;
    EXPECT_NEAR(std::hypot(now.sticks[0], now.sticks[1]), 32767.0, 2.0);
}

TEST_F(PadFeedTest, ATriggerCountsAsSoonAsItIsPulled) {
    Press(kSouth, true);
    Push(kLeftTrigger, 0.06);
    EXPECT_EQ(feed_->TakePad().now.held, Bit(PadKey::kSouth) | Bit(PadKey::kLeftTrigger));
    Push(kLeftTrigger, 0.0);
    EXPECT_EQ(feed_->TakePad().now.held, Bit(PadKey::kSouth));
}

TEST_F(PadFeedTest, APressedPartTakesThePlaceOfItsLooseOneAndTheStickMoves) {
    const auto pose = std::make_shared<KeysPose>();
    pose->wanted = true;
    pose->shown = 1.0F;
    const PadPicture picture = PaintPad({}, 1);
    LivePad live{picture, pose, feed_};
    OverlayPieces pieces;
    Press(kSouth, true);
    Press(kSouth, false);
    live.Step(1.0F, pieces);
    live.Step(1.0F, pieces);
    const std::size_t rest = 1 + picture.loose.size() + 2;
    ASSERT_EQ(pieces->size(), rest);
    const OverlayPiece stick = (*pieces)[rest - 2];

    Push(kLeftTrigger, 1.0);
    Push(kLeftX, 1.0);
    EXPECT_FALSE(live.Step(0.01F, pieces));
    EXPECT_EQ(pieces->size(), rest);
    EXPECT_EQ((*pieces)[rest - 2].x - stick.x, std::lround(picture.sticks[0].reach.x));
    const OverlayPieces held = pieces;
    live.Step(0.01F, pieces);
    EXPECT_EQ(pieces, held);
}

class PadOverlayTest : public PadTest {
protected:
    ~PadOverlayTest() override { graphics::SetOverlaySource(nullptr); }

    bool Until(const std::function<bool()>& done) {
        for (int i = 0; i < 1000; ++i) {
            stack_->NoteView(1920, 1080, 1.0F);
            if (done()) return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        return false;
    }
    std::shared_ptr<const graphics::OverlayBitmap> Shown() const {
        const auto frame = stack_->Frame();
        return frame == nullptr ? nullptr : frame->layers[LayerOf(Item::kKeys)].bitmap;
    }

    std::shared_ptr<Stack> stack_ = Stack::Create();
    KeysOverlay keys_{stack_, Block};
};

TEST_F(PadOverlayTest, SwapsInTheSameCornerAndDrawsEachPictureOnce) {
    keys_.SetInGame(true);
    keys_.Apply({.on = true});
    ASSERT_TRUE(Until([&] { return Shown() != nullptr; }));
    const auto keys = Shown();
    Connect(1, mocktail::platform::GamepadFamily::kPlayStation5);
    Press(kSouth, true);
    ASSERT_TRUE(Until([&] { return Shown() != keys; }));
    const auto pad = Shown();
    const Rect at = *stack_->Where(Item::kKeys);
    EXPECT_EQ(at.x, 24);
    EXPECT_EQ(at.y + static_cast<std::int32_t>(at.height), 1080 - 24);
    CurrentFeed()->Press(kW, true, false);
    EXPECT_TRUE(Until([&] { return Shown() == keys; }));
    Press(1, true);
    EXPECT_TRUE(Until([&] { return Shown() == pad; }));
}

TEST_F(PadOverlayTest, APickedPictureStaysWhateverIsConnected) {
    keys_.SetInGame(true);
    keys_.Apply({.on = true, .device = Device::kController});
    ASSERT_TRUE(Until([&] { return Shown() != nullptr; }));
    const auto xbox = Shown();
    keys_.Apply({.on = true, .device = Device::kController, .controller = PadKind::kPlayStation});
    ASSERT_TRUE(Until([&] { return Shown() != xbox; }));
    const auto picked = Shown();
    EXPECT_EQ(picked->rgba, PaintPad({.kind = PadKind::kPlayStation}, 1).bitmap->rgba);
    Connect(1, mocktail::platform::GamepadFamily::kXbox);
    Press(kSouth, true);
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    stack_->NoteView(1920, 1080, 1.0F);
    EXPECT_EQ(Shown(), picked);
}

}
}
