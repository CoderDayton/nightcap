#include "runtime/roblox_text_surface_overlay.h"

#include <SDL3/SDL.h>
#include <SDL3_ttf/SDL_ttf.h>
#include <fontconfig/fontconfig.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "runtime/hud_font.h"
#include "runtime/hud_panel_layers.h"
#include "runtime/roblox_text_font_resolver.h"
#include "runtime/server_info_overlay.h"

namespace mocktail {
namespace runtime {
namespace {

constexpr std::size_t kMaximumRasterTextBytes = 4096;
constexpr std::uint64_t kMaximumOverlayPixels = 16ULL * 1024ULL * 1024ULL;
constexpr std::size_t kMaximumFallbackFonts = 8;

std::mutex g_active_overlay_mutex;
RobloxTextSurfaceOverlay* g_active_overlay = nullptr;
std::atomic<bool> g_overlay_may_present{false};

void SecureClear(std::string* value) {
  if (value == nullptr) {
    return;
  }
  volatile char* bytes = value->empty() ? nullptr : value->data();
  for (std::size_t index = 0; index < value->size(); ++index) {
    bytes[index] = 0;
  }
  value->clear();
}

void SecureClear(std::vector<std::uint8_t>* value) {
  if (value == nullptr) {
    return;
  }
  volatile std::uint8_t* bytes = value->empty() ? nullptr : value->data();
  for (std::size_t index = 0; index < value->size(); ++index) {
    bytes[index] = 0;
  }
  value->clear();
}

struct SensitiveString {
  ~SensitiveString() { SecureClear(&value); }
  std::string value;
};

bool IsUtf8Continuation(unsigned char value) {
  return (value & 0xC0U) == 0x80U;
}

SensitiveString VisibleTextWindow(
    const RobloxTextOverlayPresentation& presentation, std::size_t* caret_byte,
    std::size_t* selection_begin_byte, std::size_t* selection_end_byte) {
  SensitiveString result;
  const std::string& text = presentation.display_utf8;
  const std::size_t caret = std::min(presentation.caret_utf8_byte, text.size());
  const std::size_t selection_begin =
      std::min(presentation.selection_begin_utf8_byte, text.size());
  const std::size_t selection_end =
      std::min(presentation.selection_end_utf8_byte, text.size());
  if (text.size() <= kMaximumRasterTextBytes) {
    result.value = text;
    *caret_byte = caret;
    *selection_begin_byte = std::min(selection_begin, selection_end);
    *selection_end_byte = std::max(selection_begin, selection_end);
    return result;
  }

  const std::size_t half = kMaximumRasterTextBytes / 2;
  std::size_t begin = caret > half ? caret - half : 0;
  std::size_t end = std::min(text.size(), begin + kMaximumRasterTextBytes);
  if (end - begin < kMaximumRasterTextBytes && begin != 0) {
    begin = end - kMaximumRasterTextBytes;
  }
  while (begin < text.size() &&
         IsUtf8Continuation(static_cast<unsigned char>(text[begin]))) {
    ++begin;
  }
  while (end > begin && end < text.size() &&
         IsUtf8Continuation(static_cast<unsigned char>(text[end]))) {
    --end;
  }
  result.value.assign(text.data() + begin, end - begin);
  *caret_byte = std::min(caret - begin, result.value.size());
  const auto map_to_window = [begin, end](std::size_t byte) {
    if (byte <= begin) {
      return std::size_t{0};
    }
    if (byte >= end) {
      return end - begin;
    }
    return byte - begin;
  };
  *selection_begin_byte =
      map_to_window(std::min(selection_begin, selection_end));
  *selection_end_byte = map_to_window(std::max(selection_begin, selection_end));
  return result;
}

std::vector<std::string> ResolveFontFiles(
    const RobloxTextFontSelection& selection) {
  std::vector<std::string> files;
  const char* configured = std::getenv("MOCKTAIL_TEXT_FONT");
  if (configured != nullptr && configured[0] != '\0') {
    files.emplace_back(configured);
  } else if (!selection.primary_file.empty()) {
    files.push_back(selection.primary_file);
  }
  files.insert(files.end(), selection.emoji_files.begin(),
               selection.emoji_files.end());
  if (!FcInit()) {
    return files;
  }

  // The sorted sans list rarely reaches an emoji font before the cap, so ask
  // for the system emoji font by name ahead of it.
  FcPattern* emoji = FcNameParse(reinterpret_cast<const FcChar8*>("emoji"));
  if (emoji != nullptr) {
    FcConfigSubstitute(nullptr, emoji, FcMatchPattern);
    FcDefaultSubstitute(emoji);
    FcResult emoji_result = FcResultNoMatch;
    FcPattern* matched = FcFontMatch(nullptr, emoji, &emoji_result);
    FcPatternDestroy(emoji);
    FcChar8* file = nullptr;
    if (matched != nullptr &&
        FcPatternGetString(matched, FC_FILE, 0, &file) == FcResultMatch &&
        file != nullptr && file[0] != '\0') {
      const std::string candidate(reinterpret_cast<const char*>(file));
      if (std::find(files.begin(), files.end(), candidate) == files.end()) {
        files.push_back(candidate);
      }
    }
    if (matched != nullptr) {
      FcPatternDestroy(matched);
    }
  }

  FcPattern* pattern = FcNameParse(reinterpret_cast<const FcChar8*>("sans"));
  if (pattern == nullptr) {
    return files;
  }
  FcConfigSubstitute(nullptr, pattern, FcMatchPattern);
  FcDefaultSubstitute(pattern);
  FcResult result = FcResultNoMatch;
  FcFontSet* fonts = FcFontSort(nullptr, pattern, FcTrue, nullptr, &result);
  FcPatternDestroy(pattern);
  if (fonts == nullptr) {
    return files;
  }
  for (int index = 0;
       index < fonts->nfont && files.size() < kMaximumFallbackFonts; ++index) {
    FcChar8* file = nullptr;
    if (FcPatternGetString(fonts->fonts[index], FC_FILE, 0, &file) !=
            FcResultMatch ||
        file == nullptr || file[0] == '\0') {
      continue;
    }
    const std::string candidate(reinterpret_cast<const char*>(file));
    if (std::find(files.begin(), files.end(), candidate) == files.end()) {
      files.push_back(candidate);
    }
  }
  FcFontSetDestroy(fonts);
  return files;
}

void SetPixel(std::vector<std::uint8_t>* pixels, int width, int x, int y,
              std::uint8_t red, std::uint8_t green, std::uint8_t blue,
              std::uint8_t alpha) {
  if (pixels == nullptr || x < 0 || y < 0 || x >= width) {
    return;
  }
  const std::size_t offset =
      (static_cast<std::size_t>(y) * static_cast<std::size_t>(width) +
       static_cast<std::size_t>(x)) *
      4;
  if (offset + 3 >= pixels->size()) {
    return;
  }
  (*pixels)[offset] = red;
  (*pixels)[offset + 1] = green;
  (*pixels)[offset + 2] = blue;
  (*pixels)[offset + 3] = alpha;
}

void BlendSurface(const SDL_Surface* surface, int destination_x,
                  int destination_y, int clip_left, int clip_top,
                  int clip_right, int clip_bottom, int destination_width,
                  std::uint8_t opacity,
                  std::vector<std::uint8_t>* destination) {
  if (surface == nullptr || surface->pixels == nullptr ||
      destination == nullptr) {
    return;
  }
  const auto* source = static_cast<const std::uint8_t*>(surface->pixels);
  for (int source_y = 0; source_y < surface->h; ++source_y) {
    const int y = destination_y + source_y;
    if (y < clip_top || y >= clip_bottom) {
      continue;
    }
    for (int source_x = 0; source_x < surface->w; ++source_x) {
      const int x = destination_x + source_x;
      if (x < clip_left || x >= clip_right) {
        continue;
      }
      const std::size_t source_offset =
          static_cast<std::size_t>(source_y) *
              static_cast<std::size_t>(surface->pitch) +
          static_cast<std::size_t>(source_x) * 4;
      const std::size_t destination_offset =
          (static_cast<std::size_t>(y) *
               static_cast<std::size_t>(destination_width) +
           static_cast<std::size_t>(x)) *
          4;
      const std::uint32_t coverage = source[source_offset + 3];
      const std::uint32_t alpha = (coverage * opacity + 127U) / 255U;
      if (alpha == 0) {
        continue;
      }
      for (std::size_t channel = 0; channel < 3; ++channel) {
        (*destination)[destination_offset + channel] =
            static_cast<std::uint8_t>(std::min(
                255U, (source[source_offset + channel] * 255U + coverage / 2U) /
                          coverage));
      }
      (*destination)[destination_offset + 3] = static_cast<std::uint8_t>(alpha);
    }
  }
}

Status RasterizationFailure(const char* operation) {
  std::string message = operation != nullptr ? operation : "text rasterization";
  const char* detail = SDL_GetError();
  if (detail != nullptr && detail[0] != '\0') {
    message.append(": ").append(detail);
  }
  return Status::Error(StatusCode::kPlatformError, std::move(message));
}

SDL_Color ResolveTextColor(std::int32_t packed_color) {
  const std::uint32_t packed = static_cast<std::uint32_t>(packed_color);
  const std::uint8_t alpha = static_cast<std::uint8_t>(packed >> 24U);
  if (alpha == 0) {
    return {212, 216, 225, 255};
  }
  return {static_cast<std::uint8_t>(packed >> 16U),
          static_cast<std::uint8_t>(packed >> 8U),
          static_cast<std::uint8_t>(packed), alpha};
}

struct TextBytePosition {
  int x = 0;
  int y = 0;
  int height = 0;
};

TextBytePosition TextPosition(TTF_Text* layout, std::size_t byte_offset,
                              int text_width, bool single_line) {
  if (layout == nullptr) {
    return {};
  }
  TTF_SubString substring{};
  const int offset = static_cast<int>(std::min<std::size_t>(
      byte_offset, static_cast<std::size_t>(std::numeric_limits<int>::max())));
  if (!TTF_GetTextSubString(layout, offset, &substring)) {
    return {};
  }
  TextBytePosition position;
  position.x = substring.rect.x;
  position.y = substring.rect.y;
  position.height = substring.rect.h;
  if ((substring.flags & TTF_SUBSTRING_TEXT_END) != 0) {
    // Trailing whitespace has no ink, so the final cluster rect stops short of
    // the laid-out width that a caret at the end of a single line sits behind.
    position.x = single_line ? text_width
                             : std::min(text_width,
                                        substring.rect.x + substring.rect.w);
  }
  return position;
}

// SDL_ttf 3.2's surface text engine sizes each glyph from its outline. COLR
// emoji such as Roblox's TwemojiMozilla have an empty base outline, so they
// keep their advance but draw nothing. Fill those clusters from the font's own
// renderer, which uses the color layers.
void DrawBlankColorClusters(TTF_Text* layout, TTF_Font* font,
                            const std::string& text, SDL_Color color,
                            SDL_Surface* surface) {
  if (layout == nullptr || font == nullptr || surface == nullptr ||
      surface->pixels == nullptr) {
    return;
  }
  const auto* pixels = static_cast<const std::uint8_t*>(surface->pixels);
  const auto has_ink = [surface, pixels](const SDL_Rect& rect) {
    const int right = std::min(surface->w, rect.x + rect.w);
    const int bottom = std::min(surface->h, rect.y + rect.h);
    for (int y = std::max(0, rect.y); y < bottom; ++y) {
      for (int x = std::max(0, rect.x); x < right; ++x) {
        if (pixels[static_cast<std::size_t>(y) *
                       static_cast<std::size_t>(surface->pitch) +
                   static_cast<std::size_t>(x) * 4 + 3] != 0) {
          return true;
        }
      }
    }
    return false;
  };
  TTF_SubString substring{};
  bool found = TTF_GetTextSubString(layout, 0, &substring);
  while (found && (substring.flags & TTF_SUBSTRING_TEXT_END) == 0) {
    // Single-byte clusters are ASCII, which never comes from a color font.
    if (substring.length > 1 && substring.offset >= 0 &&
        static_cast<std::size_t>(substring.offset) +
                static_cast<std::size_t>(substring.length) <=
            text.size() &&
        !has_ink(substring.rect)) {
      SDL_Surface* glyph = TTF_RenderText_Blended(
          font, text.data() + substring.offset,
          static_cast<std::size_t>(substring.length), color);
      if (glyph != nullptr) {
        SDL_Rect destination{substring.rect.x, substring.rect.y, 0, 0};
        (void)SDL_BlitSurface(glyph, nullptr, surface, &destination);
        SDL_DestroySurface(glyph);
      }
    }
    TTF_SubString next{};
    found = TTF_GetNextTextSubString(layout, &substring, &next);
    substring = next;
  }
}

}  // namespace

RobloxTextSurfaceOverlay::~RobloxTextSurfaceOverlay() { (void)Shutdown(); }

Status RobloxTextSurfaceOverlay::Initialize(
    RobloxTextOverlayViewport viewport) {
  if (!viewport.valid()) {
    return Status::Error(StatusCode::kInvalidArgument,
                         "text surface overlay viewport is invalid");
  }
  std::lock_guard<std::mutex> active_lock(g_active_overlay_mutex);
  std::lock_guard<std::mutex> lock(mutex_);
  if (initialized_ || g_active_overlay != nullptr) {
    return Status::Error(StatusCode::kFailedPrecondition,
                         "text surface overlay is already initialized");
  }
  viewport_ = viewport;
  failure_ = Status::Ok();
  initialized_ = true;
  g_active_overlay = this;
  g_overlay_may_present.store(false, std::memory_order_release);
  return Status::Ok();
}

Status RobloxTextSurfaceOverlay::Shutdown() {
  std::lock_guard<std::mutex> active_lock(g_active_overlay_mutex);
  std::lock_guard<std::mutex> lock(mutex_);
  const bool owned_active_overlay = g_active_overlay == this;
  if (owned_active_overlay) {
    g_active_overlay = nullptr;
  }
  state_.Reset();
  ClearFrameLocked();
  CloseFontsLocked();
  viewport_ = {};
  initialized_ = false;
  if (owned_active_overlay) {
    g_overlay_may_present.store(false, std::memory_order_release);
  }
  return failure_;
}

Status RobloxTextSurfaceOverlay::UpdateViewport(
    RobloxTextOverlayViewport viewport) {
  if (!viewport.valid()) {
    return Status::Error(StatusCode::kInvalidArgument,
                         "text surface overlay viewport is invalid");
  }
  std::lock_guard<std::mutex> lock(mutex_);
  if (!initialized_) {
    return Status::Error(StatusCode::kFailedPrecondition,
                         "text surface overlay is not initialized");
  }
  viewport_ = viewport;
  return Status::Ok();
}

namespace {
std::mutex g_display_mirror_mutex;
RobloxTextDisplaySink g_display_mirror;
// Lets a text update skip the lock while no mirror is installed.
std::atomic<bool> g_display_mirror_set{false};
}  // namespace

void SetRobloxTextDisplayMirror(RobloxTextDisplaySink sink) {
  std::lock_guard<std::mutex> lock(g_display_mirror_mutex);
  g_display_mirror = sink;
  g_display_mirror_set.store(sink.update != nullptr,
                             std::memory_order_release);
}

RobloxTextDisplaySink RobloxTextSurfaceOverlay::sink() {
  return {this, &RobloxTextSurfaceOverlay::UpdateCallback};
}

void RobloxTextSurfaceOverlay::UpdateCallback(
    void* context, const RobloxTextDisplayUpdate& update) {
  if (context != nullptr) {
    static_cast<RobloxTextSurfaceOverlay*>(context)->ApplyUpdate(update);
  }
  if (!g_display_mirror_set.load(std::memory_order_acquire)) {
    return;
  }
  std::lock_guard<std::mutex> lock(g_display_mirror_mutex);
  if (g_display_mirror.update != nullptr) {
    g_display_mirror.update(g_display_mirror.context, update);
  }
}

void RobloxTextSurfaceOverlay::ApplyUpdate(
    const RobloxTextDisplayUpdate& update) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (!initialized_) {
    return;
  }
  bool changed = false;
  Status status = state_.Apply(update, viewport_, &changed);
  if (!status.ok()) {
    RecordFailureLocked(std::move(status));
    return;
  }
  if (!changed) {
    return;
  }
  ++state_revision_;
  if (state_revision_ == 0) {
    ++state_revision_;
  }
  const RobloxTextOverlayPresentation& presentation = state_.presentation();
  const bool drawable = presentation.visible && presentation.geometry.valid();
  if (!drawable) {
    ClearFrameLocked();
  }
  // Publish only after the synchronized state/revision transition is fully
  // committed. A stale true merely takes the slow path; false must never hide
  // a drawable committed presentation.
  g_overlay_may_present.store(drawable, std::memory_order_release);
}

bool RobloxTextSurfaceOverlay::QueryFrame(MocktailTextOverlayFrameInfo* frame) {
  if (frame == nullptr) {
    return false;
  }
  std::lock_guard<std::mutex> lock(mutex_);
  *frame = {};
  frame->revision = state_revision_;
  if (!initialized_) {
    return false;
  }
  const RobloxTextOverlayPresentation& presentation = state_.presentation();
  if (!presentation.visible) {
    return true;
  }
  if (!presentation.geometry.valid()) {
    return true;
  }
  if (raster_revision_ != state_revision_) {
    Status status = RasterizeLocked();
    if (!status.ok()) {
      RecordFailureLocked(std::move(status));
      return false;
    }
  }
  if (rgba_.empty() || !presentation.geometry.valid()) {
    return false;
  }
  frame->visible = 1;
  frame->coordinate_width =
      static_cast<std::uint32_t>(viewport_.coordinate_width());
  frame->coordinate_height =
      static_cast<std::uint32_t>(viewport_.coordinate_height());
  frame->x = presentation.geometry.x;
  frame->y = presentation.geometry.y;
  frame->width = static_cast<std::uint32_t>(presentation.geometry.width);
  frame->height = static_cast<std::uint32_t>(presentation.geometry.height);
  frame->row_bytes = frame->width * 4;
  frame->rgba_bytes = rgba_.size();
  return true;
}

bool RobloxTextSurfaceOverlay::CopyFrame(std::uint64_t revision, void* rgba,
                                         std::size_t rgba_capacity) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (!initialized_ || revision == 0 || revision != raster_revision_ ||
      rgba == nullptr || rgba_capacity < rgba_.size() || rgba_.empty()) {
    return false;
  }
  std::memcpy(rgba, rgba_.data(), rgba_.size());
  return true;
}

