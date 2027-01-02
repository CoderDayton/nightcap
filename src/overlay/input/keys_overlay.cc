#include "overlay/input/keys_overlay.h"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <utility>

namespace nightcap::overlay {
namespace {

// As the frame rate's pill has it.
constexpr float kMargin = 24.0F;

template <typename Picture>
void Fill(ItemLayer& layer, const Picture& picture) {
  layer.layer = {picture.bitmap,     0, 0, 1.0F, picture.size.width,
                 picture.size.height};
  layer.radius = picture.radius;
  layer.solid = picture.solid;
  layer.corner = true;
}

}  // namespace

KeysOverlay::KeysOverlay(std::shared_ptr<Stack> stack, TextDrawer text)
    : stack_(std::move(stack)),
      text_(std::move(text)),
      feed_(std::make_shared<Feed>(
          [stack = std::weak_ptr<Stack>(stack_)] {
            if (const auto still = stack.lock()) still->Stir();
          },
          [stack = std::weak_ptr<Stack>(stack_)] {
            if (const auto still = stack.lock()) still->Nudge();
          })) {}

KeysOverlay::~KeysOverlay() { Stop(); }

void KeysOverlay::Wake() {
  {
    const std::lock_guard<std::mutex> guard(lock_);
    woken_ = true;
  }
  changed_.notify_one();
}

void KeysOverlay::SetInGame(bool in_game) {
  {
    const std::lock_guard<std::mutex> guard(lock_);
    in_game_ = in_game;
  }
  Wake();
}

void KeysOverlay::Apply(const KeysSettings& settings) {
  {
    const std::lock_guard<std::mutex> guard(lock_);
    settings_ = settings;
  }
  // Edit mode shows where it would be while it is off, so it needs the picture
  // then too.
  if (!settings.on && !stack_->editing()) {
    Stop();
    return;
  }
  if (worker_.joinable()) {
    Wake();
    return;
  }
  SetFeed(feed_);
  attachment_ = stack_->Attach([this] { Wake(); });
  worker_ = std::thread([this] { Run(); });
}

void KeysOverlay::Stop() {
  if (!worker_.joinable()) return;
  {
    const std::lock_guard<std::mutex> guard(lock_);
    stopping_ = true;
  }
  changed_.notify_one();
  worker_.join();
  stopping_ = false;
  SetFeed(nullptr);
  feed_->Watch(false, false);
  pose_->wanted = false;
  stack_->Show(ItemLayer{Item::kKeys, {}});
  attachment_.reset();
  drawn_ = {};
}

void KeysOverlay::Run() {
  std::unique_lock<std::mutex> guard(lock_);
  while (!stopping_) {
    woken_ = false;
    const KeysSettings settings = settings_;
    const bool in_game = in_game_;
    guard.unlock();
    Refresh(settings, in_game);
    guard.lock();
    changed_.wait(guard, [this] { return stopping_ || woken_; });
  }
}

void KeysOverlay::Draw(Drawn& drawn, const KeysLook& look) {
  if (std::optional<KeysPicture> picture =
          PaintKeys(look, text_, last_id_ + 1)) {
    last_id_ += 2;
    Fill(drawn.layer, *picture);
    drawn.layer.name =
        look.mouse == MouseParts::kOff ? "Keys" : "Keys and mouse";
    drawn.layer.live =
        std::make_shared<LiveKeys>(std::move(*picture), pose_, feed_);
  }
}

void KeysOverlay::Draw(Drawn& drawn, const PadLook& look) {
  const auto started = std::chrono::steady_clock::now();
  PadPicture picture = PaintPad(look, last_id_ + 1);
  const std::chrono::duration<double, std::milli> took =
      std::chrono::steady_clock::now() - started;
  std::fprintf(stderr, "  [overlay] controller %ux%u painted in %.1f ms\n",
               picture.bitmap->width, picture.bitmap->height, took.count());
  last_id_ += 2;
  Fill(drawn.layer, picture);
  drawn.layer.name = "Controller";
  drawn.layer.live =
      std::make_shared<LivePad>(std::move(picture), pose_, feed_);
}

void KeysOverlay::Refresh(const KeysSettings& settings, bool in_game) {
  const bool editing = stack_->editing(),
             wanted = editing || (in_game && settings.on);
  // Before the picture, so a press while it is drawn is there to light it.
  feed_->Watch(wanted, settings.mouse == MouseParts::kMovement, settings.device,
               editing);
  const bool pad = feed_->shows_pad();
  const std::uint32_t height = stack_->height();
  if (wanted && height > 0) {
    const Style style = stack_->StyleOf(Item::kKeys);
    const float scale = stack_->scale();
    Drawn& drawn = drawn_[pad ? 1 : 0];
    const auto draw = [&](const auto& look) {
      if (drawn.look && *drawn.look == std::variant<KeysLook, PadLook>(look))
        return;
      Draw(drawn, look);
      drawn.look = look;
    };
    if (pad) {
      const PadKind kind = settings.controller.value_or(CurrentPadKind());
      draw(PadLook{settings.style, kind, scale * style.size, style.opacity});
    } else {
      draw(KeysLook{settings.style, settings.preset, settings.mouse,
                    scale * style.size, style.opacity});
    }
    ItemLayer& layer = drawn.layer;
    layer.layer.x = static_cast<std::int32_t>(std::lround(kMargin * scale));
    layer.layer.y = static_cast<std::int32_t>(height) -
                    static_cast<std::int32_t>(layer.layer.height) -
                    static_cast<std::int32_t>(std::lround(kMargin * scale));
    layer.slot = nullptr;
    if (editing && layer.live != nullptr) {
      const SlotLook slot{{layer.layer.width, layer.layer.height},
                          layer.radius,
                          stack_->panel_scale(),
                          std::string(layer.name)};
      layer.slot = slot_.Paint(slot, text_, ++last_id_);
    }
    if (layer.live != nullptr) stack_->Show(layer);
  }
  if (pose_->wanted.exchange(wanted) != wanted) stack_->Stir();
}

}  // namespace nightcap::overlay