Status RobloxTextSurfaceOverlay::RasterizeLocked() {
  const RobloxTextOverlayPresentation& presentation = state_.presentation();
  if (!presentation.visible || !presentation.geometry.valid()) {
    return Status::Error(StatusCode::kFailedPrecondition,
                         "visible text surface geometry is unavailable");
  }
  const std::uint64_t width = presentation.geometry.width;
  const std::uint64_t height = presentation.geometry.height;
  if (width * height > kMaximumOverlayPixels ||
      width * height > std::numeric_limits<std::size_t>::max() / 4) {
    return Status::Error(StatusCode::kUnsupported,
                         "text surface dimensions exceed the safety limit");
  }

  std::vector<std::uint8_t> candidate(
      static_cast<std::size_t>(width * height * 4), 0);
  const int frame_width = static_cast<int>(width);
  const int frame_height = static_cast<int>(height);
  // Apply only the UIPadding Roblox reports in NativeTextBoxInfo; when unset
  // (0), use Roblox's text bounds directly. Clamp so padding can never invert
  // or collapse the drawable clip box.
  const int clip_left =
      std::clamp(presentation.padding_left, 0, std::max(0, frame_width - 1));
  const int clip_right = std::clamp(frame_width - presentation.padding_right,
                                    clip_left + 1, frame_width);
  const int clip_top =
      std::clamp(presentation.padding_top, 0, std::max(0, frame_height - 1));
  const int clip_bottom = std::clamp(frame_height - presentation.padding_bottom,
                                     clip_top + 1, frame_height);
  const int available_width = std::max(1, clip_right - clip_left);
  const bool wrapped_layout =
      presentation.multiline || presentation.text_wrapped;

  const RobloxTextFontSelection font_selection =
      ResolveRobloxTextFont(presentation.font);
  const float native_point_size =
      std::isfinite(presentation.font_size) ? presentation.font_size : 0.0F;
  const float point_size =
      native_point_size > 0.0F
          ? std::clamp(native_point_size * font_selection.size_scale, 1.0F,
                       512.0F)
          : std::clamp(static_cast<float>(height) * 0.38F, 12.0F, 28.0F);
  if (Status status = OpenFontsLocked(presentation.font, point_size);
      !status.ok()) {
    SecureClear(&candidate);
    return status;
  }
  const std::vector<TTF_Font*>& fonts = fonts_;
  if (wrapped_layout) {
    TTF_HorizontalAlignment alignment = TTF_HORIZONTAL_ALIGN_LEFT;
    if (presentation.x_alignment == 1) {
      alignment = TTF_HORIZONTAL_ALIGN_RIGHT;
    } else if (presentation.x_alignment == 2) {
      alignment = TTF_HORIZONTAL_ALIGN_CENTER;
    }
    TTF_SetFontWrapAlignment(fonts.front(), alignment);
  }

  std::size_t caret_byte = 0;
  std::size_t selection_begin_byte = 0;
  std::size_t selection_end_byte = 0;
  SensitiveString text = VisibleTextWindow(
      presentation, &caret_byte, &selection_begin_byte, &selection_end_byte);
  SDL_Surface* rendered = nullptr;
  const SDL_Color text_color = ResolveTextColor(presentation.text_color);
  TTF_TextEngine* engine = TTF_CreateSurfaceTextEngine();
  TTF_Text* layout = engine != nullptr
                         ? TTF_CreateText(engine, fonts.front(), text.value.data(),
                                          text.value.size())
                         : nullptr;
  bool success = layout != nullptr;
  if (success && wrapped_layout) {
    success = TTF_SetTextWrapWidth(layout, available_width) &&
              TTF_SetTextWrapWhitespaceVisible(layout, true);
  }
  int text_width = 0;
  int text_height = std::max(1, TTF_GetFontHeight(fonts.front()));
  TextBytePosition caret_position;
  TextBytePosition selection_begin_position;
  TextBytePosition selection_end_position;
  if (success) {
    success = TTF_GetTextSize(layout, &text_width, &text_height);
  }
  if (success) {
    caret_position =
        TextPosition(layout, caret_byte, text_width, !wrapped_layout);
    selection_begin_position = TextPosition(layout, selection_begin_byte,
                                            text_width, !wrapped_layout);
    selection_end_position =
        TextPosition(layout, selection_end_byte, text_width, !wrapped_layout);
  }
  if (success && !text.value.empty()) {
    rendered = SDL_CreateSurface(std::max(1, text_width),
                                 std::max(1, text_height),
                                 SDL_PIXELFORMAT_RGBA32);
    success = rendered != nullptr &&
              TTF_SetTextColor(layout, text_color.r, text_color.g, text_color.b,
                               255) &&
              TTF_DrawSurfaceText(layout, 0, 0, rendered);
    if (success) {
      DrawBlankColorClusters(
          layout, fonts.front(), text.value,
          {text_color.r, text_color.g, text_color.b, 255}, rendered);
    }
  }

  Status status = Status::Ok();
  if (!success) {
    status = RasterizationFailure("unable to rasterize Unicode text");
  } else {
    int text_offset = 0;
    if (!wrapped_layout && text_width <= available_width) {
      if (presentation.x_alignment == 1) {
        text_offset = available_width - text_width;
      } else if (presentation.x_alignment == 2) {
        text_offset = (available_width - text_width) / 2;
      }
    } else if (!wrapped_layout && caret_position.x > available_width - 3) {
      text_offset = available_width - 3 - caret_position.x;
    }
    int text_y = clip_top;
    if (presentation.y_alignment == 1) {
      text_y = std::max(
          clip_top, clip_top + ((clip_bottom - clip_top) - text_height) / 2);
    } else if (presentation.y_alignment == 2) {
      text_y = std::max(clip_top, clip_bottom - text_height);
    }
    const auto fill_highlight = [&](int left, int top, int right, int bottom) {
      const int bounded_left = std::clamp(left, clip_left, clip_right);
      const int bounded_right = std::clamp(right, bounded_left, clip_right);
      const int bounded_top = std::clamp(top, clip_top, clip_bottom);
      const int bounded_bottom = std::clamp(bottom, bounded_top, clip_bottom);
      for (int y = bounded_top; y < bounded_bottom; ++y) {
        for (int x = bounded_left; x < bounded_right; ++x) {
          SetPixel(&candidate, frame_width, x, y, 65, 132, 228, 112);
        }
      }
    };
    if (selection_begin_byte != selection_end_byte) {
      if (wrapped_layout && layout != nullptr) {
        const std::size_t range_bytes =
            selection_end_byte - selection_begin_byte;
        const int range_offset = static_cast<int>(std::min<std::size_t>(
            selection_begin_byte,
            static_cast<std::size_t>(std::numeric_limits<int>::max())));
        const int range_length = static_cast<int>(std::min<std::size_t>(
            range_bytes,
            static_cast<std::size_t>(std::numeric_limits<int>::max())));
        int count = 0;
        TTF_SubString** substrings = TTF_GetTextSubStringsForRange(
            layout, range_offset, range_length, &count);
        if (substrings != nullptr) {
          for (int index = 0; index < count; ++index) {
            const TTF_SubString* substring = substrings[index];
            if (substring == nullptr) {
              continue;
            }
            fill_highlight(
                clip_left + text_offset + substring->rect.x,
                text_y + substring->rect.y,
                clip_left + text_offset + substring->rect.x + substring->rect.w,
                text_y + substring->rect.y + substring->rect.h);
          }
          SDL_free(substrings);
        }
      } else {
        fill_highlight(
            clip_left + text_offset +
                std::min(selection_begin_position.x, selection_end_position.x),
            text_y,
            clip_left + text_offset +
                std::max(selection_begin_position.x, selection_end_position.x),
            text_y + text_height);
      }
    }
    if (rendered != nullptr) {
      BlendSurface(rendered, clip_left + text_offset, text_y, clip_left,
                   clip_top, clip_right, clip_bottom, frame_width, text_color.a,
                   &candidate);
    }
    const int caret_screen_x =
        std::clamp(clip_left + text_offset + caret_position.x, clip_left,
                   std::max(clip_left, clip_right - 2));
    const int caret_line_height =
        caret_position.height > 0
            ? caret_position.height
            : std::max(1, TTF_GetFontHeight(fonts.front()));
    const int caret_height =
        std::min(std::max(12, caret_line_height), clip_bottom - clip_top);
    const int caret_y =
        std::clamp(text_y + caret_position.y, clip_top,
                   std::max(clip_top, clip_bottom - caret_height));
    for (int y = caret_y; y < caret_y + caret_height; ++y) {
      SetPixel(&candidate, frame_width, caret_screen_x, y, text_color.r,
               text_color.g, text_color.b, text_color.a);
    }
  }

  if (rendered != nullptr) {
    SDL_DestroySurface(rendered);
  }
  if (layout != nullptr) {
    TTF_DestroyText(layout);
  }
  if (engine != nullptr) {
    TTF_DestroySurfaceTextEngine(engine);
  }

  if (!status.ok()) {
    SecureClear(&candidate);
    return status;
  }
  SecureClear(&rgba_);
  rgba_ = std::move(candidate);
  raster_revision_ = state_revision_;
  if (!ready_logged_) {
    ready_logged_ = true;
    std::fprintf(stderr,
                 "  [input] same-surface TextBox raster ready "
                 "(SDL3_ttf/FreeType/HarfBuzz)\n");
  }
  return Status::Ok();
}

Status RobloxTextSurfaceOverlay::OpenFontsLocked(std::int32_t font,
                                                 float point_size) {
  if (!fonts_.empty() && fonts_font_ == font &&
      fonts_point_size_ == point_size) {
    return Status::Ok();
  }
  if (!TTF_Init()) {
    return RasterizationFailure("unable to initialize SDL3_ttf");
  }
  const Uint64 started = SDL_GetTicksNS();
  const std::vector<std::string> files =
      ResolveFontFiles(ResolveRobloxTextFont(font));
  std::vector<TTF_Font*> opened;
  opened.reserve(files.size());
  for (const std::string& file : files) {
    TTF_Font* candidate = OpenTtfFont(file.c_str(), point_size);
    if (candidate != nullptr) {
      opened.push_back(candidate);
    }
  }
  std::fprintf(stderr, "  [input] TextBox fonts opened ms=%.1f files=%zu\n",
               static_cast<double>(SDL_GetTicksNS() - started) / 1e6,
               opened.size());
  // A failed reopen leaves the fonts already rendering in place.
  if (opened.empty()) {
    TTF_Quit();
    return RasterizationFailure("unable to open a Roblox or fallback font");
  }
  for (std::size_t index = 1; index < opened.size(); ++index) {
    (void)TTF_AddFallbackFont(opened.front(), opened[index]);
  }
  CloseFontsLocked();
  fonts_ = std::move(opened);
  ttf_initialized_ = true;
  fonts_font_ = font;
  fonts_point_size_ = point_size;
  return Status::Ok();
}

void RobloxTextSurfaceOverlay::CloseFontsLocked() {
  if (!fonts_.empty()) {
    TTF_ClearFallbackFonts(fonts_.front());
    for (auto iterator = fonts_.rbegin(); iterator != fonts_.rend();
         ++iterator) {
      CloseTtfFont(*iterator);
    }
    fonts_.clear();
  }
  fonts_font_ = 0;
  fonts_point_size_ = 0.0F;
  if (ttf_initialized_) {
    TTF_Quit();
    ttf_initialized_ = false;
  }
}

void RobloxTextSurfaceOverlay::ClearFrameLocked() {
  SecureClear(&rgba_);
  raster_revision_ = 0;
}

void RobloxTextSurfaceOverlay::RecordFailureLocked(Status status) {
  if (status.ok()) {
    return;
  }
  failure_ = std::move(status);
  if (!failure_logged_) {
    failure_logged_ = true;
    std::fprintf(stderr, "  [input] same-surface TextBox raster failed: %s\n",
                 failure_.message().c_str());
  }
}

}  // namespace runtime
}  // namespace mocktail

extern "C" bool mocktail_text_overlay_may_present() {
  return mocktail::runtime::g_overlay_may_present.load(
             std::memory_order_acquire) ||
         mocktail::runtime::ServerInfoOverlay::MayPresent() ||
         mocktail::runtime::HudPanelLayers::Any();
}

extern "C" bool mocktail_text_overlay_query(
    MocktailTextOverlayFrameInfo* frame) {
  {
    std::lock_guard<std::mutex> lock(
        mocktail::runtime::g_active_overlay_mutex);
    if (mocktail::runtime::g_active_overlay != nullptr &&
        mocktail::runtime::g_active_overlay->QueryFrame(frame) &&
        frame->visible != 0) {
      return true;
    }
  }
  MocktailTextOverlayFrameInfo server_info{};
  if (mocktail::runtime::ServerInfoOverlay::QueryFrame(&server_info)) {
    *frame = server_info;
    return true;
  }
  return false;
}

extern "C" std::uint32_t nightcap_text_overlay_query_layers(
    MocktailTextOverlayFrameInfo* frames, std::uint32_t capacity) {
  if (frames == nullptr || capacity == 0) {
    return 0;
  }
  MocktailTextOverlayFrameInfo text{};
  {
    std::lock_guard<std::mutex> lock(
        mocktail::runtime::g_active_overlay_mutex);
    if (mocktail::runtime::g_active_overlay == nullptr ||
        !mocktail::runtime::g_active_overlay->QueryFrame(&text)) {
      text.visible = 0;
    }
  }
  std::uint32_t count = 0;
  // While typing, the text box replaces the HUD, as the single query does.
  MocktailTextOverlayFrameInfo server_info{};
  if (text.visible == 0 &&
      mocktail::runtime::ServerInfoOverlay::QueryFrame(&server_info) &&
      server_info.visible != 0) {
    frames[count++] = server_info;
  }
  // The text box keeps the top slot even when panels fill the rest.
  const std::uint32_t text_slot = text.visible != 0 ? 1 : 0;
  if (count + text_slot < capacity) {
    count += mocktail::runtime::HudPanelLayers::Query(
        frames + count, capacity - count - text_slot);
  }
  if (text.visible != 0 && count < capacity) {
    frames[count++] = text;
  }
  return count;
}

extern "C" bool mocktail_text_overlay_copy(std::uint64_t revision, void* rgba,
                                           std::size_t rgba_capacity) {
  if ((revision & mocktail::runtime::ServerInfoOverlay::kRevisionBit) != 0) {
    return mocktail::runtime::ServerInfoOverlay::CopyFrame(revision, rgba,
                                                          rgba_capacity);
  }
  if ((revision & mocktail::runtime::HudPanelLayers::kRevisionBit) != 0) {
    return mocktail::runtime::HudPanelLayers::Copy(revision, rgba, rgba_capacity);
  }
  std::lock_guard<std::mutex> lock(mocktail::runtime::g_active_overlay_mutex);
  return mocktail::runtime::g_active_overlay != nullptr &&
         mocktail::runtime::g_active_overlay->CopyFrame(revision, rgba,
                                                        rgba_capacity);
}
