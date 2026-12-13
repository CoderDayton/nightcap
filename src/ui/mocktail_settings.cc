#include <SDL3/SDL.h>
#include <adwaita.h>
#include <unistd.h>
#include <fontconfig/fontconfig.h>
// After fontconfig.h, which defines its types.
#include <fontconfig/fcfreetype.h>

#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "mocktail/platform/application_id.h"
#include "mocktail/platform/sdl_window_icon_data.h"
#include "runtime/custom_font.h"
#include "runtime/launcher.h"
#include "runtime/place_cache.h"
#include "runtime/server_history.h"
#include "runtime/environment.h"
#include "compat/elf_build_id.h"
#include "runtime/payload_update_preflight.h"
#include "update/roblox_update_offer.h"
#include "runtime/roblox_launch_uri.h"
#include "runtime/session_log.h"
#include "runtime/roblox_cache.h"
#include "runtime/running_instance.h"
#include "runtime/runtime_paths.h"
#include "runtime/single_instance_lock.h"
#include "accessible_rows.h"
#include "fflag_editor.h"
#include "launcher_pages.h"
#include "ui/launcher_model.h"
#include "plugins_page.h"
#include "nightcap/ui/icon_resource_data.h"
#include "ui/cursor_slots.h"
#include "ui/link_handler.h"
#include "ui/settings_model.h"
#include "ui/sky_pack.h"
#include "ui/sound_slots.h"

namespace {

using mocktail::ui::ChoiceIndex;
using mocktail::ui::DeviceChoice;
using mocktail::ui::FFlagsDocument;
using mocktail::ui::NewNumberRow;
using mocktail::ui::SetAccessibleLabel;
using mocktail::ui::SpinOf;
using mocktail::ui::FrameRate;
using mocktail::ui::FrameRateMode;
using mocktail::ui::kNoChoice;
using mocktail::ui::Setting;
using mocktail::ui::SettingKind;
using mocktail::ui::SettingsDocument;
using mocktail::ui::SettingsGroup;
using mocktail::ui::SettingsPage;

using mocktail::platform::kApplicationId;

// Night theme: always dark, neutral greys and one muted violet accent. Dialogs
// read the same variables, so they match.
constexpr char kWindowStyle[] = R"(
/* GTK sets symbolic stroke width from this weight, not the SVG; 400 reads
   faint at 16 px next to the labels. */
image { -gtk-icon-weight: 700; }
:root {
  --accent-bg-color: #5b4a9c; --accent-color: #a594e0; --accent-fg-color: #ffffff;
  --window-bg-color: #1f1f23; --window-fg-color: #e6e6ea;
  --view-bg-color: #1f1f23; --view-fg-color: #e6e6ea;
  --headerbar-bg-color: #1f1f23; --headerbar-backdrop-color: #1f1f23;
  --headerbar-fg-color: #e6e6ea;
  --sidebar-bg-color: #242429; --sidebar-backdrop-color: #242429;
  --sidebar-fg-color: #e6e6ea;
  --card-bg-color: #2a2a2e; --card-fg-color: #e6e6ea;
  --popover-bg-color: #313137; --popover-fg-color: #e6e6ea;
  --dialog-bg-color: #2a2a2e; --dialog-fg-color: #e6e6ea;
}
.navigation-sidebar > row { min-height: 44px; margin: 1px 6px; padding: 0 14px; }
.navigation-sidebar > row:selected {
  background-color: var(--accent-bg-color); color: #ffffff;
}
/* Every card: one fill, one edge, one radius. */
list.boxed-list, .card, .shelf-empty {
  box-shadow: inset 0 0 0 1px alpha(@window_fg_color, 0.07);
}
.shelf-empty {
  border-radius: 12px; background-color: var(--card-bg-color);
}
.version-pill {
  border-radius: 99px; padding: 2px 10px; min-height: 0;
  background-color: rgba(255, 255, 255, 0.07); font-size: smaller;
}
.version-pill .dot {
  min-width: 6px; min-height: 6px; border-radius: 99px;
  background-color: rgba(230, 230, 234, 0.4);
}
.version-pill.update { background-color: var(--accent-bg-color); color: #ffffff; }
.version-pill.update .dot { background-color: #ffffff; }
.about-name { font-size: 2em; font-weight: 700; }
.about-version { color: rgba(230, 230, 234, 0.6); }
.about-roblox {
  border-radius: 99px; padding: 2px 12px; font-size: smaller;
  background-color: rgba(255, 255, 255, 0.07);
}
.sidebar-title {
  font-size: 1.15em; text-shadow: 0 1px 2px alpha(black, 0.35); padding-left: 0;
}
.sidebar-logo { -gtk-icon-shadow: 0 1px 2px alpha(black, 0.35); }
.notice-bar {
  min-height: 54px; padding-right: 6px; background-color: var(--window-bg-color);
  box-shadow: inset 0 1px alpha(@window_fg_color, 0.1);
}
banner.update-strip.urgent > revealer > widget {
  background-color: color-mix(in srgb, var(--error-bg-color) 35%, transparent);
}
.status-badge {
  border-radius: 99px; padding: 2px 10px; font-weight: bold;
  font-size: smaller; background-color: alpha(@window_fg_color, 0.1);
}
.status-badge.ok {
  background-color: alpha(@success_color, 0.2); color: @success_color;
}
.status-badge.warn {
  background-color: alpha(@warning_color, 0.2); color: @warning_color;
}
.cursor-tile { padding: 4px 8px; }
.cursor-well {
  padding: 4px; border-radius: 8px;
  background-color: alpha(@window_fg_color, 0.07);
}
.cursor-well.empty { padding: 12px; color: alpha(@window_fg_color, 0.45); }
.status-badge.error {
  background-color: alpha(@error_color, 0.2); color: @error_color;
}
/* Launcher: one corner radius, 12px, for every card, tile, picture and
   button; only switches and the round Rejoin buttons differ. */
headerbar.over-banner { background: none; box-shadow: none; }
/* Home's banner. Its backdrop widget fades every background out at the bottom. */
.home-banner { min-height: 292px; }
.home-banner-fill {
  background-color: #26252c;
  background-image: linear-gradient(to bottom, alpha(#5b4a9c, 0.1),
                                    alpha(#5b4a9c, 0) 55%);
}
.home-banner-shade {
  background-image: linear-gradient(to right, alpha(#0e0e12, 0.72),
                                    alpha(#0e0e12, 0.15) 60%);
}
.home-top { margin-top: 58px; }
.home-wordmark {
  font-size: 2.4em; font-weight: 800; letter-spacing: -0.02em;
  text-shadow: 0 1px 2px alpha(black, 0.35);
}
.home-tagline { color: alpha(@window_fg_color, 0.68); }
.home-banner .caption-heading { color: alpha(@window_fg_color, 0.55); }
.home-status {
  padding: 5px 12px; border-radius: 99px; font-size: smaller; font-weight: 600;
  background-color: alpha(#100f16, 0.55);
  box-shadow: inset 0 0 0 1px alpha(white, 0.07);
}
.quick-strip { border-radius: 12px; background-color: alpha(white, 0.07); }
.status-dot { min-width: 9px; min-height: 9px; border-radius: 99px; }
.status-dot.ok { background-color: #57c38a; }
.status-dot.warn { background-color: #e5a50a; }
.quick-tile {
  padding: 10px 14px; min-height: 44px; background-color: alpha(#18171f, 0.9);
}
.quick-tile dropdown > button, .home-banner button, .join-card button,
.launcher-page button:not(.circular) { border-radius: 12px; }
.quick-edit { padding: 2px 10px; min-height: 0; }
.tile-row > flowboxchild { padding: 0; }
.quick-choice > button {
  margin: 0 -6px; padding: 2px 6px; min-height: 28px;
  background: none; box-shadow: none;
}
.quick-choice > button:hover { background-color: alpha(@window_fg_color, 0.08); }
.quick-choice > button > box { border-spacing: 4px; }
.shelf-empty { padding: 28px 16px; }
.server-art, .server-art-small {
  color: rgba(255, 255, 255, 0.85); font-weight: 800;
}
.server-art { border-radius: 12px; font-size: 2em; }
.server-art-small {
  min-width: 36px; min-height: 36px; border-radius: 12px; font-size: 0.85em;
}
.tint-0 { background-color: #3b3560; }
.tint-1 { background-color: #2f4a46; }
.tint-2 { background-color: #4a3a2a; }
.tint-3 { background-color: #2a3a4a; }
.tint-4 { background-color: #40304a; }
.tint-5 { background-color: #4a2f38; }
.server-badge {
  padding: 2px 8px; border-radius: 12px; font-size: smaller; font-weight: 700;
  background-color: rgba(0, 0, 0, 0.45); color: #e6e6ea;
}
.join-card { padding: 7px 7px 7px 10px; border-radius: 12px; }
.join-card entry { background: none; box-shadow: none; }
.launch-bar {
  min-height: 48px; padding: 14px 18px 14px 24px;
  background-color: var(--window-bg-color);
  box-shadow: inset 0 1px alpha(@window_fg_color, 0.1);
}
.launch-play {
  min-height: 44px; min-width: 148px; padding: 0 24px; border-radius: 12px;
  font-size: 1.1em; font-weight: 800;
}
)";

struct SettingsWindow;

struct Row {
  SettingsWindow* window = nullptr;
  const Setting* setting = nullptr;
  GtkWidget* widget = nullptr;
  // The custom frames-per-second row. Only a kFrameRate row has one.
  GtkWidget* custom = nullptr;
  // The button that puts the row back to its default. Shown only while the
  // row is changed.
  GtkWidget* reset = nullptr;
  // The button that opens a file picker. Only a kFile row has one.
  GtkWidget* pick = nullptr;
  // Whether `widget` is an expander row whose own switch is this toggle.
  bool expander_switch = false;
  // A value the file holds that the row does not list. It is shown as one
  // more choice so opening the window never changes it.
  std::string unlisted;
  std::string default_label;
  // Whether the choices have been put in the drop-down yet.
  bool choices_set = false;
  std::vector<DeviceChoice> devices;
  // The text a kText row was last filled with. A field that holds anything
  // else has an edit that is not saved yet.
  std::string shown;
  GtkWidget* sound_play = nullptr;
  GtkWidget* sound_clear = nullptr;
  bool sound_shown = false;
};

struct SettingsWindow {
  SettingsWindow(std::filesystem::path config_file,
                 std::filesystem::path fflags_file)
      : document(std::move(config_file)), fflags(std::move(fflags_file)) {}

  SettingsDocument document;
  FFlagsDocument fflags;
  GtkWidget* widget = nullptr;
  std::deque<Row> rows;
  AdwNavigationSplitView* split = nullptr;
  AdwNavigationPage* content_page = nullptr;
  GtkStack* stack = nullptr;
  AdwToastOverlay* toasts = nullptr;
  std::vector<std::string> output_devices;
  std::vector<std::string> input_devices;
  // The card under the settings that says when changes take effect.
  GtkRevealer* notice = nullptr;
  GtkLabel* notice_label = nullptr;
  // The button on that card that restarts a running Nightcap.
  GtkWidget* restart = nullptr;
  // Both empty when the window was not started by `mocktail --settings`.
  std::filesystem::path instance_lock;
  std::filesystem::path restart_program;
  std::filesystem::path logs_root;
  // The restart question is asked once per window.
  bool asked_restart = false;
  bool restarting = false;
  // A change saved while the restart ran may not reach the new Nightcap.
  bool saved_while_restarting = false;
  bool needs_restart = false;
  // Set once the window is destroyed, after which its widgets are gone.
  bool closed = false;
  // The button on that card that takes the last saved change back.
  GtkWidget* undo = nullptr;
  // Set while rows are filled from the file, so that filling one is not
  // taken for a change by the user.
  bool refreshing = false;
  Row* stepped = nullptr;
  guint stepped_timer = 0;
  // Hides the saved notice when nothing is left to do about it.
  guint notice_timer = 0;
  bool notice_hovered = false;
  std::filesystem::path android_data_root;
  std::filesystem::path roblox_data_lock;
  Row* cache = nullptr;
  GtkWidget* cache_button = nullptr;
  Row* nightcap = nullptr;
  GtkWidget* nightcap_button = nullptr;
  GtkWidget* nightcap_command = nullptr;
  bool nightcap_can_install = false;
  // The newest release, once a check has found one; empty before.
  std::string nightcap_latest;
  GtkListBox* sidebar = nullptr;
  GtkWidget* version_pill = nullptr;
  GtkLabel* version_pill_label = nullptr;
  std::string roblox_version;
  std::filesystem::path asset_overlay_dir;
  std::filesystem::path sky_library;
  GtkWidget* sky_import = nullptr;
  GtkWidget* sky_grid = nullptr;
  // The right-click menu of a library sky, and which sky it is for.
  GtkWidget* sky_menu = nullptr;
  std::string sky_menu_target;
  GSimpleAction* sky_remove = nullptr;
  // The "Importing…" toast, and the flag its Cancel button sets.
  AdwToast* sky_progress = nullptr;
  std::shared_ptr<std::atomic<bool>> sky_stop;
  bool sky_previews_running = false;
  // Greying the grid during a job drops its focus; this puts it back after.
  bool sky_refocus = false;
  // Set while a sky import or switch runs on a worker thread; the Sky row is
  // locked until it ends.
  bool sky_busy = false;
  std::filesystem::path font_dir;
  std::filesystem::path plugins_dir;
  std::filesystem::path plugins_storage_dir;
  GtkWidget* font_clear = nullptr;
  GtkWidget* font_preview = nullptr;
  // Font files already added to Pango for the preview, by path and mtime.
  std::vector<std::string> font_previews;
  bool font_shown = false;
  std::array<GtkWidget*, mocktail::ui::kCursorSlots.size()> cursor_images{};
  GtkWidget* cursor_menu = nullptr;
  mocktail::ui::CursorSlot cursor_slot = mocktail::ui::CursorSlot::kArrow;
  bool cursor_shown = false;
  GtkMediaStream* sound_player = nullptr;
  // What Play and Rejoin start; empty when `mocktail` did not open the window.
  std::filesystem::path play_program;
  // What Play chose, run in place of this process after the window closes.
  std::optional<nightcap::launcher::PlayCommand> pending_game;
  // Opened by `mocktail --settings`: starts on the first settings page.
  bool start_on_settings = false;
  // The options `mocktail` was started with, passed on to Play and joins.
  std::vector<std::string> game_options;
  std::filesystem::path servers_file;
  std::filesystem::path links_marker;
  std::filesystem::path place_cache;
  std::vector<GtkWidget*> tile_rows;
  GtkWidget* launch_bar = nullptr;
  // Translucent fills for launcher.window_opacity; empty while it is 100.
  GtkCssProvider* opacity_style = nullptr;
  int opacity_shown = 100;
  // Home's banner runs under this header bar.
  AdwToolbarView* content_toolbar = nullptr;
  AdwHeaderBar* content_header = nullptr;
  std::function<void()> launcher_refresh;
  std::function<void(bool running)> launcher_game_running;
  std::function<void(bool updating)> launcher_updating;
  std::function<void(const std::string& version)> launcher_roblox_version;
  guint game_timer = 0;
  // Over Home while Roblox or Nightcap is out of date.
  AdwBanner* update_strip = nullptr;
  nightcap::ui::UpdateStripFacts strip_facts;
  nightcap::ui::UpdateStripAction strip_action = nightcap::ui::UpdateStripAction::kNone;
  std::filesystem::path catalog;
  std::string runtime_build_id;
  std::uint64_t roblox_download_bytes = 0;
};

std::string Text(std::string_view text) { return std::string(text); }

bool HideDescendant(GtkWidget* parent, const char* name) {
  for (GtkWidget* child = gtk_widget_get_first_child(parent); child != nullptr;
       child = gtk_widget_get_next_sibling(child)) {
    if (gtk_widget_has_css_class(child, name)) {
      gtk_widget_set_visible(child, FALSE);
      return true;
    }
    if (HideDescendant(child, name)) {
      return true;
    }
  }
  return false;
}

void SetChoices(Row* row) {
  GtkStringList* labels = gtk_string_list_new(nullptr);
  for (const auto& choice : row->setting->choices) {
    const bool relabel = choice.value.empty() && !row->default_label.empty();
    const std::string label =
        relabel ? row->default_label : Text(choice.label);
    gtk_string_list_append(labels, label.c_str());
  }
  if (!row->unlisted.empty()) {
    gtk_string_list_append(labels, row->unlisted.c_str());
  }
  adw_combo_row_set_model(ADW_COMBO_ROW(row->widget), G_LIST_MODEL(labels));
  g_object_unref(labels);
}

std::vector<std::string> AudioDeviceNames(SDL_AudioDeviceID* ids, int count) {
  std::vector<std::string> names;
  for (int index = 0; ids != nullptr && index < count; ++index) {
    if (const char* name = SDL_GetAudioDeviceName(ids[index])) {
      names.emplace_back(name);
    }
  }
  SDL_free(ids);
  return names;
}

void FindAudioDevices(SettingsWindow* window) {
  if (!SDL_InitSubSystem(SDL_INIT_AUDIO)) {
    return;
  }
  int count = 0;
  SDL_AudioDeviceID* ids = SDL_GetAudioPlaybackDevices(&count);
  window->output_devices = AudioDeviceNames(ids, count);
  ids = SDL_GetAudioRecordingDevices(&count);
  window->input_devices = AudioDeviceNames(ids, count);
  SDL_QuitSubSystem(SDL_INIT_AUDIO);
}

void RefreshDeviceRow(Row* row, const std::string& value) {
  const SettingsWindow& window = *row->window;
  std::vector<DeviceChoice> devices = mocktail::ui::DeviceChoices(
      *row->setting,
      row->setting->key == "audio.input_device" ? window.input_devices
                                                : window.output_devices,
      value);
  const std::string chosen =
      value.empty() ? Text(row->setting->default_value) : value;
  guint selected = 0;
  GtkStringList* labels = gtk_string_list_new(nullptr);
  for (std::size_t index = 0; index < devices.size(); ++index) {
    gtk_string_list_append(labels, devices[index].label.c_str());
    if (devices[index].value == chosen) {
      selected = static_cast<guint>(index);
    }
  }
  row->devices = std::move(devices);
  adw_combo_row_set_model(ADW_COMBO_ROW(row->widget), G_LIST_MODEL(labels));
  g_object_unref(labels);
  adw_combo_row_set_selected(ADW_COMBO_ROW(row->widget), selected);
}

// Stands for a sky put in the overlay by hand; no library name can be it.
constexpr char kOtherSky[] = "\n";

// Cached beside each pack's faces; a re-import replaces the folder, so a
// stale preview cannot outlive its pack.
std::filesystem::path PreviewFile(const SettingsWindow* window,
                                  const std::string& name) {
  return window->sky_library / name / ".preview.png";
}
std::filesystem::path NoPreviewFile(const SettingsWindow* window,
                                    const std::string& name) {
  return window->sky_library / name / ".no-preview";
}

constexpr int kSkyTileSize = 112;
// Twice the tile size, for 2x displays.
constexpr int kSkyPreviewSize = 224;

bool HasPreview(const std::filesystem::path& preview) {
  std::error_code error;
  return !preview.empty() && std::filesystem::exists(preview, error);
}

GtkWidget* NewSkyTileImage(const char* icon,
                           const std::filesystem::path& preview) {
  GtkWidget* image;
  // GtkImage, unlike GtkPicture, asks only for its pixel size, so tiles stay
  // small and more fit on a line.
  if (HasPreview(preview)) {
    image = gtk_image_new_from_file(preview.c_str());
    gtk_image_set_pixel_size(GTK_IMAGE(image), kSkyTileSize);
  } else {
    GtkWidget* icon_image = gtk_image_new_from_icon_name(icon);
    gtk_image_set_pixel_size(GTK_IMAGE(icon_image), 40);
    gtk_widget_add_css_class(icon_image, "dim-label");
    image = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_set_valign(icon_image, GTK_ALIGN_CENTER);
    gtk_widget_set_vexpand(icon_image, TRUE);
    gtk_box_append(GTK_BOX(image), icon_image);
  }
  gtk_widget_set_size_request(image, kSkyTileSize, kSkyTileSize);
  gtk_widget_set_halign(image, GTK_ALIGN_CENTER);
  gtk_widget_add_css_class(image, "card");
  gtk_widget_set_overflow(image, GTK_OVERFLOW_HIDDEN);
  return image;
}

// Shows or hides the tile's check mark and bold name.
void MarkSkyTile(GtkWidget* tile, bool selected) {
  gtk_widget_set_visible(
      GTK_WIDGET(g_object_get_data(G_OBJECT(tile), "check")), selected);
  GtkWidget* text = GTK_WIDGET(g_object_get_data(G_OBJECT(tile), "text"));
  if (selected) {
    gtk_widget_add_css_class(text, "heading");
  } else {
    gtk_widget_remove_css_class(text, "heading");
  }
}

GtkWidget* NewSkyTile(const std::string& label, const char* icon,
                      const std::filesystem::path& preview, bool selected) {
  GtkWidget* overlay = gtk_overlay_new();
  gtk_overlay_set_child(GTK_OVERLAY(overlay), NewSkyTileImage(icon, preview));
  GtkWidget* check = gtk_image_new_from_icon_name("nightcap-check-symbolic");
  gtk_widget_add_css_class(check, "osd");
  gtk_widget_add_css_class(check, "circular");
  gtk_widget_set_halign(check, GTK_ALIGN_END);
  gtk_widget_set_valign(check, GTK_ALIGN_START);
  gtk_widget_set_margin_top(check, 6);
  gtk_widget_set_margin_end(check, 6);
  gtk_overlay_add_overlay(GTK_OVERLAY(overlay), check);
  GtkWidget* text = gtk_label_new(label.c_str());
  gtk_label_set_ellipsize(GTK_LABEL(text), PANGO_ELLIPSIZE_END);
  gtk_label_set_max_width_chars(GTK_LABEL(text), 1);
  gtk_widget_set_size_request(text, kSkyTileSize, -1);
  gtk_widget_add_css_class(text, "caption");
  GtkWidget* box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
  gtk_box_append(GTK_BOX(box), overlay);
  gtk_box_append(GTK_BOX(box), text);
  gtk_widget_set_tooltip_text(box, label.c_str());
  g_object_set_data(G_OBJECT(box), "overlay", overlay);
  g_object_set_data(G_OBJECT(box), "check", check);
  g_object_set_data(G_OBJECT(box), "text", text);
  g_object_set_data(G_OBJECT(box), "has-preview",
                    GINT_TO_POINTER(HasPreview(preview)));
  MarkSkyTile(box, selected);
  return box;
}

void OpenSkyMenu(Row* row, GtkWidget* tile, double x, double y) {
  SettingsWindow* window = row->window;
  const char* name = static_cast<const char*>(g_object_get_data(
      G_OBJECT(tile), "sky"));
  graphene_rect_t bounds;
  if (name == nullptr || window->sky_busy ||
      !gtk_widget_compute_bounds(tile, row->widget, &bounds)) {
    return;
  }
  window->sky_menu_target = name;
  // The sky in use cannot leave the library.
  g_simple_action_set_enabled(
      window->sky_remove,
      mocktail::ui::InstalledSky(window->asset_overlay_dir,
                                 window->sky_library) != name);
  const GdkRectangle at = {static_cast<int>(bounds.origin.x + x),
                           static_cast<int>(bounds.origin.y + y), 1, 1};
  gtk_popover_set_pointing_to(GTK_POPOVER(window->sky_menu), &at);
  gtk_popover_popup(GTK_POPOVER(window->sky_menu));
}

void OnSkyTileClicked(GtkGestureClick* gesture, int, double x, double y,
                      gpointer row) {
  OpenSkyMenu(static_cast<Row*>(row),
              gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(gesture)),
              x, y);
}

void OnSkyTilePressed(GtkGestureLongPress* gesture, double x, double y,
                      gpointer row) {
  OpenSkyMenu(static_cast<Row*>(row),
              gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(gesture)),
              x, y);
}

// Menu or Shift+F10 opens the focused sky's menu.
gboolean OnSkyGridKey(GtkEventControllerKey*, guint key, guint,
                      GdkModifierType state, gpointer user_data) {
  Row* row = static_cast<Row*>(user_data);
  const bool shift = (state & GDK_SHIFT_MASK) != 0;
  if (key != GDK_KEY_Menu && !(key == GDK_KEY_F10 && shift)) return FALSE;
  GtkWidget* child = gtk_widget_get_focus_child(row->window->sky_grid);
  if (child == nullptr || !GTK_IS_FLOW_BOX_CHILD(child)) return FALSE;
  GtkWidget* tile = gtk_flow_box_child_get_child(GTK_FLOW_BOX_CHILD(child));
  OpenSkyMenu(row, tile, gtk_widget_get_width(tile) / 2.0,
              gtk_widget_get_height(tile) / 2.0);
  return TRUE;
}

void StartSkyPreviews(Row* row);
void AppendImportTile(SettingsWindow* window);

void RefreshSkyRow(Row* row) {
  SettingsWindow* window = row->window;
  const std::optional<std::string> installed = mocktail::ui::InstalledSky(
      window->asset_overlay_dir, window->sky_library);
  const std::string chosen = installed.value_or(kOtherSky);
  std::vector<DeviceChoice> choices = {{"", "Roblox's own"}};
  if (!installed) choices.push_back({kOtherSky, "Custom"});
  for (std::string& name : mocktail::ui::ListSkyLibrary(window->sky_library)) {
    choices.push_back({name, name});
  }
  GtkFlowBox* grid = GTK_FLOW_BOX(window->sky_grid);
  // Rebuilding the grid empties it for a moment, which scrolls the page to
  // the top, so a new pick only updates the tiles in place.
  bool same = gtk_flow_box_get_child_at_index(
                  grid, static_cast<int>(choices.size())) != nullptr &&
              gtk_flow_box_get_child_at_index(
                  grid, static_cast<int>(choices.size()) + 1) == nullptr &&
              choices.size() == row->devices.size();
  for (std::size_t index = 0; same && index < choices.size(); ++index) {
    same = choices[index].value == row->devices[index].value;
  }
  row->devices = std::move(choices);
  bool previews_missing = false;
  if (same) {
    for (std::size_t index = 0; index < row->devices.size(); ++index) {
      const DeviceChoice& choice = row->devices[index];
      const bool selected = choice.value == chosen;
      GtkWidget* child = GTK_WIDGET(
          gtk_flow_box_get_child_at_index(grid, static_cast<int>(index)));
      GtkWidget* tile = gtk_flow_box_child_get_child(GTK_FLOW_BOX_CHILD(child));
      MarkSkyTile(tile, selected);
      const bool library = !choice.value.empty() && choice.value != kOtherSky;
      if (library && !g_object_get_data(G_OBJECT(tile), "has-preview")) {
        const std::filesystem::path preview =
            PreviewFile(window, choice.value);
        if (HasPreview(preview)) {
          gtk_overlay_set_child(
              GTK_OVERLAY(g_object_get_data(G_OBJECT(tile), "overlay")),
              NewSkyTileImage("nightcap-cloud-symbolic", preview));
          g_object_set_data(G_OBJECT(tile), "has-preview",
                            GINT_TO_POINTER(TRUE));
        } else if (!HasPreview(NoPreviewFile(window, choice.value))) {
          previews_missing = true;
        }
      }
      if (selected) {
        gtk_flow_box_select_child(grid, GTK_FLOW_BOX_CHILD(child));
        if (window->sky_refocus && !window->sky_busy) {
          window->sky_refocus = false;
          gtk_widget_grab_focus(child);
        }
      }
    }
  } else {
    while (GtkFlowBoxChild* child = gtk_flow_box_get_child_at_index(grid, 0)) {
      gtk_flow_box_remove(grid, GTK_WIDGET(child));
    }
  }
  for (std::size_t index = 0; !same && index < row->devices.size(); ++index) {
    const DeviceChoice& choice = row->devices[index];
    const bool selected = choice.value == chosen;
    const bool library = !choice.value.empty() && choice.value != kOtherSky;
    std::filesystem::path preview;
    if (library) {
      preview = PreviewFile(window, choice.value);
      std::error_code error;
      if (!std::filesystem::exists(preview, error) &&
          !std::filesystem::exists(NoPreviewFile(window, choice.value),
                                   error)) {
        previews_missing = true;
      }
    }
    const char* icon = choice.value.empty()     ? "nightcap-sky-symbolic"
                       : choice.value == kOtherSky ? "nightcap-image-symbolic"
                                                   : "nightcap-cloud-symbolic";
    GtkWidget* tile = NewSkyTile(choice.label, icon, preview, selected);
    if (library) {
      g_object_set_data_full(G_OBJECT(tile), "sky",
                             g_strdup(choice.value.c_str()), g_free);
      GtkGesture* click = gtk_gesture_click_new();
      gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(click),
                                    GDK_BUTTON_SECONDARY);
      g_signal_connect(click, "pressed", G_CALLBACK(OnSkyTileClicked), row);
      gtk_widget_add_controller(tile, GTK_EVENT_CONTROLLER(click));
      GtkGesture* hold = gtk_gesture_long_press_new();
      gtk_gesture_single_set_touch_only(GTK_GESTURE_SINGLE(hold), TRUE);
      g_signal_connect(hold, "pressed", G_CALLBACK(OnSkyTilePressed), row);
      gtk_widget_add_controller(tile, GTK_EVENT_CONTROLLER(hold));
    }
    gtk_flow_box_append(grid, tile);
    SetAccessibleLabel(gtk_widget_get_parent(tile), choice.label);
    if (selected) {
      GtkWidget* child = gtk_widget_get_parent(tile);
      gtk_flow_box_select_child(grid, GTK_FLOW_BOX_CHILD(child));
      if (window->sky_refocus && !window->sky_busy) {
        window->sky_refocus = false;
        gtk_widget_grab_focus(child);
      }
    }
  }

  if (!same) AppendImportTile(window);

  if (previews_missing && !window->sky_previews_running && !window->sky_busy) {
    StartSkyPreviews(row);
  }
  // An import could replace a pack whose preview is being made.
  gtk_widget_set_sensitive(window->sky_import, !window->sky_busy &&
                                                   !window->sky_previews_running);
  gtk_widget_set_tooltip_text(
      window->sky_import,
      window->sky_previews_running
          ? "Making previews. Import is back in a moment."
          : "Add sky packs from a zip or folder. Each pack has six images "
            "named like sky_bk … sky_up: PNG, JPEG, WebP, DDS or Roblox "
            ".tex files.");
}

void AppendImportTile(SettingsWindow* window) {
  GtkFlowBox* grid = GTK_FLOW_BOX(window->sky_grid);
  GtkWidget* plus = gtk_image_new_from_icon_name("nightcap-plus-symbolic");
  gtk_image_set_pixel_size(GTK_IMAGE(plus), 32);
  GtkWidget* plus_label = gtk_label_new("Import");
  GtkWidget* import_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
  gtk_widget_set_valign(import_box, GTK_ALIGN_CENTER);
  gtk_box_append(GTK_BOX(import_box), plus);
  gtk_box_append(GTK_BOX(import_box), plus_label);
  window->sky_import = gtk_menu_button_new();
  gtk_menu_button_set_child(GTK_MENU_BUTTON(window->sky_import), import_box);
  GMenu* menu = g_menu_new();
  g_menu_append(menu, "Zip File…", "sky.import-zip");
  g_menu_append(menu, "Folder…", "sky.import-folder");
  gtk_menu_button_set_menu_model(GTK_MENU_BUTTON(window->sky_import),
                                 G_MENU_MODEL(menu));
  g_object_unref(menu);
  gtk_widget_set_size_request(window->sky_import, kSkyTileSize, kSkyTileSize);
  gtk_widget_set_valign(window->sky_import, GTK_ALIGN_START);
  gtk_widget_set_halign(window->sky_import, GTK_ALIGN_CENTER);
  gtk_flow_box_append(grid, window->sky_import);
}

void SetRowText(GtkWidget* widget, std::string_view title,
                std::string_view subtitle);
std::filesystem::path PickedPath(Row* row, GFile* file, GError* error);

// The family name in a font file, or empty when it is not a font.
std::string FontFamily(const std::filesystem::path& file) {
  int count = 0;
  FcPattern* pattern = FcFreeTypeQuery(
      reinterpret_cast<const FcChar8*>(file.c_str()), 0, nullptr, &count);
  if (pattern == nullptr) return {};
  FcChar8* family = nullptr;
  std::string name;
  if (FcPatternGetString(pattern, FC_FAMILY, 0, &family) == FcResultMatch) {
    name = reinterpret_cast<const char*>(family);
  }
  FcPatternDestroy(pattern);
  return name;
}

// Lets the preview draw in `font`, which is not installed on the system.
bool LoadPreviewFont(SettingsWindow* window, const std::filesystem::path& font) {
  std::error_code error;
  const auto stamp = std::filesystem::last_write_time(font, error);
  const std::string key =
      font.string() + '\n' +
      std::to_string(stamp.time_since_epoch().count());
  for (const std::string& loaded : window->font_previews) {
    if (loaded == key) return true;
  }
  GError* failure = nullptr;
  if (!pango_font_map_add_font_file(pango_cairo_font_map_get_default(),
                                    font.c_str(), &failure)) {
    std::fprintf(stderr, "  [font] no preview for %s: %s\n", font.c_str(),
                 failure->message);
    g_error_free(failure);
    return false;
  }
  window->font_previews.push_back(key);
  return true;
}

void RefreshFontRow(Row* row) {
  SettingsWindow* window = row->window;
  window->font_shown = true;
  const std::filesystem::path font =
      mocktail::runtime::InstalledCustomFont(window->font_dir);
  const std::string family = font.empty() ? std::string() : FontFamily(font);
  SetRowText(row->widget, row->setting->title,
             font.empty()      ? "Roblox's fonts"
             : family.empty() ? font.filename().string()
                               : family);
  gtk_widget_set_visible(window->font_clear, !font.empty());
  gtk_widget_set_visible(window->font_preview,
                         !family.empty() && LoadPreviewFont(window, font));
  PangoAttrList* attributes = pango_attr_list_new();
  pango_attr_list_insert(attributes, pango_attr_family_new(family.c_str()));
  pango_attr_list_insert(attributes, pango_attr_scale_new(1.4));
  gtk_label_set_attributes(GTK_LABEL(window->font_preview), attributes);
  pango_attr_list_unref(attributes);
}

constexpr int kCursorTileSize = 32;

void RefreshCursorRow(Row* row) {
  SettingsWindow* window = row->window;
  window->cursor_shown = true;
  std::string yours;
  for (std::size_t index = 0; index < mocktail::ui::kCursorSlots.size();
       ++index) {
    const mocktail::ui::CursorSlot slot = mocktail::ui::kCursorSlots[index];
    GtkWidget* image = window->cursor_images[index];
    GdkTexture* texture = nullptr;
    const std::filesystem::path custom =
        mocktail::ui::CustomCursor(window->asset_overlay_dir, slot);
    if (!custom.empty()) {
      if (!yours.empty()) yours += ", ";
      yours += mocktail::ui::CursorSlotLabel(slot);
      texture = gdk_texture_new_from_filename(custom.c_str(), nullptr);
    }
    if (texture != nullptr) {
      gtk_image_set_from_paintable(GTK_IMAGE(image), GDK_PAINTABLE(texture));
      gtk_image_set_pixel_size(GTK_IMAGE(image), kCursorTileSize);
      g_object_unref(texture);
      gtk_widget_remove_css_class(image, "empty");
    } else {
      gtk_image_set_from_icon_name(GTK_IMAGE(image),
                                   custom.empty() ? "nightcap-plus-symbolic"
                                                  : "nightcap-image-symbolic");
      gtk_image_set_pixel_size(GTK_IMAGE(image), kCursorTileSize / 2);
      gtk_widget_add_css_class(image, "empty");
    }
  }
  SetRowText(row->widget, row->setting->title,
             yours.empty() ? "Roblox's cursors" : "Yours: " + yours);
}

void RefreshSoundRow(Row* row) {
  row->sound_shown = true;
  const std::optional<mocktail::ui::SoundSlot> slot =
      mocktail::ui::SoundSlotForKey(row->setting->key);
  const bool custom =
      slot && !mocktail::ui::CustomSound(row->window->asset_overlay_dir, *slot)
                   .empty();
  SetRowText(row->widget, row->setting->title,
             custom ? "Your sound" : "Roblox's sound");
  gtk_widget_set_visible(row->sound_play, custom);
  gtk_widget_set_visible(row->sound_clear, custom);
}

// Shows the file's value in `row`. With `keep_edit`, text typed into the row
// and not saved yet is left alone.
void RefreshRow(Row* row, bool keep_edit) {
  const Setting& setting = *row->setting;
  const std::string value = row->window->document.Value(setting.key);
  switch (setting.kind) {
    case SettingKind::kToggle:
      if (row->expander_switch) {
        adw_expander_row_set_enable_expansion(
            ADW_EXPANDER_ROW(row->widget),
            mocktail::ui::ToggleState(setting, value));
      } else {
        adw_switch_row_set_active(ADW_SWITCH_ROW(row->widget),
                                  mocktail::ui::ToggleState(setting, value));
      }
      break;
    case SettingKind::kChoice: {
      const std::size_t index = ChoiceIndex(setting, value);
      std::string unlisted = index == kNoChoice ? value : std::string();
      std::string default_label =
          row->window->document.DefaultChoiceLabel(setting);
      if (!row->choices_set || unlisted != row->unlisted ||
          default_label != row->default_label) {
        row->unlisted = std::move(unlisted);
        row->default_label = std::move(default_label);
        row->choices_set = true;
        SetChoices(row);
      }
      adw_combo_row_set_selected(
          ADW_COMBO_ROW(row->widget),
          static_cast<guint>(index == kNoChoice ? setting.choices.size()
                                                : index));
      break;
    }
    case SettingKind::kFrameRate: {
      const FrameRate rate = mocktail::ui::ParseFrameRate(value);
      adw_combo_row_set_selected(ADW_COMBO_ROW(row->widget),
                                 static_cast<guint>(rate.mode));
      if (rate.mode == FrameRateMode::kCustom) {
        gtk_spin_button_set_value(SpinOf(row->custom), rate.custom);
      }
      gtk_widget_set_visible(row->custom, rate.mode == FrameRateMode::kCustom);
      break;
    }
    case SettingKind::kNumber:
      gtk_spin_button_set_value(
          SpinOf(row->widget),
          g_ascii_strtod(
              Text(value.empty() ? setting.default_value : value).c_str(),
              nullptr));
      break;
    case SettingKind::kText:
    case SettingKind::kPassword:
    case SettingKind::kFile: {
      const bool is_set = row->window->document.IsSet(setting.key);
      const std::string text = is_set ? value : Text(setting.default_value);
      const std::string current =
          gtk_editable_get_text(GTK_EDITABLE(row->widget));
      if (!keep_edit || current == row->shown) {
        // Setting the same text again would mark the field as edited.
        if (text != current) {
          gtk_editable_set_text(GTK_EDITABLE(row->widget), text.c_str());
        }
        row->shown = text;
      }
      break;
    }
    case SettingKind::kDevice:
      RefreshDeviceRow(row, value);
      break;
    case SettingKind::kSky:
      // A 65-sky library costs ~1000 stats a scan, too many for every save.
      if (row->devices.empty()) RefreshSkyRow(row);
      break;
    case SettingKind::kFont:
      // Reading the font file costs too much for every save.
      if (!row->window->font_shown) RefreshFontRow(row);
      break;
    case SettingKind::kCursor:
      if (!row->window->cursor_shown) RefreshCursorRow(row);
      break;
    case SettingKind::kSound:
      if (!row->sound_shown) RefreshSoundRow(row);
      break;
    case SettingKind::kLinkHandler:
      adw_switch_row_set_active(ADW_SWITCH_ROW(row->widget),
                                nightcap::ui::OpensRobloxLinks());
      break;
    case SettingKind::kEditor:
    case SettingKind::kFolder:
    case SettingKind::kCache:
    case SettingKind::kNightcapRelease:
      break;
  }
}

// Shows the reset button of each row that differs from its default. Rows a
// switched-off block leaves without effect are greyed out.
void ShowChanged(SettingsWindow* window) {
  for (Row& row : window->rows) {
    gtk_widget_set_sensitive(
        row.widget, window->document.IsActive(row.setting->key) &&
                        !(row.setting->kind == SettingKind::kSky &&
                          window->sky_busy));
    if (row.reset != nullptr) {
      gtk_widget_set_visible(row.reset,
                             window->document.IsChanged(*row.setting));
    }
  }
}

// Only the window's own fills turn translucent; text, controls, popovers and
// dialogs stay solid.
void ApplyWindowOpacity(SettingsWindow* window) {
  const int percent = nightcap::ui::WindowOpacityInUse(
      window->document.Value(nightcap::ui::kWindowOpacityKey),
      std::getenv(nightcap::ui::kWindowOpacityVariable));
  if (window->opacity_style == nullptr) {
    if (percent == 100) return;
    window->opacity_style = gtk_css_provider_new();
    gtk_style_context_add_provider_for_display(
        gdk_display_get_default(), GTK_STYLE_PROVIDER(window->opacity_style),
        GTK_STYLE_PROVIDER_PRIORITY_APPLICATION + 1);
  } else if (percent == window->opacity_shown) {
    return;
  }
  window->opacity_shown = percent;
  std::string css;
  if (percent < 100) {
    char alpha[8];
    std::snprintf(alpha, sizeof(alpha), "%.2f", percent / 100.0);
    const std::string window_fill = std::string("rgba(31, 31, 35, ") + alpha + ")";
    const std::string sidebar_fill = std::string("rgba(36, 36, 41, ") + alpha + ")";
    css = ":root { --window-bg-color: " + window_fill + "; --view-bg-color: " +
          window_fill + "; --headerbar-bg-color: " + window_fill +
          "; --headerbar-backdrop-color: " + window_fill + "; --sidebar-bg-color: " +
          sidebar_fill + "; --sidebar-backdrop-color: " + sidebar_fill +
          "; --card-bg-color: rgba(42, 42, 46, " + alpha + "); }\n";
  }
  gtk_css_provider_load_from_string(window->opacity_style, css.c_str());
  std::cerr << "  [launcher] window opacity " << percent << "%\n";
}

// Shows every row as the file has it. Text typed into a row and not saved
// yet stays, except in `saved_row`, whose text was just saved.
void RefreshRows(SettingsWindow* window, const Row* saved_row = nullptr) {
  window->refreshing = true;
  for (Row& row : window->rows) {
    RefreshRow(&row, &row != saved_row);
  }
  window->refreshing = false;
  ShowChanged(window);
  ApplyWindowOpacity(window);
  if (window->launcher_refresh) window->launcher_refresh();
}

void ShowError(SettingsWindow* window, const std::string& error) {
  AdwToast* toast = adw_toast_new(error.c_str());
  adw_toast_set_use_markup(toast, FALSE);
  adw_toast_set_timeout(toast, 0);
  adw_toast_overlay_add_toast(window->toasts, toast);
}

constexpr char kSavedText[] =
    "Saved. Changes apply the next time Nightcap starts.";
constexpr char kRestartToApplyText[] =
    "Saved. Restart Nightcap to apply the changes.";
constexpr char kAppliedText[] = "Saved and applied.";
constexpr guint kNoticeSeconds = 5;

void StopNoticeTimer(SettingsWindow* window) {
  if (window->notice_timer != 0) {
    g_source_remove(window->notice_timer);
    window->notice_timer = 0;
  }
}

gboolean OnNoticeTimeout(gpointer user_data) {
  auto* window = static_cast<SettingsWindow*>(user_data);
  // Waits while the pointer is on it, so Undo can still be reached.
  if (window->notice_hovered) return G_SOURCE_CONTINUE;
  window->notice_timer = 0;
  gtk_revealer_set_reveal_child(window->notice, FALSE);
  return G_SOURCE_REMOVE;
}

// A notice that needs nothing more goes away a few seconds after the last
// save. One asking for a restart stays.
void HideNoticeLater(SettingsWindow* window) {
  StopNoticeTimer(window);
  window->notice_timer =
      g_timeout_add_seconds(kNoticeSeconds, OnNoticeTimeout, window);
}

struct RestartJob {
  std::filesystem::path instance_lock;
  std::filesystem::path restart_program;
  std::string error;
};

void RunRestart(GTask* task, gpointer, gpointer task_data, GCancellable*) {
  auto* job = static_cast<RestartJob*>(task_data);
  // Long enough for Roblox to finish closing. Past it, Nightcap may still
  // close on the SIGTERM it was sent, and nothing starts it again.
  const bool restarted = mocktail::runtime::RestartRunningInstance(
      job->instance_lock, job->restart_program, std::chrono::minutes(2),
      &job->error);
  g_task_return_boolean(task, restarted);
}

void OnRestartDone(GObject*, GAsyncResult* result, gpointer user_data) {
  auto* window = static_cast<SettingsWindow*>(user_data);
  GTask* task = G_TASK(result);
  const auto* job = static_cast<const RestartJob*>(g_task_get_task_data(task));
  window->restarting = false;
  const bool restarted = g_task_propagate_boolean(task, nullptr);
  // Closing the window while the restart ran must not end the process
  // between closing Nightcap and starting it again.
  g_application_release(g_application_get_default());
  if (window->closed) {
    return;
  }
  if (restarted && !window->saved_while_restarting) {
    window->needs_restart = false;
    gtk_label_set_text(window->notice_label, "Saved. Nightcap restarted.");
    gtk_widget_set_visible(window->restart, FALSE);
    HideNoticeLater(window);
    return;
  }
  gtk_label_set_text(window->notice_label, kRestartToApplyText);
  gtk_widget_set_sensitive(window->restart, TRUE);
  if (!restarted) {
    ShowError(window, job->error);
  }
}

void SaveStepped(SettingsWindow* window);

void StartRestart(SettingsWindow* window) {
  if (window->restarting) {
    return;
  }
  SaveStepped(window);
  window->restarting = true;
  window->saved_while_restarting = false;
  gtk_widget_set_sensitive(window->restart, FALSE);
  StopNoticeTimer(window);
  gtk_label_set_text(window->notice_label, "Restarting Nightcap…");
  g_application_hold(g_application_get_default());
  auto* job = new RestartJob{window->instance_lock, window->restart_program,
                             std::string()};
  GTask* task = g_task_new(nullptr, nullptr, OnRestartDone, window);
  g_task_set_task_data(task, job, [](gpointer data) {
    delete static_cast<RestartJob*>(data);
  });
  g_task_run_in_thread(task, RunRestart);
  g_object_unref(task);
}

void OnRestartClicked(GtkButton*, gpointer user_data) {
  StartRestart(static_cast<SettingsWindow*>(user_data));
}

void OnRestartResponse(AdwAlertDialog*, const char* response,
                       gpointer user_data) {
  if (g_strcmp0(response, "restart") == 0) {
    StartRestart(static_cast<SettingsWindow*>(user_data));
  }
}

void AskRestart(SettingsWindow* window) {
  AdwDialog* question = adw_alert_dialog_new(
      "Restart Nightcap?",
      "Nightcap is running, so the changes apply after it restarts. "
      "Restarting leaves the game you are in.");
  adw_alert_dialog_add_responses(ADW_ALERT_DIALOG(question), "later",
                                 "Later", "restart", "Restart Now", nullptr);
  adw_alert_dialog_set_response_appearance(ADW_ALERT_DIALOG(question),
                                           "restart",
                                           ADW_RESPONSE_SUGGESTED);
  adw_alert_dialog_set_default_response(ADW_ALERT_DIALOG(question), "restart");
  adw_alert_dialog_set_close_response(ADW_ALERT_DIALOG(question), "later");
  g_signal_connect(question, "response", G_CALLBACK(OnRestartResponse),
                   window);
  adw_dialog_present(question, window->widget);
}

// Shows the saved card, and while Nightcap runs, offers to restart it.
// `here` is a change this window has already applied on screen, which needs
// no card at all.
void OnChangeSaved(SettingsWindow* window, bool live, bool here = false) {
  if (here) return;
  gtk_revealer_set_reveal_child(window->notice, TRUE);
  StopNoticeTimer(window);
  if (window->restarting) {
    window->saved_while_restarting = true;
    return;
  }
  // An empty lock path finds nothing running.
  const mocktail::runtime::RunningInstance instance =
      mocktail::runtime::FindRunningInstance(window->instance_lock);
  if (live && instance.running && !window->needs_restart) {
    gtk_label_set_text(window->notice_label, kAppliedText);
    gtk_widget_set_visible(window->restart, FALSE);
    HideNoticeLater(window);
    return;
  }
  window->needs_restart = window->needs_restart || instance.running;
  const bool can_restart = instance.running && instance.pid > 0 &&
                           !window->restart_program.empty();
  gtk_label_set_text(window->notice_label,
                     instance.running ? kRestartToApplyText : kSavedText);
  gtk_widget_set_visible(window->restart, can_restart);
  gtk_widget_set_sensitive(window->restart, TRUE);
  if (!window->needs_restart) HideNoticeLater(window);
  if (can_restart && !window->asked_restart) {
    window->asked_restart = true;
    AskRestart(window);
  }
}

// Shows how saving `row` went, then shows every row as the file now has it.
// `before` is the document's count of saved changes from before the save.
void ShowSaved(Row* row, std::size_t before, bool saved,
               const std::string& error) {
  SettingsWindow* window = row->window;
  if (!saved) {
    ShowError(window, error);
  } else if (window->document.saved_changes() != before) {
    OnChangeSaved(window, row->setting->live, row->setting->applies_here);
  }
  gtk_widget_set_visible(window->undo, window->document.CanUndo());
  // On failure the rows go back to what the file holds. A text that was
  // refused stays in its field, so it can be corrected.
  RefreshRows(window, saved ? row : nullptr);
}

std::string SteppedValue(const Row& row) {
  if (row.setting->kind == SettingKind::kNumber) {
    return mocktail::ui::NumberValue(
        gtk_spin_button_get_value(SpinOf(row.widget)));
  }
  FrameRate rate;
  rate.mode = static_cast<FrameRateMode>(
      adw_combo_row_get_selected(ADW_COMBO_ROW(row.widget)));
  rate.custom =
      static_cast<int>(gtk_spin_button_get_value(SpinOf(row.custom)));
  return mocktail::ui::FrameRateValue(rate);
}

void SaveStepped(SettingsWindow* window) {
  if (window->stepped_timer != 0) {
    g_source_remove(window->stepped_timer);
    window->stepped_timer = 0;
  }
  Row* row = std::exchange(window->stepped, nullptr);
  if (row == nullptr || window->closed) {
    return;
  }
  std::string error;
  const std::size_t before = window->document.saved_changes();
  if (!window->document.Set(row->setting->key, SteppedValue(*row), &error)) {
    ShowError(window, error);
    RefreshRows(window);
    return;
  }
  if (window->document.saved_changes() != before) {
    OnChangeSaved(window, row->setting->live, row->setting->applies_here);
  }
  gtk_widget_set_visible(window->undo, window->document.CanUndo());
  ShowChanged(window);
  if (row->setting->applies_here) {
    ApplyWindowOpacity(window);
    if (window->launcher_refresh) window->launcher_refresh();
  }
}

SettingsDocument& EditDocument(SettingsWindow* window) {
  SaveStepped(window);
  return window->document;
}

void Apply(Row* row, const std::string& value) {
  SettingsWindow* window = row->window;
  if (window->refreshing) {
    return;
  }
  SettingsDocument& document = EditDocument(window);
  std::string error;
  const std::size_t before = document.saved_changes();
  const bool saved = document.Set(row->setting->key, value, &error);
  ShowSaved(row, before, saved, error);
}

void OnUndo(GtkButton*, gpointer user_data) {
  auto* window = static_cast<SettingsWindow*>(user_data);
  std::string error;
  if (!EditDocument(window).Undo(&error)) {
    ShowError(window, error);
  }
  gtk_widget_set_visible(window->undo, FALSE);
  RefreshRows(window);
}

// Holding + on a spin row steps it many times a second. The file is saved
// once, half a second after the last step.
void OnSteppedValueChanged(GObject*, GParamSpec*, gpointer user_data) {
  Row* row = static_cast<Row*>(user_data);
  SettingsWindow* window = row->window;
  if (window->refreshing) {
    return;
  }
  // Shown the moment it changes, so each step saves at once.
  if (row->setting->applies_here) {
    SaveStepped(window);
    window->stepped = row;
    SaveStepped(window);
    return;
  }
  if (window->stepped != row) {
    SaveStepped(window);
  } else {
    g_source_remove(window->stepped_timer);
  }
  window->stepped = row;
  window->stepped_timer = g_timeout_add(
      500,
      [](gpointer data) -> gboolean {
        auto* stepped_window = static_cast<SettingsWindow*>(data);
        // The source ends when this returns, so it is not removed again.
        stepped_window->stepped_timer = 0;
        SaveStepped(stepped_window);
        return G_SOURCE_REMOVE;
      },
      window);
}

// A spin button keeps typed text until Enter or focus loss; rows that change
// this window commit it as soon as it is a number in range.
void OnNumberTextChanged(GtkEditable* editable, gpointer user_data) {
  Row* row = static_cast<Row*>(user_data);
  if (row->window->refreshing) return;
  GtkSpinButton* spin = SpinOf(row->widget);
  const char* text = gtk_editable_get_text(editable);
  char* end = nullptr;
  const double typed = std::strtod(text, &end);
  double lower = 0, upper = 0;
  gtk_spin_button_get_range(spin, &lower, &upper);
  if (end == text || *end != '\0' || typed < lower || typed > upper ||
      typed == gtk_spin_button_get_value(spin)) {
    return;
  }
  gtk_spin_button_update(spin);
}

gboolean OnNumberOutput(GtkSpinButton* spin, gpointer user_data) {
  const Row* row = static_cast<const Row*>(user_data);
  if (gtk_spin_button_get_value(spin) != 0) {
    return FALSE;
  }
  gtk_editable_set_text(GTK_EDITABLE(spin),
                        Text(row->setting->zero_label).c_str());
  return TRUE;
}

gint OnNumberInput(GtkSpinButton* spin, double* value, gpointer user_data) {
  const Row* row = static_cast<const Row*>(user_data);
  if (g_ascii_strcasecmp(gtk_editable_get_text(GTK_EDITABLE(spin)),
                         Text(row->setting->zero_label).c_str()) != 0) {
    return FALSE;
  }
  *value = 0;
  return TRUE;
}

bool ApplyText(Row* row) {
  SettingsDocument& document = EditDocument(row->window);
  std::string error;
  const std::size_t before = document.saved_changes();
  const std::string_view text = gtk_editable_get_text(GTK_EDITABLE(row->widget));
  // A field with no default left empty means unset, not an empty text the
  // loader would refuse.
  const bool saved = text.empty() && row->setting->default_value.empty()
                         ? document.Set(row->setting->key, text, &error)
                         : document.SetText(row->setting->key, text, &error);
  ShowSaved(row, before, saved, error);
  return saved;
}

void OnTextApplied(AdwEntryRow*, gpointer user_data) {
  ApplyText(static_cast<Row*>(user_data));
}

bool IsTextRow(const Row& row) {
  return row.setting->kind == SettingKind::kText ||
         row.setting->kind == SettingKind::kPassword ||
         row.setting->kind == SettingKind::kFile;
}

bool TextEdited(const Row& row) {
  return IsTextRow(row) &&
         row.shown != gtk_editable_get_text(GTK_EDITABLE(row.widget));
}

void OnReset(GtkButton*, gpointer user_data) {
  Row* row = static_cast<Row*>(user_data);
  SettingsDocument& document = EditDocument(row->window);
  std::string error;
  const std::size_t before = document.saved_changes();
  const bool saved = document.Reset(*row->setting, &error);
  ShowSaved(row, before, saved, error);
}

void OnConfirmOffResponse(AdwAlertDialog*, const char* response,
                          gpointer user_data) {
  Row* row = static_cast<Row*>(user_data);
  if (g_strcmp0(response, "off") == 0) {
    Apply(row, "false");
  } else {
    // The switch already moved; put it back to what the file holds.
    RefreshRows(row->window);
  }
}

void AskBeforeTurningOff(Row* row) {
  const Setting& setting = *row->setting;
  AdwDialog* question = adw_alert_dialog_new(
      std::string(setting.confirm_off_title).c_str(),
      std::string(setting.confirm_off_body).c_str());
  adw_alert_dialog_add_responses(ADW_ALERT_DIALOG(question), "keep", "Keep On",
                                 "off", "Turn Off", nullptr);
  adw_alert_dialog_set_response_appearance(ADW_ALERT_DIALOG(question), "off",
                                           ADW_RESPONSE_DESTRUCTIVE);
  adw_alert_dialog_set_default_response(ADW_ALERT_DIALOG(question), "keep");
  adw_alert_dialog_set_close_response(ADW_ALERT_DIALOG(question), "keep");
  g_signal_connect(question, "response", G_CALLBACK(OnConfirmOffResponse), row);
  adw_dialog_present(question, row->window->widget);
}

void OnToggleChanged(GObject* object, GParamSpec*, gpointer user_data) {
  Row* row = static_cast<Row*>(user_data);
  const bool active = adw_switch_row_get_active(ADW_SWITCH_ROW(object));
  if (!active && !row->window->refreshing &&
      !row->setting->confirm_off_body.empty()) {
    AskBeforeTurningOff(row);
    return;
  }
  Apply(row, active ? "true" : "false");
}

// Shows what the desktop did, which may not be what was asked: off leaves
// Nightcap on when no other app takes Roblox links. Setting the switch here
// notifies again after `refreshing` is cleared, and that second call must not
// reset the user's links, so a switch that already matches does nothing.
void OnLinkHandlerChanged(GObject* object, GParamSpec*, gpointer user_data) {
  Row* row = static_cast<Row*>(user_data);
  const bool wanted = adw_switch_row_get_active(ADW_SWITCH_ROW(object));
  if (row->window->refreshing || wanted == nightcap::ui::OpensRobloxLinks()) {
    return;
  }
  const mocktail::Status status = nightcap::ui::SetOpensRobloxLinks(wanted);
  const bool opens = nightcap::ui::OpensRobloxLinks();
  if (!status.ok()) {
    ShowError(row->window, status.message());
  } else if (opens != wanted) {
    ShowError(row->window, wanted
                               ? "Your desktop kept another app for Roblox links."
                               : "No other app opens Roblox links.");
  }
  row->window->refreshing = true;
  adw_switch_row_set_active(ADW_SWITCH_ROW(object), opens);
  row->window->refreshing = false;
}

void OnLinksQuestionResponse(AdwAlertDialog*, const char* response,
                             gpointer user_data) {
  SettingsWindow* window = static_cast<SettingsWindow*>(user_data);
  nightcap::ui::RememberLinksAsked(window->links_marker);
  if (std::string_view(response) != "use") return;
  const mocktail::Status status = nightcap::ui::SetOpensRobloxLinks(true);
  if (!status.ok()) ShowError(window, status.message());
  RefreshRows(window);
}

void AskAboutLinks(SettingsWindow* window) {
  AdwDialog* question = adw_alert_dialog_new(
      "Open Roblox links in Nightcap?",
      "Play buttons and server links on the Roblox website will open "
      "Nightcap. You can change this later in Settings > Advanced.");
  adw_alert_dialog_add_responses(ADW_ALERT_DIALOG(question), "later",
                                 "Not Now", "use", "Use Nightcap", nullptr);
  adw_alert_dialog_set_response_appearance(ADW_ALERT_DIALOG(question), "use",
                                           ADW_RESPONSE_SUGGESTED);
  adw_alert_dialog_set_default_response(ADW_ALERT_DIALOG(question), "use");
  adw_alert_dialog_set_close_response(ADW_ALERT_DIALOG(question), "later");
  g_signal_connect(question, "response", G_CALLBACK(OnLinksQuestionResponse),
                   window);
  adw_dialog_present(question, window->widget);
}

void OnExpanderToggled(GObject* object, GParamSpec*, gpointer user_data) {
  Apply(static_cast<Row*>(user_data),
        adw_expander_row_get_enable_expansion(ADW_EXPANDER_ROW(object))
            ? "true"
            : "false");
}

void OnFilePicked(GObject* source, GAsyncResult* result, gpointer user_data) {
  Row* row = static_cast<Row*>(user_data);
  GError* error = nullptr;
  GFile* file =
      gtk_file_dialog_open_finish(GTK_FILE_DIALOG(source), result, &error);
  if (file == nullptr) {
    if (!g_error_matches(error, GTK_DIALOG_ERROR,
                         GTK_DIALOG_ERROR_DISMISSED)) {
      ShowError(row->window, error->message);
    }
    g_error_free(error);
    return;
  }
  if (char* path = g_file_get_path(file)) {
    gtk_editable_set_text(GTK_EDITABLE(row->widget), path);
    g_free(path);
    OnTextApplied(ADW_ENTRY_ROW(row->widget), row);
  }
  g_object_unref(file);
}

void OnPickFile(GtkButton*, gpointer user_data) {
  Row* row = static_cast<Row*>(user_data);
  GtkFileDialog* dialog = gtk_file_dialog_new();
  gtk_file_dialog_set_title(dialog, Text(row->setting->title).c_str());
  const std::filesystem::path current =
      gtk_editable_get_text(GTK_EDITABLE(row->widget));
  if (current.is_absolute()) {
    GFile* initial = g_file_new_for_path(current.c_str());
    gtk_file_dialog_set_initial_file(dialog, initial);
    g_object_unref(initial);
  }
  gtk_file_dialog_open(dialog, GTK_WINDOW(row->window->widget), nullptr,
                       OnFilePicked, row);
  g_object_unref(dialog);
}

void OnChoiceChanged(GObject* object, GParamSpec*, gpointer user_data) {
  Row* row = static_cast<Row*>(user_data);
  const guint selected = adw_combo_row_get_selected(ADW_COMBO_ROW(object));
  if (selected >= row->setting->choices.size()) {
    // The unlisted value is already what the file holds.
    return;
  }
  Apply(row, Text(row->setting->choices[selected].value));
}

void OnDeviceChanged(GObject* object, GParamSpec*, gpointer user_data) {
  Row* row = static_cast<Row*>(user_data);
  const guint selected = adw_combo_row_get_selected(ADW_COMBO_ROW(object));
  if (selected >= row->devices.size()) {
    return;
  }
  // Apply fills the rows again, which replaces row->devices.
  const std::string value = row->devices[selected].value;
  Apply(row, value);
}

void OnFrameRateModeChanged(GObject*, GParamSpec*, gpointer user_data) {
  Row* row = static_cast<Row*>(user_data);
  const guint selected = adw_combo_row_get_selected(ADW_COMBO_ROW(row->widget));
  if (selected > static_cast<guint>(FrameRateMode::kCustom)) {
    return;
  }
  Apply(row, SteppedValue(*row));
}

// The dialog that edits fflags.json as text.
struct FFlagsEditor {
  SettingsWindow* window = nullptr;
  AdwDialog* dialog = nullptr;
  GtkTextView* view = nullptr;
  GtkTextBuffer* buffer = nullptr;
  AdwBanner* problem = nullptr;
  GtkWidget* save = nullptr;
  // Runs after a save.
  std::function<void()> done;
};

// Closing asks first while there is unsaved text. See OnFFlagsCloseAttempt.
void OnFFlagsCancel(GtkButton*, gpointer user_data) {
  adw_dialog_close(static_cast<FFlagsEditor*>(user_data)->dialog);
}

void SaveFFlags(FFlagsEditor* editor) {
  if (!gtk_text_buffer_get_modified(editor->buffer)) {
    return;
  }
  GtkTextIter start;
  GtkTextIter end;
  gtk_text_buffer_get_bounds(editor->buffer, &start, &end);
  char* characters =
      gtk_text_buffer_get_text(editor->buffer, &start, &end, FALSE);
  const std::string text = characters;
  g_free(characters);
  std::string error;
  if (editor->window->fflags.Save(text, &error)) {
    // Undo cannot take back a save of fflags.json.
    editor->window->document.ForgetUndo();
    gtk_widget_set_visible(editor->window->undo, FALSE);
    SettingsWindow* window = editor->window;
    std::function<void()> done = std::move(editor->done);
    // The dialog owns `editor` and may free it on close.
    adw_dialog_force_close(editor->dialog);
    OnChangeSaved(window, false);
    if (done) {
      done();
    }
    return;
  }
  // The dialog stays open with the text, so nothing typed is lost.
  adw_banner_set_title(editor->problem, error.c_str());
  adw_banner_set_revealed(editor->problem, TRUE);
  if (const auto fault = mocktail::ui::JsonSyntaxFault(text)) {
    GtkTextIter where;
    gtk_text_buffer_get_iter_at_line_offset(
        editor->buffer, &where, static_cast<int>(fault->line - 1),
        static_cast<int>(fault->column - 1));
    gtk_text_buffer_place_cursor(editor->buffer, &where);
    gtk_text_view_scroll_to_mark(editor->view,
                                 gtk_text_buffer_get_insert(editor->buffer),
                                 0.1, FALSE, 0, 0);
  }
  gtk_widget_grab_focus(GTK_WIDGET(editor->view));
}

void OnFFlagsSave(GtkButton*, gpointer user_data) {
  SaveFFlags(static_cast<FFlagsEditor*>(user_data));
}

gboolean OnFFlagsSaveShortcut(GtkWidget*, GVariant*, gpointer user_data) {
  SaveFFlags(static_cast<FFlagsEditor*>(user_data));
  return TRUE;
}

// Save has work to do, and closing needs a question, only while the text
// differs from what was opened.
void OnFFlagsModifiedChanged(GtkTextBuffer* buffer, gpointer user_data) {
  auto* editor = static_cast<FFlagsEditor*>(user_data);
  const gboolean modified = gtk_text_buffer_get_modified(buffer);
  gtk_widget_set_sensitive(editor->save, modified);
  adw_dialog_set_can_close(editor->dialog, !modified);
}

// A problem shown for the text as it was says nothing about the text now.
void OnFFlagsChanged(GtkTextBuffer*, gpointer user_data) {
  adw_banner_set_revealed(static_cast<FFlagsEditor*>(user_data)->problem,
                          FALSE);
}

void OnFFlagsDiscardResponse(AdwAlertDialog*, const char* response,
                             gpointer user_data) {
  if (g_strcmp0(response, "discard") == 0) {
    adw_dialog_force_close(static_cast<FFlagsEditor*>(user_data)->dialog);
  }
}

// Runs when the dialog is asked to close with unsaved text in it.
void OnFFlagsCloseAttempt(AdwDialog* dialog, gpointer user_data) {
  AdwDialog* question = adw_alert_dialog_new(
      "Discard changes?", "Your changes to fflags.json are not saved.");
  adw_alert_dialog_add_responses(ADW_ALERT_DIALOG(question), "keep",
                                 "Keep Editing", "discard", "Discard",
                                 nullptr);
  adw_alert_dialog_set_response_appearance(ADW_ALERT_DIALOG(question),
                                           "discard",
                                           ADW_RESPONSE_DESTRUCTIVE);
  adw_alert_dialog_set_default_response(ADW_ALERT_DIALOG(question), "keep");
  adw_alert_dialog_set_close_response(ADW_ALERT_DIALOG(question), "keep");
  g_signal_connect(question, "response", G_CALLBACK(OnFFlagsDiscardResponse),
                   user_data);
  adw_dialog_present(question, GTK_WIDGET(dialog));
}

// `text` may differ from the file, such as flags not saved yet in the FFlag
// editor; Save is then ready at once.
void OpenFFlagsTextEditor(SettingsWindow* window, GtkWidget* parent,
                          const std::string& text,
                          std::function<void()> done) {
  auto* editor = new FFlagsEditor;
  editor->window = window;
  editor->done = std::move(done);
  editor->dialog = adw_dialog_new();
  adw_dialog_set_title(editor->dialog, "FFlag overrides");
  adw_dialog_set_content_width(editor->dialog, 640);
  adw_dialog_set_content_height(editor->dialog, 520);
  g_object_set_data_full(
      G_OBJECT(editor->dialog), "editor", editor,
      [](gpointer data) { delete static_cast<FFlagsEditor*>(data); });

  GtkWidget* cancel = gtk_button_new_with_label("Cancel");
  GtkWidget* save = gtk_button_new_with_label("Save");
  editor->save = save;
  gtk_widget_add_css_class(save, "suggested-action");
  gtk_widget_set_tooltip_text(save, "Save (Ctrl+S)");
  gtk_widget_set_sensitive(save, FALSE);
  g_signal_connect(cancel, "clicked", G_CALLBACK(OnFFlagsCancel), editor);
  g_signal_connect(save, "clicked", G_CALLBACK(OnFFlagsSave), editor);
  g_signal_connect(editor->dialog, "close-attempt",
                   G_CALLBACK(OnFFlagsCloseAttempt), editor);
  GtkEventController* shortcuts = gtk_shortcut_controller_new();
  gtk_shortcut_controller_add_shortcut(
      GTK_SHORTCUT_CONTROLLER(shortcuts),
      gtk_shortcut_new(
          gtk_keyval_trigger_new(GDK_KEY_s, GDK_CONTROL_MASK),
          gtk_callback_action_new(OnFFlagsSaveShortcut, editor, nullptr)));
  gtk_widget_add_controller(GTK_WIDGET(editor->dialog), shortcuts);
  GtkWidget* header = adw_header_bar_new();
  adw_header_bar_set_show_start_title_buttons(ADW_HEADER_BAR(header), FALSE);
  adw_header_bar_set_show_end_title_buttons(ADW_HEADER_BAR(header), FALSE);
  adw_header_bar_pack_start(ADW_HEADER_BAR(header), cancel);
  adw_header_bar_pack_end(ADW_HEADER_BAR(header), save);

  GtkWidget* problem = adw_banner_new("");
  editor->problem = ADW_BANNER(problem);
  adw_banner_set_use_markup(editor->problem, FALSE);

  GtkWidget* view = gtk_text_view_new();
  gtk_text_view_set_monospace(GTK_TEXT_VIEW(view), TRUE);
  gtk_text_view_set_top_margin(GTK_TEXT_VIEW(view), 12);
  gtk_text_view_set_bottom_margin(GTK_TEXT_VIEW(view), 12);
  gtk_text_view_set_left_margin(GTK_TEXT_VIEW(view), 12);
  gtk_text_view_set_right_margin(GTK_TEXT_VIEW(view), 12);
  gtk_accessible_update_property(GTK_ACCESSIBLE(view),
                                 GTK_ACCESSIBLE_PROPERTY_LABEL, "fflags.json",
                                 -1);
  editor->view = GTK_TEXT_VIEW(view);
  editor->buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(view));
  // Undo must not go back past the file's own text.
  gtk_text_buffer_begin_irreversible_action(editor->buffer);
  gtk_text_buffer_set_text(editor->buffer, text.c_str(), -1);
  gtk_text_buffer_end_irreversible_action(editor->buffer);
  gtk_text_buffer_set_modified(editor->buffer, text != window->fflags.Text());
  GtkTextIter top;
  gtk_text_buffer_get_start_iter(editor->buffer, &top);
  gtk_text_buffer_place_cursor(editor->buffer, &top);
  g_signal_connect(editor->buffer, "modified-changed",
                   G_CALLBACK(OnFFlagsModifiedChanged), editor);
  g_signal_connect(editor->buffer, "changed", G_CALLBACK(OnFFlagsChanged),
                   editor);
  OnFFlagsModifiedChanged(editor->buffer, editor);
  GtkWidget* scrolled = gtk_scrolled_window_new();
  gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scrolled), view);

  GtkWidget* toolbar = adw_toolbar_view_new();
  adw_toolbar_view_add_top_bar(ADW_TOOLBAR_VIEW(toolbar), header);
  adw_toolbar_view_add_top_bar(ADW_TOOLBAR_VIEW(toolbar), problem);
  adw_toolbar_view_set_content(ADW_TOOLBAR_VIEW(toolbar), scrolled);
  adw_dialog_set_child(editor->dialog, toolbar);
  adw_dialog_present(editor->dialog, parent);
  gtk_widget_grab_focus(view);
}

void OnFFlagsActivated(AdwActionRow*, gpointer user_data) {
  auto* window = static_cast<SettingsWindow*>(user_data);
  std::string error;
  if (!window->fflags.Load(&error)) {
    ShowError(window, error);
    return;
  }
  mocktail::ui::FFlagEditorHost host;
  host.parent = window->widget;
  host.fflags = &window->fflags;
  host.presets_file =
      window->fflags.file().parent_path() / "fflags-presets.json";
  host.show_error = [window](const std::string& message) {
    ShowError(window, message);
  };
  host.saved = [window] {
    // Undo cannot take back a save of fflags.json.
    window->document.ForgetUndo();
    gtk_widget_set_visible(window->undo, FALSE);
    OnChangeSaved(window, false);
  };
  host.edit_as_text = [window](const std::string& text, GtkWidget* parent,
                               std::function<void()> done) {
    OpenFFlagsTextEditor(window, parent, text, std::move(done));
  };
  mocktail::ui::PresentFFlagEditor(host);
}

void OnFolderOpened(GObject* source, GAsyncResult* result,
                    gpointer user_data) {
  GError* error = nullptr;
  if (gtk_file_launcher_open_containing_folder_finish(
          GTK_FILE_LAUNCHER(source), result, &error)) {
    return;
  }
  if (!g_error_matches(error, GTK_DIALOG_ERROR, GTK_DIALOG_ERROR_DISMISSED)) {
    ShowError(static_cast<SettingsWindow*>(user_data), error->message);
  }
  g_error_free(error);
}

void OnFolderLaunched(GObject* source, GAsyncResult* result,
                      gpointer user_data) {
  GError* error = nullptr;
  if (gtk_file_launcher_launch_finish(GTK_FILE_LAUNCHER(source), result,
                                      &error)) {
    return;
  }
  if (!g_error_matches(error, GTK_DIALOG_ERROR, GTK_DIALOG_ERROR_DISMISSED)) {
    ShowError(static_cast<SettingsWindow*>(user_data), error->message);
  }
  g_error_free(error);
}

// Shows config.yaml in the file manager, or opens the asset or sky library
// folder, creating it first.
void OnFolderActivated(AdwActionRow*, gpointer user_data) {
  const Row* row = static_cast<const Row*>(user_data);
  SettingsWindow* window = row->window;
  if (row->setting->key == "config_folder") {
    GFile* file = g_file_new_for_path(window->document.config_file().c_str());
    GtkFileLauncher* launcher = gtk_file_launcher_new(file);
    gtk_file_launcher_open_containing_folder(
        launcher, GTK_WINDOW(window->widget), nullptr, OnFolderOpened, window);
    g_object_unref(launcher);
    g_object_unref(file);
    return;
  }
  const std::filesystem::path& folder =
      row->setting->key == "sky_library" ? window->sky_library
                                          : window->asset_overlay_dir;
  std::error_code error;
  std::filesystem::create_directories(folder, error);
  if (error) {
    ShowError(window, "Cannot create " + folder.string() + ": " +
                          error.message());
    return;
  }
  GFile* file = g_file_new_for_path(folder.c_str());
  GtkFileLauncher* launcher = gtk_file_launcher_new(file);
  gtk_file_launcher_launch(launcher, GTK_WINDOW(window->widget), nullptr,
                           OnFolderLaunched, window);
  g_object_unref(launcher);
  g_object_unref(file);
}

// Undo cannot take back a change to the sky files.
void OnSkyChanged(Row* row) {
  SettingsWindow* window = row->window;
  window->document.ForgetUndo();
  OnChangeSaved(window, false);
  gtk_widget_set_visible(window->undo, FALSE);
  RefreshSkyRow(row);
}

void OnFontChanged(Row* row) {
  SettingsWindow* window = row->window;
  window->document.ForgetUndo();
  OnChangeSaved(window, false);
  gtk_widget_set_visible(window->undo, FALSE);
  RefreshFontRow(row);
}

void OnFontPicked(GObject* source, GAsyncResult* result, gpointer user_data) {
  Row* row = static_cast<Row*>(user_data);
  SettingsWindow* window = row->window;
  GError* error = nullptr;
  GFile* file =
      gtk_file_dialog_open_finish(GTK_FILE_DIALOG(source), result, &error);
  const std::filesystem::path font = PickedPath(row, file, error);
  if (font.empty()) return;
  if (FontFamily(font).empty()) {
    ShowError(window,
              font.filename().string() + " is not a font Nightcap can read.");
    return;
  }
  std::string failure;
  if (!mocktail::runtime::InstallCustomFont(font, window->font_dir,
                                            &failure)) {
    ShowError(window, failure);
    return;
  }
  OnFontChanged(row);
}

void OnChooseFont(GtkButton*, gpointer user_data) {
  Row* row = static_cast<Row*>(user_data);
  GtkFileDialog* dialog = gtk_file_dialog_new();
  gtk_file_dialog_set_title(dialog, "Choose a Font");
  GtkFileFilter* filter = gtk_file_filter_new();
  gtk_file_filter_set_name(filter, "Fonts (.ttf, .otf)");
  gtk_file_filter_add_suffix(filter, "ttf");
  gtk_file_filter_add_suffix(filter, "otf");
  GListStore* filters = g_list_store_new(GTK_TYPE_FILE_FILTER);
  g_list_store_append(filters, filter);
  gtk_file_dialog_set_filters(dialog, G_LIST_MODEL(filters));
  gtk_file_dialog_set_default_filter(dialog, filter);
  g_object_unref(filters);
  g_object_unref(filter);
  gtk_file_dialog_open(dialog, GTK_WINDOW(row->window->widget), nullptr,
                       OnFontPicked, row);
  g_object_unref(dialog);
}

void OnClearFont(GtkButton*, gpointer user_data) {
  Row* row = static_cast<Row*>(user_data);
  std::string failure;
  if (!mocktail::runtime::RemoveCustomFont(row->window->font_dir, &failure)) {
    ShowError(row->window, failure);
    return;
  }
  OnFontChanged(row);
}

void OnCursorChanged(Row* row) {
  SettingsWindow* window = row->window;
  window->document.ForgetUndo();
  OnChangeSaved(window, false);
  gtk_widget_set_visible(window->undo, FALSE);
  RefreshCursorRow(row);
}

mocktail::ui::CursorSlot CursorSlotOf(gpointer object) {
  return static_cast<mocktail::ui::CursorSlot>(
      GPOINTER_TO_INT(g_object_get_data(G_OBJECT(object), "slot")));
}

void OnCursorPicked(GObject* source, GAsyncResult* result,
                    gpointer user_data) {
  Row* row = static_cast<Row*>(user_data);
  SettingsWindow* window = row->window;
  GError* error = nullptr;
  GFile* file =
      gtk_file_dialog_open_finish(GTK_FILE_DIALOG(source), result, &error);
  const std::filesystem::path picked = PickedPath(row, file, error);
  if (picked.empty()) return;
  std::string failure;
  if (!mocktail::ui::InstallCursor(picked, window->asset_overlay_dir,
                                   CursorSlotOf(source), &failure)) {
    ShowError(window, failure);
    return;
  }
  OnCursorChanged(row);
}

void OnChooseCursor(GtkButton* button, gpointer user_data) {
  Row* row = static_cast<Row*>(user_data);
  const mocktail::ui::CursorSlot slot = CursorSlotOf(button);
  GtkFileDialog* dialog = gtk_file_dialog_new();
  g_object_set_data(G_OBJECT(dialog), "slot",
                    GINT_TO_POINTER(static_cast<int>(slot)));
  const std::string title =
      "Choose the " + Text(mocktail::ui::CursorSlotLabel(slot)) + " Cursor";
  gtk_file_dialog_set_title(dialog, title.c_str());
  GtkFileFilter* filter = gtk_file_filter_new();
  gtk_file_filter_set_name(filter, "PNG images");
  gtk_file_filter_add_suffix(filter, "png");
  GListStore* filters = g_list_store_new(GTK_TYPE_FILE_FILTER);
  g_list_store_append(filters, filter);
  gtk_file_dialog_set_filters(dialog, G_LIST_MODEL(filters));
  gtk_file_dialog_set_default_filter(dialog, filter);
  g_object_unref(filters);
  g_object_unref(filter);
  gtk_file_dialog_open(dialog, GTK_WINDOW(row->window->widget), nullptr,
                       OnCursorPicked, row);
  g_object_unref(dialog);
}

bool OpenCursorMenu(Row* row, GtkWidget* tile, double x, double y) {
  SettingsWindow* window = row->window;
  const mocktail::ui::CursorSlot slot = CursorSlotOf(tile);
  graphene_rect_t bounds;
  if (!mocktail::ui::HasCustomCursor(window->asset_overlay_dir, slot) ||
      !gtk_widget_compute_bounds(tile, row->widget, &bounds)) {
    return false;
  }
  window->cursor_slot = slot;
  const GdkRectangle at = {static_cast<int>(bounds.origin.x + x),
                           static_cast<int>(bounds.origin.y + y), 1, 1};
  gtk_popover_set_pointing_to(GTK_POPOVER(window->cursor_menu), &at);
  gtk_popover_popup(GTK_POPOVER(window->cursor_menu));
  return true;
}

void OnCursorTileMenu(GtkGestureClick* gesture, int, double x, double y,
                      gpointer user_data) {
  GtkWidget* tile =
      gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(gesture));
  if (OpenCursorMenu(static_cast<Row*>(user_data), tile, x, y)) {
    gtk_gesture_set_state(GTK_GESTURE(gesture), GTK_EVENT_SEQUENCE_CLAIMED);
  }
}

gboolean OnCursorTileKey(GtkEventControllerKey* keys, guint key, guint,
                         GdkModifierType state, gpointer user_data) {
  const bool shift = (state & GDK_SHIFT_MASK) != 0;
  if (key != GDK_KEY_Menu && !(key == GDK_KEY_F10 && shift)) return FALSE;
  GtkWidget* tile = gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(keys));
  return OpenCursorMenu(static_cast<Row*>(user_data), tile,
                        gtk_widget_get_width(tile) / 2.0,
                        gtk_widget_get_height(tile) / 2.0);
}

void OnClearCursor(GSimpleAction*, GVariant*, gpointer user_data) {
  Row* row = static_cast<Row*>(user_data);
  SettingsWindow* window = row->window;
  std::string failure;
  if (!mocktail::ui::RemoveCursor(window->asset_overlay_dir,
                                  window->cursor_slot, &failure)) {
    ShowError(window, failure);
    return;
  }
  OnCursorChanged(row);
}

void OnSoundError(GtkMediaStream* stream, GParamSpec*, gpointer user_data) {
  const GError* error = gtk_media_stream_get_error(stream);
  if (error == nullptr) return;
  ShowError(static_cast<SettingsWindow*>(user_data),
            std::string("Cannot play the sound: ") + error->message);
}

void StopSound(SettingsWindow* window) {
  if (window->sound_player == nullptr) return;
  gtk_media_stream_pause(window->sound_player);
  g_clear_object(&window->sound_player);
}

void OnSoundChanged(Row* row) {
  SettingsWindow* window = row->window;
  StopSound(window);
  window->document.ForgetUndo();
  OnChangeSaved(window, false);
  gtk_widget_set_visible(window->undo, FALSE);
  RefreshSoundRow(row);
}

void OnSoundPicked(GObject* source, GAsyncResult* result,
                   gpointer user_data) {
  Row* row = static_cast<Row*>(user_data);
  SettingsWindow* window = row->window;
  GError* error = nullptr;
  GFile* file =
      gtk_file_dialog_open_finish(GTK_FILE_DIALOG(source), result, &error);
  const std::filesystem::path picked = PickedPath(row, file, error);
  const std::optional<mocktail::ui::SoundSlot> slot =
      mocktail::ui::SoundSlotForKey(row->setting->key);
  if (picked.empty() || !slot) return;
  std::string failure;
  if (!mocktail::ui::InstallSound(picked, window->asset_overlay_dir, *slot,
                                  &failure)) {
    ShowError(window, failure);
    return;
  }
  OnSoundChanged(row);
}

void OnChooseSound(GtkButton*, gpointer user_data) {
  Row* row = static_cast<Row*>(user_data);
  GtkFileDialog* dialog = gtk_file_dialog_new();
  const std::string title =
      "Choose the " + Text(row->setting->title) + " Sound";
  gtk_file_dialog_set_title(dialog, title.c_str());
  GtkFileFilter* filter = gtk_file_filter_new();
  gtk_file_filter_set_name(filter, "Sounds (.ogg, .mp3, .wav)");
  for (const char* suffix : {"ogg", "oga", "mp3", "wav"}) {
    gtk_file_filter_add_suffix(filter, suffix);
  }
  GListStore* filters = g_list_store_new(GTK_TYPE_FILE_FILTER);
  g_list_store_append(filters, filter);
  gtk_file_dialog_set_filters(dialog, G_LIST_MODEL(filters));
  gtk_file_dialog_set_default_filter(dialog, filter);
  g_object_unref(filters);
  g_object_unref(filter);
  gtk_file_dialog_open(dialog, GTK_WINDOW(row->window->widget), nullptr,
                       OnSoundPicked, row);
  g_object_unref(dialog);
}

void OnClearSound(GtkButton*, gpointer user_data) {
  Row* row = static_cast<Row*>(user_data);
  const std::optional<mocktail::ui::SoundSlot> slot =
      mocktail::ui::SoundSlotForKey(row->setting->key);
  if (!slot) return;
  std::string failure;
  if (!mocktail::ui::RemoveSound(row->window->asset_overlay_dir, *slot,
                                 &failure)) {
    ShowError(row->window, failure);
    return;
  }
  OnSoundChanged(row);
}

void OnPlaySound(GtkButton*, gpointer user_data) {
  Row* row = static_cast<Row*>(user_data);
  SettingsWindow* window = row->window;
  const std::optional<mocktail::ui::SoundSlot> slot =
      mocktail::ui::SoundSlotForKey(row->setting->key);
  StopSound(window);
  if (!slot) return;
  const std::filesystem::path sound =
      mocktail::ui::CustomSound(window->asset_overlay_dir, *slot);
  if (sound.empty()) return;
  window->sound_player = gtk_media_file_new_for_filename(sound.c_str());
  g_signal_connect(window->sound_player, "notify::error",
                   G_CALLBACK(OnSoundError), window);
  OnSoundError(window->sound_player, nullptr, window);
  gtk_media_stream_play(window->sound_player);
}

void SetSkyBusy(Row* row, bool busy) {
  SettingsWindow* window = row->window;
  window->sky_busy = busy;
  gtk_widget_set_sensitive(window->sky_import, !busy);
  gtk_widget_set_sensitive(row->widget,
                           !busy && window->document.IsActive("sky"));
}

// Copying faces can take seconds on a slow disk, so imports and switches run
// on a worker thread.
struct SkyJob {
  Row* row = nullptr;
  std::filesystem::path library;
  std::filesystem::path overlay;
  // An import when set, else a switch to `sky` (empty for Roblox's own).
  std::filesystem::path import_from;
  std::string sky;
  std::shared_ptr<std::atomic<bool>> stop;
  mocktail::ui::SkyImport imported;
  bool switched = false;
  std::string kept;
  std::string error;
};

void RunSkyJob(GTask* task, gpointer, gpointer task_data, GCancellable*) {
  auto* job = static_cast<SkyJob*>(task_data);
  if (!job->import_from.empty()) {
    job->imported = mocktail::ui::ImportSkies(job->import_from, job->library,
                                              {}, job->stop.get());
    // One pack is what the user means to use.
    if (job->imported.added.size() != 1 || job->imported.cancelled) {
      g_task_return_boolean(task, TRUE);
      return;
    }
    job->sky = job->imported.added.front();
  }
  job->switched =
      job->sky.empty()
          ? mocktail::ui::UseRobloxSky(job->library, job->overlay, &job->error,
                                       &job->kept)
          : mocktail::ui::UseLibrarySky(job->sky, job->library, job->overlay,
                                        &job->error, &job->kept);
  g_task_return_boolean(task, TRUE);
}

void Toast(SettingsWindow* window, const std::string& message) {
  AdwToast* toast = adw_toast_new(message.c_str());
  adw_toast_set_use_markup(toast, FALSE);
  adw_toast_overlay_add_toast(window->toasts, toast);
}

void OnSkyJobDone(GObject*, GAsyncResult* result, gpointer) {
  const auto* job =
      static_cast<const SkyJob*>(g_task_get_task_data(G_TASK(result)));
  g_application_release(g_application_get_default());
  Row* row = job->row;
  SettingsWindow* window = row->window;
  if (window->closed) return;
  SetSkyBusy(row, false);
  if (window->sky_progress != nullptr) {
    adw_toast_dismiss(window->sky_progress);
    g_object_unref(window->sky_progress);
    window->sky_progress = nullptr;
  }
  window->sky_stop.reset();
  std::string message;
  if (!job->import_from.empty() && job->imported.cancelled) {
    const std::size_t added = job->imported.added.size();
    message = added == 0 ? "Import cancelled."
                         : "Import cancelled after " + std::to_string(added) +
                               (added == 1 ? " sky." : " skies.");
  } else if (!job->import_from.empty()) {
    const mocktail::ui::SkyImport& imported = job->imported;
    for (const std::string& skipped : imported.skipped) {
      std::fprintf(stderr, "  [sky] not imported: %s\n", skipped.c_str());
    }
    std::string skipped;
    for (std::size_t index = 0; index < imported.skipped.size() && index < 2;
         ++index) {
      skipped += " " + imported.skipped[index] + ".";
    }
    if (imported.skipped.size() > 2) {
      skipped += " " + std::to_string(imported.skipped.size() - 2) + " more.";
    }
    if (!imported.error.empty()) {
      ShowError(window, imported.error + skipped);
      RefreshSkyRow(row);
      return;
    }
    message = imported.added.size() == 1
                  ? "Added " + imported.added.front() + "."
                  : "Added " + std::to_string(imported.added.size()) +
                        " skies.";
    if (!imported.skipped.empty()) message += " Not added:" + skipped;
  }
  if (!job->kept.empty()) {
    message += (message.empty() ? "" : " ") +
               std::string("The sky you had is kept as ") + job->kept + ".";
  }
  if (!message.empty()) Toast(window, message);
  if (!job->error.empty()) ShowError(window, job->error);
  if (job->switched) {
    OnSkyChanged(row);
  } else {
    RefreshSkyRow(row);
  }
}

void StartSkyJob(Row* row, std::filesystem::path import_from,
                 std::string sky) {
  SettingsWindow* window = row->window;
  window->sky_refocus =
      gtk_widget_get_focus_child(window->sky_grid) != nullptr;
  SetSkyBusy(row, true);
  g_application_hold(g_application_get_default());
  auto* job = new SkyJob;
  job->row = row;
  job->library = window->sky_library;
  job->overlay = window->asset_overlay_dir;
  job->import_from = std::move(import_from);
  job->sky = std::move(sky);
  if (!job->import_from.empty()) {
    job->stop = std::make_shared<std::atomic<bool>>(false);
    window->sky_stop = job->stop;
    const std::string text =
        "Importing " + job->import_from.filename().string() + "…";
    window->sky_progress = adw_toast_new(text.c_str());
    adw_toast_set_use_markup(window->sky_progress, FALSE);
    adw_toast_set_timeout(window->sky_progress, 0);
    adw_toast_set_button_label(window->sky_progress, "Cancel");
    g_signal_connect(window->sky_progress, "button-clicked",
                     G_CALLBACK(+[](AdwToast*, gpointer data) {
                       auto* window = static_cast<SettingsWindow*>(data);
                       if (window->sky_stop) window->sky_stop->store(true);
                     }),
                     window);
    g_object_ref(window->sky_progress);
    adw_toast_overlay_add_toast(window->toasts, window->sky_progress);
  }
  GTask* task = g_task_new(nullptr, nullptr, OnSkyJobDone, nullptr);
  g_task_set_task_data(task, job, [](gpointer data) {
    delete static_cast<SkyJob*>(data);
  });
  g_task_run_in_thread(task, RunSkyJob);
  g_object_unref(task);
}

struct SkyPreviewJob {
  Row* row = nullptr;
  // Each pack's front face and where its preview goes.
  std::vector<std::pair<std::filesystem::path, std::filesystem::path>> todo;
  int made = 0;
  gint64 started = 0;
};

void RunSkyPreviews(GTask* task, gpointer, gpointer task_data,
                    GCancellable*) {
  auto* job = static_cast<SkyPreviewJob*>(task_data);
  for (const auto& [face, preview] : job->todo) {
    GError* error = nullptr;
    GdkPixbuf* pixbuf = gdk_pixbuf_new_from_file_at_scale(
        face.c_str(), kSkyPreviewSize, kSkyPreviewSize, TRUE, &error);
    std::filesystem::path partial = preview;
    partial += ".part";
    std::error_code ignored;
    if (pixbuf != nullptr &&
        gdk_pixbuf_save(pixbuf, partial.c_str(), "png", &error, nullptr)) {
      std::filesystem::rename(partial, preview, ignored);
      ++job->made;
    } else {
      // KTX and DDS faces, which GdkPixbuf cannot read, keep the plain tile.
      std::filesystem::remove(partial, ignored);
      std::ofstream(preview.parent_path() / ".no-preview");
    }
    if (pixbuf != nullptr) g_object_unref(pixbuf);
    if (error != nullptr) g_error_free(error);
  }
  g_task_return_boolean(task, TRUE);
}

void OnSkyPreviewsMade(GObject*, GAsyncResult* result, gpointer) {
  const auto* job = static_cast<const SkyPreviewJob*>(
      g_task_get_task_data(G_TASK(result)));
  g_application_release(g_application_get_default());
  std::fprintf(stderr, "  [sky] made %d of %zu previews in %lld ms\n",
               job->made, job->todo.size(),
               static_cast<long long>((g_get_monotonic_time() - job->started) /
                                      1000));
  SettingsWindow* window = job->row->window;
  window->sky_previews_running = false;
  if (window->closed || window->sky_busy) return;
  RefreshSkyRow(job->row);
}

// One worker makes every missing preview, so a 2-core machine keeps a core
// free for the window.
void StartSkyPreviews(Row* row) {
  SettingsWindow* window = row->window;
  auto* job = new SkyPreviewJob;
  job->row = row;
  job->started = g_get_monotonic_time();
  for (const DeviceChoice& choice : row->devices) {
    if (choice.value.empty() || choice.value == kOtherSky) continue;
    std::error_code error;
    if (std::filesystem::exists(PreviewFile(window, choice.value), error) ||
        std::filesystem::exists(NoPreviewFile(window, choice.value), error)) {
      continue;
    }
    std::filesystem::path face =
        mocktail::ui::SkyPreviewFace(window->sky_library, choice.value);
    if (!face.empty()) {
      job->todo.emplace_back(std::move(face),
                             PreviewFile(window, choice.value));
    }
  }
  if (job->todo.empty()) {
    delete job;
    return;
  }
  window->sky_previews_running = true;
  g_application_hold(g_application_get_default());
  GTask* task = g_task_new(nullptr, nullptr, OnSkyPreviewsMade, nullptr);
  g_task_set_task_data(task, job, [](gpointer data) {
    delete static_cast<SkyPreviewJob*>(data);
  });
  g_task_run_in_thread(task, RunSkyPreviews);
  g_object_unref(task);
}

void OnRemoveSky(GSimpleAction*, GVariant*, gpointer user_data) {
  Row* row = static_cast<Row*>(user_data);
  SettingsWindow* window = row->window;
  if (window->sky_busy || window->sky_menu_target.empty()) return;
  std::string error;
  if (!mocktail::ui::RemoveLibrarySky(window->sky_menu_target,
                                      window->sky_library,
                                      window->asset_overlay_dir, &error)) {
    ShowError(window, error);
    return;
  }
  Toast(window, "Removed " + window->sky_menu_target + ".");
  RefreshSkyRow(row);
}

void OnSkyTileActivated(GtkFlowBox*, GtkFlowBoxChild* child,
                        gpointer user_data) {
  Row* row = static_cast<Row*>(user_data);
  SettingsWindow* window = row->window;
  if (window->sky_busy) return;
  const int index = gtk_flow_box_child_get_index(child);
  if (index >= 0 && static_cast<std::size_t>(index) == row->devices.size()) {
    // The Import tile, reached with the keyboard.
    if (gtk_widget_get_sensitive(window->sky_import)) {
      gtk_menu_button_popup(GTK_MENU_BUTTON(window->sky_import));
    }
    return;
  }
  if (index < 0 || static_cast<std::size_t>(index) >= row->devices.size()) {
    return;
  }
  const std::size_t selected = static_cast<std::size_t>(index);
  if (row->devices[selected].value == kOtherSky) return;
  const std::string value = row->devices[selected].value;
  if (mocktail::ui::InstalledSky(window->asset_overlay_dir,
                                 window->sky_library) == value &&
      !mocktail::ui::IndoorSkyMissing(window->asset_overlay_dir)) {
    return;
  }
  StartSkyJob(row, {}, value);
}

// The picked path, or empty when the dialog was closed or failed.
std::filesystem::path PickedPath(Row* row, GFile* file, GError* error) {
  SettingsWindow* window = row->window;
  if (file == nullptr) {
    if (!window->closed && !g_error_matches(error, GTK_DIALOG_ERROR,
                                            GTK_DIALOG_ERROR_DISMISSED)) {
      ShowError(window, error->message);
    }
    g_error_free(error);
    return {};
  }
  char* path = g_file_get_path(file);
  g_object_unref(file);
  std::filesystem::path picked = path != nullptr ? path : "";
  g_free(path);
  return window->closed ? std::filesystem::path() : picked;
}

void OnSkyZipPicked(GObject* source, GAsyncResult* result,
                    gpointer user_data) {
  Row* row = static_cast<Row*>(user_data);
  GError* error = nullptr;
  GFile* file =
      gtk_file_dialog_open_finish(GTK_FILE_DIALOG(source), result, &error);
  std::filesystem::path path = PickedPath(row, file, error);
  if (!path.empty() && !row->window->sky_busy &&
      !row->window->sky_previews_running) {
    StartSkyJob(row, std::move(path), {});
  }
}

void OnSkyFolderPicked(GObject* source, GAsyncResult* result,
                       gpointer user_data) {
  Row* row = static_cast<Row*>(user_data);
  GError* error = nullptr;
  GFile* folder = gtk_file_dialog_select_folder_finish(GTK_FILE_DIALOG(source),
                                                       result, &error);
  std::filesystem::path path = PickedPath(row, folder, error);
  if (!path.empty() && !row->window->sky_busy &&
      !row->window->sky_previews_running) {
    StartSkyJob(row, std::move(path), {});
  }
}

void OnImportSkyZip(GSimpleAction*, GVariant*, gpointer user_data) {
  Row* row = static_cast<Row*>(user_data);
  GtkFileDialog* dialog = gtk_file_dialog_new();
  gtk_file_dialog_set_title(dialog, "Import Skies From a Zip File");
  GtkFileFilter* filter = gtk_file_filter_new();
  gtk_file_filter_set_name(filter, "Zip files");
  gtk_file_filter_add_suffix(filter, "zip");
  GListStore* filters = g_list_store_new(GTK_TYPE_FILE_FILTER);
  g_list_store_append(filters, filter);
  gtk_file_dialog_set_filters(dialog, G_LIST_MODEL(filters));
  g_object_unref(filters);
  g_object_unref(filter);
  gtk_file_dialog_open(dialog, GTK_WINDOW(row->window->widget), nullptr,
                       OnSkyZipPicked, row);
  g_object_unref(dialog);
}

void OnImportSkyFolder(GSimpleAction*, GVariant*, gpointer user_data) {
  Row* row = static_cast<Row*>(user_data);
  GtkFileDialog* dialog = gtk_file_dialog_new();
  gtk_file_dialog_set_title(dialog, "Import Skies From a Folder");
  gtk_file_dialog_select_folder(dialog, GTK_WINDOW(row->window->widget),
                                nullptr, OnSkyFolderPicked, row);
  g_object_unref(dialog);
}

void SetRowText(GtkWidget* widget, std::string_view title,
                std::string_view subtitle) {
  adw_preferences_row_set_use_markup(ADW_PREFERENCES_ROW(widget), FALSE);
  adw_preferences_row_set_title(ADW_PREFERENCES_ROW(widget),
                                Text(title).c_str());
  // A text row shows its title inside the field and has no subtitle.
  if (ADW_IS_ACTION_ROW(widget)) {
    adw_action_row_set_subtitle(ADW_ACTION_ROW(widget),
                                Text(subtitle).c_str());
  }
}

void AddToContainer(GtkWidget* container, GtkWidget* widget) {
  if (ADW_IS_EXPANDER_ROW(container)) {
    adw_expander_row_add_row(ADW_EXPANDER_ROW(container), widget);
  } else {
    adw_preferences_group_add(ADW_PREFERENCES_GROUP(container), widget);
  }
}

GtkWidget* NewResetButton(Row* row) {
  GtkWidget* button = gtk_button_new_from_icon_name("nightcap-reset-symbolic");
  gtk_widget_set_tooltip_text(button, "Reset to default");
  SetAccessibleLabel(button, "Reset " + Text(row->setting->title));
  gtk_widget_set_valign(button, GTK_ALIGN_CENTER);
  gtk_widget_add_css_class(button, "flat");
  gtk_widget_set_visible(button, FALSE);
  g_signal_connect(button, "clicked", G_CALLBACK(OnReset), row);
  return button;
}

struct CacheJob {
  std::filesystem::path android_data_root;
  std::filesystem::path lock;
  bool clear = false;
  std::uintmax_t bytes = 0;
  std::string error;
};

void RunCacheJob(GTask* task, gpointer, gpointer task_data, GCancellable*) {
  auto* job = static_cast<CacheJob*>(task_data);
  if (!job->clear) {
    job->bytes = mocktail::runtime::RobloxCacheBytes(job->android_data_root);
    g_task_return_boolean(task, TRUE);
    return;
  }
  std::error_code error;
  std::filesystem::create_directories(job->lock.parent_path(), error);
  const mocktail::runtime::SingleInstanceLock lock =
      mocktail::runtime::SingleInstanceLock::Acquire(job->lock);
  if (lock.already_running()) {
    job->error =
        "Close Nightcap, or wait for the other clear to finish, then try "
        "again.";
  } else if (!lock.acquired()) {
    job->error = "Cannot clear the Roblox cache: " + lock.error();
  } else {
    const mocktail::runtime::RobloxCacheClear cleared =
        mocktail::runtime::ClearRobloxCache(job->android_data_root);
    job->bytes = cleared.bytes;
    if (!cleared) job->error = "Cannot clear the Roblox cache: " + cleared.error;
  }
  g_task_return_boolean(task, job->error.empty());
}

std::string SizeText(std::uintmax_t bytes) {
  char* text = g_format_size(bytes);
  std::string result(text);
  g_free(text);
  return result;
}

void ShowCacheSize(SettingsWindow* window, std::uintmax_t bytes) {
  const std::string subtitle =
      Text(window->cache->setting->subtitle) +
      (bytes == 0 ? " Nothing to clear." : " Using " + SizeText(bytes) + ".");
  adw_action_row_set_subtitle(ADW_ACTION_ROW(window->cache->widget),
                              subtitle.c_str());
}

void StartCacheJob(SettingsWindow* window, bool clear);

void OnCacheJobDone(GObject*, GAsyncResult* result, gpointer user_data) {
  auto* window = static_cast<SettingsWindow*>(user_data);
  GTask* task = G_TASK(result);
  const auto* job = static_cast<const CacheJob*>(g_task_get_task_data(task));
  const bool done = g_task_propagate_boolean(task, nullptr);
  if (job->clear) g_application_release(g_application_get_default());
  if (window->closed) return;
  gtk_widget_set_sensitive(window->cache_button, TRUE);
  if (!done) {
    ShowError(window, job->error);
    StartCacheJob(window, false);
    return;
  }
  if (job->clear) {
    const std::string message =
        "Cleared " + SizeText(job->bytes) + " of Roblox cache.";
    AdwToast* toast = adw_toast_new(message.c_str());
    adw_toast_set_use_markup(toast, FALSE);
    adw_toast_overlay_add_toast(window->toasts, toast);
  }
  ShowCacheSize(window, job->clear ? 0 : job->bytes);
}

void StartCacheJob(SettingsWindow* window, bool clear) {
  gtk_widget_set_sensitive(window->cache_button, FALSE);
  if (clear) g_application_hold(g_application_get_default());
  auto* job = new CacheJob{window->android_data_root, window->roblox_data_lock,
                           clear, 0, std::string()};
  GTask* task = g_task_new(nullptr, nullptr, OnCacheJobDone, window);
  g_task_set_task_data(task, job, [](gpointer data) {
    delete static_cast<CacheJob*>(data);
  });
  g_task_run_in_thread(task, RunCacheJob);
  g_object_unref(task);
}

struct NightcapJob {
  enum Action { kShow, kCheck, kInstall };
  Action action = kShow;
  // updates.nightcap: "off" keeps the window from asking GitHub by itself.
  std::string mode;
  mocktail::runtime::NightcapUpdaterStatus status;
  std::string install_error;
};

void RunNightcapJob(GTask* task, gpointer, gpointer task_data, GCancellable*) {
  auto* job = static_cast<NightcapJob*>(task_data);
  const mocktail::runtime::ProcessEnvironment environment;
  const auto paths = mocktail::runtime::RuntimePaths::FromEnvironment(environment);
  using mocktail::runtime::NightcapCheck;
  // Every launcher start and game close asks GitHub, unless that is off.
  NightcapCheck check = job->mode == "off" ? NightcapCheck::kOffline
                                           : NightcapCheck::kForce;
  if (job->action == NightcapJob::kCheck) check = NightcapCheck::kForce;
  if (job->action == NightcapJob::kInstall) {
    const auto installed = mocktail::runtime::RunNightcapInstall(environment, paths);
    if (!installed) {
      job->install_error =
          installed.details.empty() ? installed.error : installed.details;
    }
    check = NightcapCheck::kOffline;
  }
  job->status = mocktail::runtime::ReadNightcapUpdaterStatus(environment, paths, check);
  g_task_return_boolean(task, TRUE);
}

std::string NightcapSubtitle(const mocktail::runtime::NightcapUpdaterStatus& status) {
  if (!status.error.empty()) return "Can't check for updates: " + status.error;
  if (!status.installed_pending.empty()) {
    return status.installed_pending +
           " is installed. Restart Nightcap to use it.";
  }
  if (status.newer) {
    std::string text = status.latest + " is out.";
    if (status.can_install) return text;
    if (!status.command.empty()) return text + " Update it with the command below.";
    return status.note.empty() ? text : text + " " + status.note;
  }
  if (!status.latest.empty()) return "You have the newest release.";
  return "Not checked yet.";
}

void StartNightcapJob(SettingsWindow* window, NightcapJob::Action action);
void OpenPage(SettingsWindow* window, std::string_view name);

void ShowUpdateStrip(SettingsWindow* window) {
  if (window->update_strip == nullptr) return;
  const nightcap::ui::UpdateStrip strip =
      nightcap::ui::DescribeUpdateStrip(window->strip_facts);
  window->strip_action = strip.action;
  adw_banner_set_title(window->update_strip, strip.title.c_str());
  adw_banner_set_button_label(
      window->update_strip,
      strip.button_enabled && !strip.button.empty() ? strip.button.c_str() : nullptr);
  if (strip.urgent) {
    gtk_widget_add_css_class(GTK_WIDGET(window->update_strip), "urgent");
  } else {
    gtk_widget_remove_css_class(GTK_WIDGET(window->update_strip), "urgent");
  }
  const bool home =
      g_strcmp0(gtk_stack_get_visible_child_name(window->stack), "home") == 0;
  adw_banner_set_revealed(window->update_strip, home && !strip.title.empty());
}

struct RobloxJob {
  bool install = false;
  std::filesystem::path catalog;
  std::string runtime_build_id;
  mocktail::update::RobloxUpdateOffer offer;
  bool refused = false;
  std::string error;
};

void RunRobloxJob(GTask* task, gpointer, gpointer task_data, GCancellable*) {
  auto* job = static_cast<RobloxJob*>(task_data);
  const mocktail::runtime::ProcessEnvironment environment;
  const auto paths = mocktail::runtime::RuntimePaths::FromEnvironment(environment);
  if (job->install) {
    const auto updated = mocktail::runtime::RunRobloxUpdate(environment, paths);
    if (!updated) {
      job->error = updated.details.empty() ? updated.error : updated.details;
    }
  }
  job->offer = mocktail::update::ReadRobloxUpdateOffer(
      paths.data_root(), job->catalog, job->runtime_build_id);
  job->refused = !job->offer.installed_name.empty() && !job->offer.newer_name.empty() &&
                 mocktail::runtime::QueryRobloxUpgradeAction(
                     job->offer.installed_name, nullptr) == "Required";
  g_task_return_boolean(task, TRUE);
}

void OnRobloxJobDone(GObject*, GAsyncResult* result, gpointer user_data) {
  auto* window = static_cast<SettingsWindow*>(user_data);
  GTask* task = G_TASK(result);
  const auto* job = static_cast<const RobloxJob*>(g_task_get_task_data(task));
  (void)g_task_propagate_boolean(task, nullptr);
  if (job->install) g_application_release(g_application_get_default());
  if (window->closed) return;
  nightcap::ui::UpdateStripFacts& facts = window->strip_facts;
  if (job->install) {
    facts.roblox_updating = false;
    if (window->launcher_updating) window->launcher_updating(false);
  }
  facts.roblox_installed = job->offer.installed_name;
  facts.roblox_newer = job->offer.newer_name;
  facts.roblox_refused = job->refused;
  if (job->offer.installed_name != window->roblox_version) {
    window->roblox_version = job->offer.installed_name;
    if (window->launcher_roblox_version) {
      window->launcher_roblox_version(window->roblox_version);
    }
  }
  if (!job->error.empty()) {
    ShowError(window, "Roblox could not update: " + job->error);
  } else if (job->install) {
    Toast(window, "Roblox " + job->offer.installed_name + " is installed.");
  }
  ShowUpdateStrip(window);
}

void StartRobloxJob(SettingsWindow* window, bool install) {
  if (window->strip_facts.roblox_updating) return;
  if (install) {
    g_application_hold(g_application_get_default());
    window->strip_facts.roblox_updating = true;
    if (window->launcher_updating) window->launcher_updating(true);
    ShowUpdateStrip(window);
  }
  auto* job = new RobloxJob;
  job->install = install;
  job->catalog = window->catalog;
  job->runtime_build_id = window->runtime_build_id;
  GTask* task = g_task_new(nullptr, nullptr, OnRobloxJobDone, window);
  g_task_set_task_data(task, job,
                       [](gpointer data) { delete static_cast<RobloxJob*>(data); });
  g_task_run_in_thread(task, RunRobloxJob);
  g_object_unref(task);
}

void OnUpdateStripClicked(AdwBanner*, gpointer user_data) {
  auto* window = static_cast<SettingsWindow*>(user_data);
  switch (window->strip_action) {
    case nightcap::ui::UpdateStripAction::kRoblox:
      StartRobloxJob(window, true);
      break;
    case nightcap::ui::UpdateStripAction::kNightcap:
      StartNightcapJob(window, NightcapJob::kInstall);
      break;
    case nightcap::ui::UpdateStripAction::kNightcapHowTo:
      OpenPage(window, "about");
      break;
    case nightcap::ui::UpdateStripAction::kNone:
      break;
  }
}

// Beside Home's wordmark: this version, or the release waiting for the user.
void ShowVersionPill(SettingsWindow* window,
                     const mocktail::runtime::NightcapUpdaterStatus& status) {
  if (window->version_pill == nullptr) return;
  const bool waiting = status.error.empty() && status.newer &&
                       status.installed_pending.empty();
  std::string text = mocktail::runtime::CurrentSessionBuildInformation().version;
  std::string tooltip = "About Nightcap and its updates";
  if (!status.installed_pending.empty()) {
    text = "Restart to use " + status.installed_pending;
    tooltip = "Nightcap " + status.installed_pending +
              " is installed. Restart Nightcap to use it.";
  } else if (waiting) {
    text = "Update to " + status.latest;
    tooltip = "Nightcap " + status.latest + " is out";
  }
  gtk_label_set_text(window->version_pill_label, text.c_str());
  gtk_widget_set_tooltip_text(window->version_pill, tooltip.c_str());
  if (waiting || !status.installed_pending.empty()) {
    gtk_widget_add_css_class(window->version_pill, "update");
  } else {
    gtk_widget_remove_css_class(window->version_pill, "update");
  }
}

void OnNightcapJobDone(GObject*, GAsyncResult* result, gpointer user_data) {
  auto* window = static_cast<SettingsWindow*>(user_data);
  GTask* task = G_TASK(result);
  const auto* job = static_cast<const NightcapJob*>(g_task_get_task_data(task));
  (void)g_task_propagate_boolean(task, nullptr);
  if (job->action == NightcapJob::kInstall) {
    g_application_release(g_application_get_default());
  }
  if (window->closed) return;
  const auto& status = job->status;
  window->nightcap_can_install =
      status.error.empty() && status.newer && status.can_install &&
      status.installed_pending.empty();
  gtk_button_set_label(GTK_BUTTON(window->nightcap_button),
                       window->nightcap_can_install ? "Update" : "Check");
  if (window->nightcap_can_install) {
    gtk_widget_add_css_class(window->nightcap_button, "suggested-action");
  } else {
    gtk_widget_remove_css_class(window->nightcap_button, "suggested-action");
  }
  gtk_widget_set_sensitive(window->nightcap_button, TRUE);
  adw_action_row_set_subtitle(ADW_ACTION_ROW(window->nightcap->widget),
                              NightcapSubtitle(status).c_str());
  if (status.error.empty()) window->nightcap_latest = status.latest;
  ShowVersionPill(window, status);
  const bool show_command = status.error.empty() && status.newer &&
                            !status.can_install && !status.command.empty();
  adw_action_row_set_subtitle(ADW_ACTION_ROW(window->nightcap_command),
                              status.command.c_str());
  gtk_widget_set_visible(window->nightcap_command, show_command);
  if (job->action == NightcapJob::kInstall) {
    window->strip_facts.nightcap_installing = false;
  }
  window->strip_facts.nightcap_latest =
      status.error.empty() && status.newer && status.installed_pending.empty()
          ? status.latest
          : std::string();
  window->strip_facts.nightcap_can_install = window->nightcap_can_install;
  ShowUpdateStrip(window);
  if (!job->install_error.empty()) {
    ShowError(window, "Nightcap could not update itself: " + job->install_error);
  } else if (job->action == NightcapJob::kInstall) {
    AdwToast* toast = adw_toast_new("Nightcap is updated. Restart Nightcap to use it.");
    adw_toast_set_use_markup(toast, FALSE);
    adw_toast_overlay_add_toast(window->toasts, toast);
  }
}

void StartNightcapJob(SettingsWindow* window, NightcapJob::Action action) {
  gtk_widget_set_sensitive(window->nightcap_button, FALSE);
  if (action == NightcapJob::kInstall) {
    g_application_hold(g_application_get_default());
    window->strip_facts.nightcap_installing = true;
    ShowUpdateStrip(window);
  }
  auto* job = new NightcapJob;
  job->action = action;
  job->mode = window->document.Value("updates.nightcap");
  GTask* task = g_task_new(nullptr, nullptr, OnNightcapJobDone, window);
  g_task_set_task_data(task, job, [](gpointer data) {
    delete static_cast<NightcapJob*>(data);
  });
  g_task_run_in_thread(task, RunNightcapJob);
  g_object_unref(task);
}

void OnCopyNightcapCommand(AdwActionRow* row, gpointer user_data) {
  auto* window = static_cast<SettingsWindow*>(user_data);
  gdk_clipboard_set_text(gtk_widget_get_clipboard(GTK_WIDGET(row)),
                         adw_action_row_get_subtitle(row));
  AdwToast* toast = adw_toast_new("Copied the update command");
  adw_toast_set_timeout(toast, 2);
  adw_toast_overlay_add_toast(window->toasts, toast);
}

void OnNightcapButtonClicked(GtkButton*, gpointer user_data) {
  auto* window = static_cast<SettingsWindow*>(user_data);
  StartNightcapJob(window, window->nightcap_can_install ? NightcapJob::kInstall
                                                        : NightcapJob::kCheck);
}

void OnClearCacheResponse(AdwAlertDialog*, const char* response,
                          gpointer user_data) {
  if (g_strcmp0(response, "clear") == 0) {
    StartCacheJob(static_cast<SettingsWindow*>(user_data), true);
  }
}

void OnClearCacheClicked(GtkButton*, gpointer user_data) {
  auto* window = static_cast<SettingsWindow*>(user_data);
  AdwDialog* question = adw_alert_dialog_new(
      "Clear Roblox cache?",
      "Roblox downloads game assets again the next time you join a game. "
      "Settings and sign-in are kept.");
  adw_alert_dialog_add_responses(ADW_ALERT_DIALOG(question), "cancel",
                                 "Cancel", "clear", "Clear", nullptr);
  adw_alert_dialog_set_response_appearance(ADW_ALERT_DIALOG(question), "clear",
                                           ADW_RESPONSE_DESTRUCTIVE);
  adw_alert_dialog_set_default_response(ADW_ALERT_DIALOG(question), "cancel");
  adw_alert_dialog_set_close_response(ADW_ALERT_DIALOG(question), "cancel");
  g_signal_connect(question, "response", G_CALLBACK(OnClearCacheResponse),
                   window);
  adw_dialog_present(question, window->widget);
}

void AddRow(SettingsWindow* window, GtkWidget* container,
            const Setting& setting, bool expander_switch = false) {
  Row& row = window->rows.emplace_back();
  row.window = window;
  row.setting = &setting;
  if (expander_switch) {
    row.widget = container;
    row.expander_switch = true;
    g_signal_connect(container, "notify::enable-expansion",
                     G_CALLBACK(OnExpanderToggled), &row);
    return;
  }
  switch (setting.kind) {
    case SettingKind::kToggle:
      row.widget = adw_switch_row_new();
      g_signal_connect(row.widget, "notify::active",
                       G_CALLBACK(OnToggleChanged), &row);
      break;
    case SettingKind::kLinkHandler:
      row.widget = adw_switch_row_new();
      g_signal_connect(row.widget, "notify::active",
                       G_CALLBACK(OnLinkHandlerChanged), &row);
      gtk_widget_set_visible(row.widget, nightcap::ui::CanChangeLinkHandler());
      break;
    case SettingKind::kChoice:
      row.widget = adw_combo_row_new();
      g_signal_connect(row.widget, "notify::selected",
                       G_CALLBACK(OnChoiceChanged), &row);
      break;
    case SettingKind::kDevice:
      row.widget = adw_combo_row_new();
      g_signal_connect(row.widget, "notify::selected",
                       G_CALLBACK(OnDeviceChanged), &row);
      break;
    case SettingKind::kFrameRate:
      row.widget = adw_combo_row_new();
      SetChoices(&row);
      row.custom =
          NewNumberRow(1, mocktail::ui::kMaximumCustomFrameRate, 1);
      gtk_spin_button_set_value(SpinOf(row.custom),
                                mocktail::ui::kDefaultCustomFrameRate);
      SetRowText(row.custom, "Custom limit", "Frames per second");
      g_signal_connect(row.widget, "notify::selected",
                       G_CALLBACK(OnFrameRateModeChanged), &row);
      g_signal_connect(SpinOf(row.custom), "notify::value",
                       G_CALLBACK(OnSteppedValueChanged), &row);
      break;
    case SettingKind::kNumber:
      row.widget =
          NewNumberRow(setting.minimum, setting.maximum, setting.step);
      g_signal_connect(SpinOf(row.widget), "notify::value",
                       G_CALLBACK(OnSteppedValueChanged), &row);
      if (setting.applies_here && setting.zero_label.empty()) {
        g_signal_connect(SpinOf(row.widget), "changed",
                         G_CALLBACK(OnNumberTextChanged), &row);
      }
      if (!setting.zero_label.empty()) {
        // A numeric spin button drops the label's letters.
        GtkSpinButton* spin = SpinOf(row.widget);
        gtk_spin_button_set_numeric(spin, FALSE);
        g_signal_connect(spin, "output", G_CALLBACK(OnNumberOutput), &row);
        g_signal_connect(spin, "input", G_CALLBACK(OnNumberInput), &row);
      }
      break;
    case SettingKind::kText:
    case SettingKind::kPassword:
    case SettingKind::kFile:
      row.widget = setting.kind == SettingKind::kPassword
                       ? adw_password_entry_row_new()
                       : adw_entry_row_new();
      adw_entry_row_set_show_apply_button(ADW_ENTRY_ROW(row.widget), TRUE);
      row.reset = NewResetButton(&row);
      adw_entry_row_add_suffix(ADW_ENTRY_ROW(row.widget), row.reset);
      g_signal_connect(row.widget, "apply", G_CALLBACK(OnTextApplied), &row);
      if (setting.kind == SettingKind::kFile) {
        row.pick = gtk_button_new_from_icon_name("nightcap-folder-open-symbolic");
        gtk_widget_set_tooltip_text(row.pick, "Choose a file");
        SetAccessibleLabel(row.pick, "Choose a file for " + Text(setting.title));
        gtk_widget_set_valign(row.pick, GTK_ALIGN_CENTER);
        gtk_widget_add_css_class(row.pick, "flat");
        // The picker stands in for the pencil.
        HideDescendant(row.widget, "edit-icon");
        adw_entry_row_add_suffix(ADW_ENTRY_ROW(row.widget), row.pick);
        g_signal_connect(row.pick, "clicked", G_CALLBACK(OnPickFile), &row);
      }
      break;
    case SettingKind::kEditor:
      row.widget = adw_action_row_new();
      adw_action_row_add_suffix(
          ADW_ACTION_ROW(row.widget),
          gtk_image_new_from_icon_name("nightcap-go-next-symbolic"));
      gtk_list_box_row_set_activatable(GTK_LIST_BOX_ROW(row.widget), TRUE);
      g_signal_connect(row.widget, "activated",
                       G_CALLBACK(OnFFlagsActivated), window);
      break;
    case SettingKind::kFolder:
      row.widget = adw_action_row_new();
      adw_action_row_add_suffix(
          ADW_ACTION_ROW(row.widget),
          gtk_image_new_from_icon_name("nightcap-folder-open-symbolic"));
      gtk_list_box_row_set_activatable(GTK_LIST_BOX_ROW(row.widget), TRUE);
      g_signal_connect(row.widget, "activated",
                       G_CALLBACK(OnFolderActivated), &row);
      break;
    case SettingKind::kSky: {
      row.widget = adw_preferences_row_new();
      gtk_list_box_row_set_activatable(GTK_LIST_BOX_ROW(row.widget), FALSE);
      window->sky_grid = gtk_flow_box_new();
      GtkFlowBox* grid = GTK_FLOW_BOX(window->sky_grid);
      gtk_flow_box_set_selection_mode(grid, GTK_SELECTION_SINGLE);
      gtk_flow_box_set_activate_on_single_click(grid, TRUE);
      gtk_flow_box_set_homogeneous(grid, TRUE);
      gtk_flow_box_set_min_children_per_line(grid, 2);
      gtk_flow_box_set_max_children_per_line(grid, 8);
      gtk_flow_box_set_row_spacing(grid, 12);
      gtk_flow_box_set_column_spacing(grid, 12);
      gtk_widget_set_margin_top(window->sky_grid, 12);
      gtk_widget_set_margin_bottom(window->sky_grid, 12);
      gtk_widget_set_margin_start(window->sky_grid, 12);
      gtk_widget_set_margin_end(window->sky_grid, 12);
      gtk_list_box_row_set_child(GTK_LIST_BOX_ROW(row.widget),
                                 window->sky_grid);
      SetAccessibleLabel(row.widget, Text(setting.title));
      SetAccessibleLabel(window->sky_grid, Text(setting.title));
      g_signal_connect(window->sky_grid, "child-activated",
                       G_CALLBACK(OnSkyTileActivated), &row);
      GtkEventController* keys = gtk_event_controller_key_new();
      g_signal_connect(keys, "key-pressed", G_CALLBACK(OnSkyGridKey), &row);
      gtk_widget_add_controller(window->sky_grid, keys);
      GMenu* remove_menu = g_menu_new();
      g_menu_append(remove_menu, "Remove From Library", "sky.remove");
      window->sky_menu =
          gtk_popover_menu_new_from_model(G_MENU_MODEL(remove_menu));
      g_object_unref(remove_menu);
      gtk_popover_set_has_arrow(GTK_POPOVER(window->sky_menu), FALSE);
      gtk_widget_set_halign(window->sky_menu, GTK_ALIGN_START);
      gtk_widget_set_parent(window->sky_menu, row.widget);
      // A popover is not a child the row knows to drop.
      g_signal_connect(row.widget, "destroy",
                       G_CALLBACK(+[](GtkWidget*, gpointer menu) {
                         gtk_widget_unparent(GTK_WIDGET(menu));
                       }),
                       window->sky_menu);
      const GActionEntry entries[] = {
          {"import-zip", OnImportSkyZip, nullptr, nullptr, nullptr, {}},
          {"import-folder", OnImportSkyFolder, nullptr, nullptr, nullptr, {}},
          {"remove", OnRemoveSky, nullptr, nullptr, nullptr, {}},
      };
      GSimpleActionGroup* actions = g_simple_action_group_new();
      g_action_map_add_action_entries(G_ACTION_MAP(actions), entries,
                                      G_N_ELEMENTS(entries), &row);
      gtk_widget_insert_action_group(row.widget, "sky",
                                     G_ACTION_GROUP(actions));
      window->sky_remove = G_SIMPLE_ACTION(
          g_action_map_lookup_action(G_ACTION_MAP(actions), "remove"));
      g_object_unref(actions);
      break;
    }
    case SettingKind::kFont: {
      row.widget = adw_action_row_new();
      window->font_clear = gtk_button_new_with_label("Use Roblox's");
      gtk_widget_set_valign(window->font_clear, GTK_ALIGN_CENTER);
      gtk_widget_add_css_class(window->font_clear, "flat");
      g_signal_connect(window->font_clear, "clicked",
                       G_CALLBACK(OnClearFont), &row);
      GtkWidget* choose = gtk_button_new_with_label("Choose…");
      gtk_widget_set_valign(choose, GTK_ALIGN_CENTER);
      g_signal_connect(choose, "clicked", G_CALLBACK(OnChooseFont), &row);
      adw_action_row_add_suffix(ADW_ACTION_ROW(row.widget),
                                window->font_clear);
      adw_action_row_add_suffix(ADW_ACTION_ROW(row.widget), choose);
      row.custom = adw_preferences_row_new();
      gtk_list_box_row_set_activatable(GTK_LIST_BOX_ROW(row.custom), FALSE);
      window->font_preview = gtk_label_new(
          "The quick brown fox jumps over the lazy dog.\n"
          "0123456789 Play Settings Leave");
      GtkLabel* preview = GTK_LABEL(window->font_preview);
      gtk_label_set_xalign(preview, 0);
      gtk_label_set_wrap(preview, TRUE);
      gtk_widget_set_margin_top(window->font_preview, 14);
      gtk_widget_set_margin_bottom(window->font_preview, 14);
      gtk_widget_set_margin_start(window->font_preview, 12);
      gtk_widget_set_margin_end(window->font_preview, 12);
      gtk_list_box_row_set_child(GTK_LIST_BOX_ROW(row.custom),
                                 window->font_preview);
      // The preview row hides with its label.
      g_object_bind_property(window->font_preview, "visible", row.custom,
                             "visible", G_BINDING_SYNC_CREATE);
      break;
    }
    case SettingKind::kCursor: {
      row.widget = adw_action_row_new();
      GtkWidget* tiles = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 2);
      gtk_widget_set_valign(tiles, GTK_ALIGN_CENTER);
      for (std::size_t index = 0; index < mocktail::ui::kCursorSlots.size();
           ++index) {
        const mocktail::ui::CursorSlot slot = mocktail::ui::kCursorSlots[index];
        const std::string label = Text(mocktail::ui::CursorSlotLabel(slot));
        GtkWidget* image = gtk_image_new();
        gtk_image_set_pixel_size(GTK_IMAGE(image), kCursorTileSize);
        gtk_widget_add_css_class(image, "cursor-well");
        gtk_widget_set_halign(image, GTK_ALIGN_CENTER);
        window->cursor_images[index] = image;
        GtkWidget* caption = gtk_label_new(label.c_str());
        gtk_widget_add_css_class(caption, "caption");
        GtkWidget* box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
        gtk_box_append(GTK_BOX(box), image);
        gtk_box_append(GTK_BOX(box), caption);
        GtkWidget* tile = gtk_button_new();
        gtk_button_set_child(GTK_BUTTON(tile), box);
        gtk_widget_add_css_class(tile, "flat");
        gtk_widget_add_css_class(tile, "cursor-tile");
        gtk_widget_set_tooltip_text(
            tile, ("Choose a PNG for the " + label + " cursor").c_str());
        g_object_set_data(G_OBJECT(tile), "slot",
                          GINT_TO_POINTER(static_cast<int>(slot)));
        g_signal_connect(tile, "clicked", G_CALLBACK(OnChooseCursor), &row);
        GtkGesture* click = gtk_gesture_click_new();
        gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(click),
                                      GDK_BUTTON_SECONDARY);
        g_signal_connect(click, "pressed", G_CALLBACK(OnCursorTileMenu), &row);
        gtk_widget_add_controller(tile, GTK_EVENT_CONTROLLER(click));
        GtkEventController* keys = gtk_event_controller_key_new();
        g_signal_connect(keys, "key-pressed", G_CALLBACK(OnCursorTileKey),
                         &row);
        gtk_widget_add_controller(tile, keys);
        gtk_box_append(GTK_BOX(tiles), tile);
      }
      adw_action_row_add_suffix(ADW_ACTION_ROW(row.widget), tiles);
      GMenu* menu = g_menu_new();
      g_menu_append(menu, "Use Roblox's", "cursor.clear");
      window->cursor_menu = gtk_popover_menu_new_from_model(G_MENU_MODEL(menu));
      g_object_unref(menu);
      gtk_popover_set_has_arrow(GTK_POPOVER(window->cursor_menu), FALSE);
      gtk_widget_set_halign(window->cursor_menu, GTK_ALIGN_START);
      gtk_widget_set_parent(window->cursor_menu, row.widget);
      g_signal_connect(row.widget, "destroy",
                       G_CALLBACK(+[](GtkWidget*, gpointer popover) {
                         gtk_widget_unparent(GTK_WIDGET(popover));
                       }),
                       window->cursor_menu);
      const GActionEntry entries[] = {
          {"clear", OnClearCursor, nullptr, nullptr, nullptr, {}},
      };
      GSimpleActionGroup* actions = g_simple_action_group_new();
      g_action_map_add_action_entries(G_ACTION_MAP(actions), entries,
                                      G_N_ELEMENTS(entries), &row);
      gtk_widget_insert_action_group(row.widget, "cursor",
                                     G_ACTION_GROUP(actions));
      g_object_unref(actions);
      break;
    }
    case SettingKind::kSound: {
      row.widget = adw_action_row_new();
      row.sound_play =
          gtk_button_new_from_icon_name("nightcap-play-symbolic");
      gtk_widget_set_valign(row.sound_play, GTK_ALIGN_CENTER);
      gtk_widget_add_css_class(row.sound_play, "flat");
      gtk_widget_set_tooltip_text(row.sound_play, "Play your sound");
      SetAccessibleLabel(row.sound_play,
                         "Play your " + Text(setting.title) + " sound");
      g_signal_connect(row.sound_play, "clicked", G_CALLBACK(OnPlaySound),
                       &row);
      row.sound_clear = gtk_button_new_with_label("Use Roblox's");
      gtk_widget_set_valign(row.sound_clear, GTK_ALIGN_CENTER);
      gtk_widget_add_css_class(row.sound_clear, "flat");
      g_signal_connect(row.sound_clear, "clicked", G_CALLBACK(OnClearSound),
                       &row);
      GtkWidget* choose = gtk_button_new_with_label("Choose…");
      gtk_widget_set_valign(choose, GTK_ALIGN_CENTER);
      g_signal_connect(choose, "clicked", G_CALLBACK(OnChooseSound), &row);
      adw_action_row_add_suffix(ADW_ACTION_ROW(row.widget), row.sound_play);
      adw_action_row_add_suffix(ADW_ACTION_ROW(row.widget), row.sound_clear);
      adw_action_row_add_suffix(ADW_ACTION_ROW(row.widget), choose);
      break;
    }
    case SettingKind::kNightcapRelease:
      row.widget = adw_action_row_new();
      window->nightcap = &row;
      window->nightcap_button = gtk_button_new_with_label("Check");
      gtk_widget_set_valign(window->nightcap_button, GTK_ALIGN_CENTER);
      adw_action_row_add_suffix(ADW_ACTION_ROW(row.widget),
                                window->nightcap_button);
      g_signal_connect(window->nightcap_button, "clicked",
                       G_CALLBACK(OnNightcapButtonClicked), window);
      row.custom = adw_action_row_new();
      SetRowText(row.custom, "Update command", {});
      adw_action_row_set_subtitle_selectable(ADW_ACTION_ROW(row.custom), TRUE);
      gtk_list_box_row_set_activatable(GTK_LIST_BOX_ROW(row.custom), TRUE);
      gtk_widget_set_tooltip_text(row.custom, "Click to copy");
      adw_action_row_add_suffix(ADW_ACTION_ROW(row.custom),
                                gtk_image_new_from_icon_name("nightcap-copy-symbolic"));
      g_signal_connect(row.custom, "activated",
                       G_CALLBACK(OnCopyNightcapCommand), window);
      gtk_widget_set_visible(row.custom, FALSE);
      window->nightcap_command = row.custom;
      break;
    case SettingKind::kCache:
      row.widget = adw_action_row_new();
      window->cache = &row;
      window->cache_button = gtk_button_new_with_label("Clear");
      gtk_widget_set_valign(window->cache_button, GTK_ALIGN_CENTER);
      adw_action_row_add_suffix(ADW_ACTION_ROW(row.widget),
                                window->cache_button);
      g_signal_connect(window->cache_button, "clicked",
                       G_CALLBACK(OnClearCacheClicked), window);
      break;
  }
  if (row.reset == nullptr && setting.kind != SettingKind::kEditor &&
      setting.kind != SettingKind::kFolder &&
      setting.kind != SettingKind::kCache &&
      setting.kind != SettingKind::kNightcapRelease &&
      setting.kind != SettingKind::kSky &&
      setting.kind != SettingKind::kFont &&
      setting.kind != SettingKind::kCursor &&
      setting.kind != SettingKind::kSound &&
      setting.kind != SettingKind::kLinkHandler) {
    row.reset = NewResetButton(&row);
    adw_action_row_add_suffix(ADW_ACTION_ROW(row.widget), row.reset);
    // Before the row's own control, so the control stays at the edge.
    if (GtkWidget* suffixes = gtk_widget_get_parent(row.reset);
        GTK_IS_BOX(suffixes)) {
      gtk_box_reorder_child_after(GTK_BOX(suffixes), row.reset, nullptr);
    }
  }
  SetRowText(row.widget, setting.title, setting.subtitle);
  if (setting.kind == SettingKind::kCache) StartCacheJob(window, false);
  if (setting.kind == SettingKind::kNightcapRelease) {
    StartNightcapJob(window, NightcapJob::kShow);
  }
  AddToContainer(container, row.widget);
  if (row.custom != nullptr) {
    AddToContainer(container, row.custom);
  }
}

struct SidebarEntry {
  std::string_view name;
  std::string_view title;
  std::string_view icon_name;
  std::string_view section;
};

// The launcher's own pages come first; the settings pages follow.
const std::vector<SidebarEntry>& SidebarEntries() {
  static const std::vector<SidebarEntry> settings = [] {
    std::vector<SidebarEntry> entries;
    for (const SettingsPage& page : mocktail::ui::SettingsPages()) {
      entries.push_back({page.name, page.title, page.icon_name, page.section});
    }
    return entries;
  }();
  static const std::vector<SidebarEntry> with_launcher = [] {
    std::vector<SidebarEntry> entries = {
        {"home", "Home", "nightcap-home-symbolic", "Play"},
        {"servers", "Servers", "nightcap-servers-symbolic", "Play"}};
    entries.insert(entries.end(), settings.begin(), settings.end());
    return entries;
  }();
  return with_launcher;
}

const SidebarEntry& PageOf(const SettingsWindow& window, GtkListBoxRow* row) {
  return SidebarEntries()[static_cast<std::size_t>(
      gtk_list_box_row_get_index(row))];
}

// Puts a section name above the first sidebar row of each section.
void SetSidebarHeader(GtkListBoxRow* row, GtkListBoxRow* before,
                      gpointer user_data) {
  const auto& window = *static_cast<const SettingsWindow*>(user_data);
  const SidebarEntry& page = PageOf(window, row);
  if (before != nullptr && PageOf(window, before).section == page.section) {
    gtk_list_box_row_set_header(row, nullptr);
    return;
  }
  char* upper = g_utf8_strup(page.section.data(),
                             static_cast<gssize>(page.section.size()));
  GtkWidget* label = gtk_label_new(upper);
  g_free(upper);
  gtk_label_set_xalign(GTK_LABEL(label), 0);
  gtk_widget_add_css_class(label, "caption-heading");
  gtk_widget_add_css_class(label, "dim-label");
  gtk_widget_set_margin_start(label, 14);
  gtk_widget_set_margin_top(label, before == nullptr ? 6 : 18);
  gtk_widget_set_margin_bottom(label, 6);
  gtk_list_box_row_set_header(row, label);
}

void OnPageSelected(GtkListBox*, GtkListBoxRow* row, gpointer user_data) {
  auto* window = static_cast<SettingsWindow*>(user_data);
  if (row == nullptr) {
    return;
  }
  const SidebarEntry& page = PageOf(*window, row);
  gtk_stack_set_visible_child_name(window->stack, Text(page.name).c_str());
  adw_navigation_page_set_title(window->content_page,
                                Text(page.title).c_str());
}

// On a narrow window the sidebar and the settings take turns.
void OnPageActivated(GtkListBox*, GtkListBoxRow*, gpointer user_data) {
  adw_navigation_split_view_set_show_content(
      static_cast<SettingsWindow*>(user_data)->split, TRUE);
}


// KDE's layout adds the window icon to each header bar, doubling the artwork.
// Empty when the layout has no icon.
std::string DecorationLayoutWithoutIcon() {
  gchar* layout = nullptr;
  g_object_get(gtk_settings_get_default(), "gtk-decoration-layout", &layout,
               nullptr);
  std::string text = layout != nullptr ? layout : "";
  g_free(layout);
  const size_t at = text.find("icon");
  if (at == std::string::npos) return {};
  text.erase(at, 4);
  if (at < text.size() && text[at] == ',') text.erase(at, 1);
  return text;
}

// The Nightcap artwork beside the name. The artwork is built in, so it shows
// whether or not the icon theme has Nightcap's icon installed.
GtkWidget* NewLogo(int size, const char* css_class) {
  GtkWidget* image = nullptr;
  GBytes* bytes = g_bytes_new_static(
      mocktail::platform::internal::kMocktailWindowIconPng,
      mocktail::platform::internal::kMocktailWindowIconPngSize);
  if (GdkTexture* texture = gdk_texture_new_from_bytes(bytes, nullptr)) {
    image = gtk_image_new_from_paintable(GDK_PAINTABLE(texture));
    gtk_image_set_pixel_size(GTK_IMAGE(image), size);
    gtk_widget_add_css_class(image, css_class);
    g_object_unref(texture);
  }
  g_bytes_unref(bytes);
  return image;
}

GtkWidget* BuildSidebarTitle() {
  // The artwork has clear space around it, so the gap to the name is small.
  GtkWidget* box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
  if (GtkWidget* image = NewLogo(28, "sidebar-logo")) {
    // Puts the artwork's left corner on the sidebar icons' left edge.
    gtk_widget_set_margin_start(image, 10);
    gtk_box_append(GTK_BOX(box), image);
  }
  GtkWidget* label = gtk_label_new("Nightcap");
  gtk_widget_add_css_class(label, "title");
  gtk_widget_add_css_class(label, "sidebar-title");
  gtk_label_set_xalign(GTK_LABEL(label), 0);
  // Tells this app apart from the Mac edition.
  GtkWidget* edition = gtk_label_new("Android edition");
  gtk_widget_add_css_class(edition, "caption");
  gtk_widget_add_css_class(edition, "dim-label");
  gtk_label_set_xalign(GTK_LABEL(edition), 0);
  GtkWidget* text = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
  gtk_widget_set_valign(text, GTK_ALIGN_CENTER);
  // Replaces the header-bar title padding, which the caption doesn't get.
  gtk_widget_set_margin_start(text, 12);
  gtk_box_append(GTK_BOX(text), label);
  gtk_box_append(GTK_BOX(text), edition);
  gtk_box_append(GTK_BOX(box), text);
  return box;
}

void OnVersionPillClicked(GtkButton*, gpointer user_data) {
  auto* window = static_cast<SettingsWindow*>(user_data);
  const int last = static_cast<int>(SidebarEntries().size()) - 1;
  gtk_list_box_select_row(window->sidebar,
                          gtk_list_box_get_row_at_index(window->sidebar, last));
  adw_navigation_split_view_set_show_content(window->split, TRUE);
}

GtkWidget* BuildVersionPill(SettingsWindow* window) {
  GtkWidget* dot = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
  gtk_widget_add_css_class(dot, "dot");
  gtk_widget_set_valign(dot, GTK_ALIGN_CENTER);
  GtkWidget* label = gtk_label_new(
      mocktail::runtime::CurrentSessionBuildInformation().version.c_str());
  gtk_label_set_ellipsize(GTK_LABEL(label), PANGO_ELLIPSIZE_END);
  window->version_pill_label = GTK_LABEL(label);
  GtkWidget* box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
  gtk_box_append(GTK_BOX(box), dot);
  gtk_box_append(GTK_BOX(box), label);
  GtkWidget* pill = gtk_button_new();
  gtk_button_set_child(GTK_BUTTON(pill), box);
  gtk_widget_add_css_class(pill, "flat");
  gtk_widget_add_css_class(pill, "version-pill");
  gtk_widget_set_tooltip_text(pill, "About Nightcap and its updates");
  SetAccessibleLabel(pill, "About Nightcap");
  g_signal_connect(pill, "clicked", G_CALLBACK(OnVersionPillClicked), window);
  gtk_widget_set_focus_on_click(pill, FALSE);
  window->version_pill = pill;
  return pill;
}

GtkWidget* BuildSidebar(SettingsWindow* window) {
  GtkWidget* list = gtk_list_box_new();
  window->sidebar = GTK_LIST_BOX(list);
  gtk_widget_add_css_class(list, "navigation-sidebar");
  gtk_list_box_set_selection_mode(GTK_LIST_BOX(list), GTK_SELECTION_BROWSE);
  gtk_list_box_set_header_func(GTK_LIST_BOX(list), SetSidebarHeader, window,
                               nullptr);
  for (const SidebarEntry& page : SidebarEntries()) {
    GtkWidget* box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
    gtk_box_append(GTK_BOX(box),
                   gtk_image_new_from_icon_name(Text(page.icon_name).c_str()));
    GtkWidget* label = gtk_label_new(Text(page.title).c_str());
    gtk_label_set_xalign(GTK_LABEL(label), 0);
    gtk_widget_set_hexpand(label, TRUE);
    gtk_box_append(GTK_BOX(box), label);
    gtk_list_box_append(GTK_LIST_BOX(list), box);
    SetAccessibleLabel(gtk_widget_get_parent(box), Text(page.title));
  }
  SetAccessibleLabel(list, "Settings pages");
  g_signal_connect(list, "row-selected", G_CALLBACK(OnPageSelected), window);
  g_signal_connect(list, "row-activated", G_CALLBACK(OnPageActivated),
                   window);

  GtkWidget* scrolled = gtk_scrolled_window_new();
  gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scrolled),
                                 GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
  gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scrolled), list);

  // The artwork and name sit at the left, in line with the rows below.
  GtkWidget* header = adw_header_bar_new();
  adw_header_bar_set_show_title(ADW_HEADER_BAR(header), FALSE);
  const std::string layout = DecorationLayoutWithoutIcon();
  if (!layout.empty()) {
    adw_header_bar_set_decoration_layout(ADW_HEADER_BAR(header), layout.c_str());
  }
  GtkWidget* title = BuildSidebarTitle();
  gtk_widget_set_margin_start(title, 4);
  adw_header_bar_pack_start(ADW_HEADER_BAR(header), title);
  GtkWidget* toolbar = adw_toolbar_view_new();
  adw_toolbar_view_add_top_bar(ADW_TOOLBAR_VIEW(toolbar), header);
  adw_toolbar_view_set_content(ADW_TOOLBAR_VIEW(toolbar), scrolled);
  // Home and Servers come first; Settings opens on the page after them.
  gtk_list_box_select_row(
      GTK_LIST_BOX(list),
      gtk_list_box_get_row_at_index(GTK_LIST_BOX(list),
                                    window->start_on_settings ? 2 : 0));
  return toolbar;
}

GtkWidget* BuildNotice(SettingsWindow* window) {
  GtkWidget* icon =
      gtk_image_new_from_icon_name("nightcap-info-symbolic");
  GtkWidget* label = gtk_label_new(kSavedText);
  window->notice_label = GTK_LABEL(label);
  gtk_label_set_xalign(GTK_LABEL(label), 0);
  gtk_label_set_wrap(GTK_LABEL(label), TRUE);
  gtk_widget_set_hexpand(label, TRUE);
  gtk_widget_set_margin_start(icon, 14);
  gtk_widget_set_margin_end(label, 14);
  window->undo = gtk_button_new_with_label("Undo");
  gtk_widget_set_tooltip_text(window->undo, "Take the last change back");
  gtk_widget_set_valign(window->undo, GTK_ALIGN_CENTER);
  gtk_widget_set_margin_end(window->undo, 8);
  gtk_widget_add_css_class(window->undo, "flat");
  g_signal_connect(window->undo, "clicked", G_CALLBACK(OnUndo), window);
  window->restart = gtk_button_new_with_label("Restart Now");
  gtk_widget_set_valign(window->restart, GTK_ALIGN_CENTER);
  gtk_widget_set_margin_end(window->restart, 8);
  gtk_widget_add_css_class(window->restart, "suggested-action");
  gtk_widget_set_visible(window->restart, FALSE);
  g_signal_connect(window->restart, "clicked", G_CALLBACK(OnRestartClicked),
                   window);
  gtk_widget_set_margin_top(label, 12);
  gtk_widget_set_margin_bottom(label, 12);

  GtkWidget* bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
  gtk_widget_add_css_class(bar, "notice-bar");
  gtk_box_append(GTK_BOX(bar), icon);
  gtk_box_append(GTK_BOX(bar), label);
  gtk_box_append(GTK_BOX(bar), window->undo);
  gtk_box_append(GTK_BOX(bar), window->restart);

  GtkEventController* motion = gtk_event_controller_motion_new();
  g_signal_connect(motion, "enter",
                   G_CALLBACK(+[](GtkEventControllerMotion*, double, double,
                                  gpointer data) {
                     static_cast<SettingsWindow*>(data)->notice_hovered = true;
                   }),
                   window);
  g_signal_connect(motion, "leave",
                   G_CALLBACK(+[](GtkEventControllerMotion*, gpointer data) {
                     static_cast<SettingsWindow*>(data)->notice_hovered = false;
                   }),
                   window);
  gtk_widget_add_controller(bar, motion);

  GtkWidget* revealer = gtk_revealer_new();
  window->notice = GTK_REVEALER(revealer);
  gtk_revealer_set_transition_type(window->notice,
                                   GTK_REVEALER_TRANSITION_TYPE_SLIDE_UP);
  gtk_revealer_set_child(window->notice, bar);
  return revealer;
}

std::string BuildVersionText() {
  return mocktail::runtime::FormatBuildVersion(
      mocktail::runtime::CurrentSessionBuildInformation());
}

void OnCopyVersion(GtkButton* button, gpointer user_data) {
  gdk_clipboard_set_text(gtk_widget_get_clipboard(GTK_WIDGET(button)),
                         ("Nightcap " + BuildVersionText()).c_str());
  AdwToast* toast = adw_toast_new("Copied the version");
  adw_toast_set_timeout(toast, 2);
  adw_toast_overlay_add_toast(
      static_cast<SettingsWindow*>(user_data)->toasts, toast);
}

void OnCopyLog(GtkButton* button, gpointer user_data) {
  SettingsWindow* window = static_cast<SettingsWindow*>(user_data);
  std::string text;
  std::string error;
  if (!mocktail::runtime::ReadLatestSessionLog(window->logs_root, &text,
                                               &error)) {
    ShowError(window, error);
    return;
  }
  gdk_clipboard_set_text(gtk_widget_get_clipboard(GTK_WIDGET(button)),
                         text.c_str());
  // GNOME has no clipboard manager, so the copy dies with this window.
  AdwToast* toast =
      adw_toast_new("Copied the log. Paste it before closing Settings.");
  adw_toast_set_timeout(toast, 3);
  adw_toast_overlay_add_toast(window->toasts, toast);
}

GtkWidget* BuildAboutHero(const SettingsWindow& window) {
  GtkWidget* hero = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
  gtk_widget_set_halign(hero, GTK_ALIGN_CENTER);
  gtk_widget_set_margin_top(hero, 12);
  if (GtkWidget* logo = NewLogo(112, "about-logo")) {
    gtk_box_append(GTK_BOX(hero), logo);
  }
  GtkWidget* name = gtk_label_new("Nightcap");
  gtk_widget_add_css_class(name, "about-name");
  gtk_box_append(GTK_BOX(hero), name);
  GtkWidget* version = gtk_label_new(BuildVersionText().c_str());
  gtk_label_set_selectable(GTK_LABEL(version), TRUE);
  gtk_widget_add_css_class(version, "about-version");
  gtk_box_append(GTK_BOX(hero), version);
  if (!window.roblox_version.empty()) {
    GtkWidget* roblox =
        gtk_label_new(("Roblox " + window.roblox_version).c_str());
    gtk_widget_add_css_class(roblox, "about-roblox");
    gtk_widget_set_halign(roblox, GTK_ALIGN_CENTER);
    gtk_widget_set_margin_top(roblox, 4);
    gtk_box_append(GTK_BOX(hero), roblox);
  }
  return hero;
}

constexpr char kRepositoryUrl[] = "https://github.com/CoderDayton/nightcap";

void OnLinkActivated(AdwActionRow* row, gpointer user_data) {
  auto* window = static_cast<SettingsWindow*>(user_data);
  const char* link =
      static_cast<const char*>(g_object_get_data(G_OBJECT(row), "link"));
  std::string url = kRepositoryUrl;
  if (g_strcmp0(link, "notes") == 0) {
    url += window->nightcap_latest.empty()
               ? "/releases"
               : "/releases/tag/v" + window->nightcap_latest;
  } else if (g_strcmp0(link, "issues") == 0) {
    url += "/issues";
  }
  GtkUriLauncher* launcher = gtk_uri_launcher_new(url.c_str());
  gtk_uri_launcher_launch(launcher, GTK_WINDOW(window->widget), nullptr,
                          nullptr, nullptr);
  g_object_unref(launcher);
}

GtkWidget* BuildLinksGroup(SettingsWindow* window) {
  GtkWidget* group = adw_preferences_group_new();
  adw_preferences_group_set_title(ADW_PREFERENCES_GROUP(group), "Links");
  const struct {
    const char* link;
    const char* title;
    const char* subtitle;
  } links[] = {
      {"notes", "What's new", "The newest release's notes on GitHub"},
      {"source", "Source code", "github.com/CoderDayton/nightcap"},
      {"issues", "Report a bug", "Attach the log copied below"},
  };
  for (const auto& link : links) {
    GtkWidget* row = adw_action_row_new();
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(row), link.title);
    adw_action_row_set_subtitle(ADW_ACTION_ROW(row), link.subtitle);
    gtk_list_box_row_set_activatable(GTK_LIST_BOX_ROW(row), TRUE);
    adw_action_row_add_suffix(
        ADW_ACTION_ROW(row),
        gtk_image_new_from_icon_name("nightcap-external-symbolic"));
    g_object_set_data(G_OBJECT(row), "link", const_cast<char*>(link.link));
    g_signal_connect(row, "activated", G_CALLBACK(OnLinkActivated), window);
    adw_preferences_group_add(ADW_PREFERENCES_GROUP(group), row);
  }
  return group;
}

GtkWidget* BuildAboutGroup(SettingsWindow* window) {
  GtkWidget* group = adw_preferences_group_new();
  adw_preferences_group_set_title(ADW_PREFERENCES_GROUP(group), "Support");
  GtkWidget* row = adw_action_row_new();
  adw_preferences_row_set_title(ADW_PREFERENCES_ROW(row), "Version");
  adw_action_row_set_subtitle(ADW_ACTION_ROW(row), BuildVersionText().c_str());
  adw_action_row_set_subtitle_selectable(ADW_ACTION_ROW(row), TRUE);
  GtkWidget* copy = gtk_button_new_from_icon_name("nightcap-copy-symbolic");
  gtk_widget_set_valign(copy, GTK_ALIGN_CENTER);
  gtk_widget_set_tooltip_text(copy, "Copy for a bug report");
  SetAccessibleLabel(copy, "Copy Version");
  gtk_widget_add_css_class(copy, "flat");
  g_signal_connect(copy, "clicked", G_CALLBACK(OnCopyVersion), window);
  adw_action_row_add_suffix(ADW_ACTION_ROW(row), copy);
  adw_preferences_group_add(ADW_PREFERENCES_GROUP(group), row);

  GtkWidget* log_row = adw_action_row_new();
  adw_preferences_row_set_title(ADW_PREFERENCES_ROW(log_row), "Log");
  adw_action_row_set_subtitle(ADW_ACTION_ROW(log_row),
                              "The log from the last time Nightcap ran");
  GtkWidget* copy_log = gtk_button_new_with_label("Copy Log");
  gtk_widget_set_valign(copy_log, GTK_ALIGN_CENTER);
  gtk_widget_set_tooltip_text(copy_log, "Copy for a bug report");
  g_signal_connect(copy_log, "clicked", G_CALLBACK(OnCopyLog), window);
  adw_action_row_add_suffix(ADW_ACTION_ROW(log_row), copy_log);
  adw_preferences_group_add(ADW_PREFERENCES_GROUP(group), log_row);
  return group;
}

void OpenPage(SettingsWindow* window, std::string_view name) {
  const std::vector<SidebarEntry>& entries = SidebarEntries();
  for (std::size_t index = 0; index < entries.size(); ++index) {
    if (entries[index].name == name) {
      gtk_list_box_select_row(
          window->sidebar,
          gtk_list_box_get_row_at_index(window->sidebar, static_cast<int>(index)));
      adw_navigation_split_view_set_show_content(window->split, TRUE);
      return;
    }
  }
}

// Grays the launcher's Play while the game is open, and returns whether it is.
bool UpdateGameRunning(SettingsWindow* window) {
  // An empty lock path finds nothing running. A restart from here is closing
  // or starting the game.
  const bool running =
      window->restarting ||
      mocktail::runtime::FindRunningInstance(window->instance_lock).running;
  if (window->launcher_game_running) window->launcher_game_running(running);
  return running;
}

gboolean OnGameTimer(gpointer user_data) {
  auto* window = static_cast<SettingsWindow*>(user_data);
  const bool running = UpdateGameRunning(window);
  if (running != window->strip_facts.game_running) {
    const bool closed = window->strip_facts.game_running && !running;
    window->strip_facts.game_running = running;
    // What came out while it ran.
    if (closed) {
      // A check finishing first would offer the install again.
      if (!window->strip_facts.nightcap_installing) {
        StartNightcapJob(window, NightcapJob::kShow);
      }
      StartRobloxJob(window, false);
    }
    ShowUpdateStrip(window);
  }
  return G_SOURCE_CONTINUE;
}

// Readies the game for Play or a join. `main` execs it once the window is
// gone, so it takes this process's place: inside Flatpak a detached child
// would die with the sandbox when the window exits.
bool StartNightcap(SettingsWindow* window, const std::string& link) {
  if (window->play_program.empty()) {
    ShowError(window, "Start Nightcap from its menu entry to play.");
    return false;
  }
  if (access(window->play_program.c_str(), X_OK) != 0) {
    ShowError(window, "Cannot start Nightcap: " + window->play_program.string() + ": " +
                          std::strerror(errno));
    return false;
  }
  // The window is gone once the game starts, so a link it would refuse is
  // reported here.
  mocktail::runtime::RobloxExperienceLaunchRequest request;
  if (!link.empty() && !mocktail::runtime::ParseRobloxLaunchUri(link, &request).ok()) {
    ShowError(window, "Cannot join that server: its link is not valid.");
    return false;
  }
  window->pending_game =
      nightcap::launcher::BuildPlayCommand(window->play_program.string(),
                                           window->game_options, link, environ);
  return true;
}

// Starts the game, joining `link` when there is one, and closes the window.
void LaunchGame(SettingsWindow* window, const std::string& link) {
  // The game may have opened since the last check. A join while it runs is
  // sent to it by the `mocktail` started below.
  if (UpdateGameRunning(window) && link.empty()) return;
  if (window->strip_facts.roblox_updating) {
    Toast(window, "Roblox is updating. Play once it is done.");
    return;
  }
  // Mid-restart there is no game holding the lock to send a join to yet.
  if (window->restarting) {
    Toast(window, "Nightcap is restarting. Join once it is back.");
    return;
  }
  SaveStepped(window);
  // Play counts as applying text typed into a field. A refused text shows its
  // error and keeps the window open to fix it.
  for (Row& row : window->rows) {
    if (TextEdited(row) && !ApplyText(&row)) return;
  }
  if (!StartNightcap(window, link)) return;
  gtk_window_destroy(GTK_WINDOW(window->widget));
}

void AddLauncherPages(SettingsWindow* window, GtkWidget* stack) {
  nightcap::ui::LauncherHost host;
  host.servers_file = window->servers_file;
  host.place_cache = window->place_cache;
  host.roblox_version = window->roblox_version;
  host.roblox_download_bytes = window->roblox_download_bytes;
  host.nightcap_version =
      mocktail::runtime::CurrentSessionBuildInformation().version;
  host.value = [window](std::string_view key) {
    return window->document.Value(key);
  };
  host.active = [window](std::string_view key) {
    return window->document.IsActive(key);
  };
  host.set = [window](std::string_view key, const std::string& value) {
    for (Row& row : window->rows) {
      if (row.setting->key == key) {
        Apply(&row, value);
        return;
      }
    }
  };
  host.save = [window](std::string_view key, const std::string& value) {
    std::string error;
    if (!EditDocument(window).Set(key, value, &error)) {
      ShowError(window, error);
      // The document now holds what is on disk.
      RefreshRows(window);
    }
  };
  host.open_page = [window](std::string_view name) { OpenPage(window, name); };
  host.launch = [window](const std::string& link) { LaunchGame(window, link); };
  host.toast = [window](const std::string& text) { Toast(window, text); };
  host.logo = [](int size) { return NewLogo(size, "sidebar-logo"); };
  nightcap::ui::LauncherPages pages =
      nightcap::ui::BuildLauncherPages(std::move(host));
  gtk_stack_add_named(GTK_STACK(stack), pages.home, "home");
  gtk_stack_add_named(GTK_STACK(stack), pages.servers, "servers");
  window->launch_bar = pages.bar;
  ApplyWindowOpacity(window);
  if (pages.version_slot != nullptr) {
    gtk_box_append(GTK_BOX(pages.version_slot), BuildVersionPill(window));
  }
  window->tile_rows = pages.tile_rows;
  window->launcher_refresh = std::move(pages.refresh);
  window->launcher_game_running = std::move(pages.set_game_running);
  window->launcher_updating = std::move(pages.set_updating);
  window->launcher_roblox_version = std::move(pages.set_roblox_version);
  window->strip_facts.game_running = UpdateGameRunning(window);
  if (!window->instance_lock.empty()) {
    window->game_timer = g_timeout_add_seconds(1, OnGameTimer, window);
  }
}

GtkWidget* BuildPages(SettingsWindow* window) {
  GtkWidget* stack = gtk_stack_new();
  window->stack = GTK_STACK(stack);
  AddLauncherPages(window, stack);
  for (const SettingsPage& page : mocktail::ui::SettingsPages()) {
    if (page.name == "plugins") {
      mocktail::ui::PluginsPageHost host;
      host.plugins_dir = window->plugins_dir;
      host.storage_dir = window->plugins_storage_dir;
      host.toast = [window](const std::string& text) { Toast(window, text); };
      host.show_error = [window](const std::string& text) { ShowError(window, text); };
      gtk_stack_add_named(GTK_STACK(stack), mocktail::ui::BuildPluginsPage(std::move(host)),
                          "plugins");
      continue;
    }
    // A clamp of our own instead of AdwPreferencesPage, whose fixed 600 px
    // clamp leaves wide empty gutters.
    GtkWidget* groups = gtk_box_new(GTK_ORIENTATION_VERTICAL, 24);
    gtk_widget_set_margin_top(groups, nightcap::ui::kPageMarginTop);
    gtk_widget_set_margin_bottom(groups, nightcap::ui::kPageMarginTop);
    gtk_widget_set_margin_start(groups, nightcap::ui::kPageMargin);
    gtk_widget_set_margin_end(groups, nightcap::ui::kPageMargin);
    GtkWidget* clamp = adw_clamp_new();
    adw_clamp_set_maximum_size(ADW_CLAMP(clamp), nightcap::ui::kPageMaxWidth);
    adw_clamp_set_tightening_threshold(ADW_CLAMP(clamp),
                                       nightcap::ui::kPageMaxWidth);
    adw_clamp_set_child(ADW_CLAMP(clamp), groups);
    GtkWidget* page_widget = gtk_scrolled_window_new();
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(page_widget),
                                   GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(page_widget), clamp);
    if (page.name == "about") {
      gtk_box_append(GTK_BOX(groups), BuildAboutHero(*window));
    }
    for (const SettingsGroup& group : page.groups) {
      GtkWidget* group_widget = adw_preferences_group_new();
      adw_preferences_group_set_title(ADW_PREFERENCES_GROUP(group_widget),
                                      Text(group.title).c_str());
      adw_preferences_group_set_description(
          ADW_PREFERENCES_GROUP(group_widget),
          group.description.empty() ? nullptr
                                    : Text(group.description).c_str());
      GtkWidget* container = group_widget;
      std::size_t first = 0;
      if (!group.expander.empty()) {
        container = adw_expander_row_new();
        SetRowText(container, group.expander, {});
        adw_expander_row_set_subtitle(ADW_EXPANDER_ROW(container),
                                      Text(group.expander_subtitle).c_str());
        if (group.expander_switch && !group.settings.empty()) {
          adw_expander_row_set_show_enable_switch(ADW_EXPANDER_ROW(container),
                                                  TRUE);
          AddRow(window, container, group.settings.front(), true);
          first = 1;
        }
        adw_preferences_group_add(ADW_PREFERENCES_GROUP(group_widget),
                                  container);
      }
      for (std::size_t index = first; index < group.settings.size();
           ++index) {
        if (group.more_from != 0 && index == group.more_from) {
          GtkWidget* more = adw_expander_row_new();
          SetRowText(more, "More", {});
          adw_preferences_group_add(ADW_PREFERENCES_GROUP(group_widget), more);
          // Open, so a changed setting inside is not hidden.
          for (std::size_t inner = index; inner < group.settings.size();
               ++inner) {
            if (window->document.IsChanged(group.settings[inner])) {
              adw_expander_row_set_expanded(ADW_EXPANDER_ROW(more), TRUE);
              break;
            }
          }
          container = more;
        }
        AddRow(window, container, group.settings[index]);
      }
      gtk_box_append(GTK_BOX(groups), group_widget);
    }
    if (page.name == "about") {
      gtk_box_append(GTK_BOX(groups), BuildLinksGroup(window));
      gtk_box_append(GTK_BOX(groups), BuildAboutGroup(window));
    }
    gtk_stack_add_named(GTK_STACK(stack), page_widget,
                        Text(page.name).c_str());
  }
  return stack;
}

// Home's banner runs under a clear header bar; the other pages keep theirs.
void OnVisiblePage(GObject*, GParamSpec*, gpointer user_data) {
  auto* window = static_cast<SettingsWindow*>(user_data);
  const bool home =
      g_strcmp0(gtk_stack_get_visible_child_name(window->stack), "home") == 0;
  adw_toolbar_view_set_extend_content_to_top_edge(window->content_toolbar, home);
  adw_header_bar_set_show_title(window->content_header, !home);
  if (home) {
    gtk_widget_add_css_class(GTK_WIDGET(window->content_header), "over-banner");
  } else {
    gtk_widget_remove_css_class(GTK_WIDGET(window->content_header), "over-banner");
  }
  ShowUpdateStrip(window);
}

// The sidebar of pages beside the settings of the chosen one.
GtkWidget* BuildSplitView(SettingsWindow* window,
                          AdwApplicationWindow* window_widget) {
  GtkWidget* split = adw_navigation_split_view_new();
  window->split = ADW_NAVIGATION_SPLIT_VIEW(split);
  adw_navigation_split_view_set_min_sidebar_width(window->split, 224);
  adw_navigation_split_view_set_max_sidebar_width(window->split, 260);

  GtkWidget* toasts = adw_toast_overlay_new();
  window->toasts = ADW_TOAST_OVERLAY(toasts);
  adw_toast_overlay_set_child(window->toasts, BuildPages(window));
  GtkWidget* toolbar = adw_toolbar_view_new();
  GtkWidget* header = adw_header_bar_new();
  window->content_toolbar = ADW_TOOLBAR_VIEW(toolbar);
  window->content_header = ADW_HEADER_BAR(header);
  adw_toolbar_view_add_top_bar(ADW_TOOLBAR_VIEW(toolbar), header);
  // A top bar, so Home's banner runs under it and nothing on the page moves.
  GtkWidget* strip = adw_banner_new("");
  gtk_widget_add_css_class(strip, "update-strip");
  window->update_strip = ADW_BANNER(strip);
  g_signal_connect(strip, "button-clicked", G_CALLBACK(OnUpdateStripClicked), window);
  adw_toolbar_view_add_top_bar(ADW_TOOLBAR_VIEW(toolbar), strip);
  g_signal_connect(window->stack, "notify::visible-child-name",
                   G_CALLBACK(OnVisiblePage), window);
  OnVisiblePage(nullptr, nullptr, window);
  StartRobloxJob(window, false);
  adw_toolbar_view_add_bottom_bar(ADW_TOOLBAR_VIEW(toolbar),
                                  BuildNotice(window));
  if (window->launch_bar != nullptr) {
    adw_toolbar_view_add_bottom_bar(ADW_TOOLBAR_VIEW(toolbar),
                                    window->launch_bar);
  }
  adw_toolbar_view_set_content(ADW_TOOLBAR_VIEW(toolbar), toasts);
  window->content_page = adw_navigation_page_new(toolbar, "Settings");
  adw_navigation_split_view_set_content(window->split, window->content_page);

  // The sidebar selects its first row, which needs the pages above.
  adw_navigation_split_view_set_sidebar(
      window->split,
      adw_navigation_page_new(BuildSidebar(window), "Nightcap"));

  // The launcher's four-tile rows go to two a line before tiles get too
  // narrow. The last matching breakpoint wins, so the narrow one repeats it.
  GValue two = G_VALUE_INIT;
  g_value_init(&two, G_TYPE_UINT);
  g_value_set_uint(&two, 2);
  const auto two_a_line = [&](AdwBreakpoint* breakpoint) {
    for (GtkWidget* row : window->tile_rows) {
      adw_breakpoint_add_setter(breakpoint, G_OBJECT(row), "min-children-per-line", &two);
      adw_breakpoint_add_setter(breakpoint, G_OBJECT(row), "max-children-per-line", &two);
    }
  };
  if (!window->tile_rows.empty()) {
    AdwBreakpoint* medium =
        adw_breakpoint_new(adw_breakpoint_condition_parse("max-width: 940sp"));
    two_a_line(medium);
    adw_application_window_add_breakpoint(window_widget, medium);
  }
  AdwBreakpoint* narrow =
      adw_breakpoint_new(adw_breakpoint_condition_parse("max-width: 620sp"));
  GValue collapsed = G_VALUE_INIT;
  g_value_init(&collapsed, G_TYPE_BOOLEAN);
  g_value_set_boolean(&collapsed, TRUE);
  adw_breakpoint_add_setter(narrow, G_OBJECT(split), "collapsed", &collapsed);
  g_value_unset(&collapsed);
  two_a_line(narrow);
  g_value_unset(&two);
  adw_application_window_add_breakpoint(window_widget, narrow);
  return split;
}

GtkWidget* BuildProblemPage(const SettingsWindow& window,
                            const std::string& error) {
  GtkWidget* page = adw_status_page_new();
  adw_status_page_set_icon_name(ADW_STATUS_PAGE(page),
                                "nightcap-warn-symbolic");
  adw_status_page_set_title(ADW_STATUS_PAGE(page),
                            "The settings file has a problem");
  char* description = g_markup_printf_escaped(
      "%s\n\nFix or remove this file, then open Settings again:\n%s",
      error.c_str(), window.document.config_file().c_str());
  adw_status_page_set_description(ADW_STATUS_PAGE(page), description);
  g_free(description);
  return page;
}

void OnDiscardTextResponse(AdwAlertDialog*, const char* response,
                           gpointer user_data) {
  if (g_strcmp0(response, "discard") == 0) {
    gtk_window_destroy(
        GTK_WINDOW(static_cast<SettingsWindow*>(user_data)->widget));
  }
}

// Closing asks first while a text row holds text that is not applied.
gboolean OnCloseRequest(GtkWindow*, gpointer user_data) {
  auto* window = static_cast<SettingsWindow*>(user_data);
  SaveStepped(window);
  const Row* edited = nullptr;
  for (const Row& row : window->rows) {
    if (TextEdited(row)) {
      edited = &row;
      break;
    }
  }
  if (edited == nullptr) {
    return FALSE;
  }
  const std::string body = "The text typed into \"" +
                           Text(edited->setting->title) +
                           "\" is not applied.";
  AdwDialog* question = adw_alert_dialog_new("Discard changes?", nullptr);
  adw_alert_dialog_set_body(ADW_ALERT_DIALOG(question), body.c_str());
  adw_alert_dialog_add_responses(ADW_ALERT_DIALOG(question), "keep",
                                 "Keep Editing", "discard", "Discard",
                                 nullptr);
  adw_alert_dialog_set_response_appearance(ADW_ALERT_DIALOG(question),
                                           "discard",
                                           ADW_RESPONSE_DESTRUCTIVE);
  adw_alert_dialog_set_default_response(ADW_ALERT_DIALOG(question), "keep");
  adw_alert_dialog_set_close_response(ADW_ALERT_DIALOG(question), "keep");
  g_signal_connect(question, "response", G_CALLBACK(OnDiscardTextResponse),
                   window);
  adw_dialog_present(question, window->widget);
  return TRUE;
}

void OnWindowDestroy(GtkWidget*, gpointer user_data) {
  auto* window = static_cast<SettingsWindow*>(user_data);
  window->closed = true;
  StopNoticeTimer(window);
  if (window->game_timer != 0) {
    g_source_remove(window->game_timer);
    window->game_timer = 0;
  }
  if (window->stepped_timer != 0) {
    g_source_remove(window->stepped_timer);
    window->stepped_timer = 0;
  }
  window->stepped = nullptr;
}

// Nightcap's own icons, the same on every desktop whatever its icon theme.
void RegisterNightcapIcons() {
  GBytes* bytes = g_bytes_new_static(
      nightcap::ui::internal::kNightcapIconResource,
      nightcap::ui::internal::kNightcapIconResourceSize);
  GError* error = nullptr;
  GResource* resource = g_resource_new_from_data(bytes, &error);
  g_bytes_unref(bytes);
  if (resource == nullptr) {
    std::cerr << "  [launcher] built-in icons failed to load: "
              << (error != nullptr ? error->message : "unknown") << "\n";
    g_clear_error(&error);
    return;
  }
  g_resources_register(resource);
  g_resource_unref(resource);
  gtk_icon_theme_add_resource_path(
      gtk_icon_theme_get_for_display(gdk_display_get_default()),
      "/io/github/CoderDayton/nightcap/icons");
}

void OnActivate(GtkApplication* application, gpointer user_data) {
  auto* window = static_cast<SettingsWindow*>(user_data);
  if (GtkWindow* existing = gtk_application_get_active_window(application)) {
    gtk_window_present(existing);
    return;
  }

  adw_style_manager_set_color_scheme(adw_style_manager_get_default(),
                                     ADW_COLOR_SCHEME_FORCE_DARK);
  RegisterNightcapIcons();
  GtkCssProvider* style = gtk_css_provider_new();
  gtk_css_provider_load_from_string(style, kWindowStyle);
  gtk_style_context_add_provider_for_display(
      gdk_display_get_default(), GTK_STYLE_PROVIDER(style),
      GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
  g_object_unref(style);

  GtkWidget* window_widget = adw_application_window_new(application);
  window->widget = window_widget;
  gtk_window_set_title(GTK_WINDOW(window_widget), "Nightcap");
  // Taller than a 1366x768 screen; window managers shrink it to fit there.
  gtk_window_set_default_size(GTK_WINDOW(window_widget), 1040, 800);
  gtk_widget_set_size_request(window_widget, 360, 420);
  gtk_window_set_icon_name(GTK_WINDOW(window_widget), kApplicationId);
  g_signal_connect(window_widget, "close-request",
                   G_CALLBACK(OnCloseRequest), window);
  g_signal_connect(window_widget, "destroy", G_CALLBACK(OnWindowDestroy),
                   window);

  GtkWidget* content = nullptr;
  std::string error;
  const bool loaded = window->document.Load(&error);
  if (loaded) {
    FindAudioDevices(window);
    content = BuildSplitView(window, ADW_APPLICATION_WINDOW(window_widget));
    RefreshRows(window);
  } else {
    content = adw_toolbar_view_new();
    adw_toolbar_view_add_top_bar(ADW_TOOLBAR_VIEW(content),
                                 adw_header_bar_new());
    adw_toolbar_view_set_content(ADW_TOOLBAR_VIEW(content),
                                 BuildProblemPage(*window, error));
  }

  adw_application_window_set_content(ADW_APPLICATION_WINDOW(window_widget),
                                     content);
  gtk_window_present(GTK_WINDOW(window_widget));
  if (loaded && nightcap::ui::ShouldAskAboutLinks(window->links_marker)) {
    AskAboutLinks(window);
  }
}

}  // namespace

int main(int argc, char* argv[]) {
  g_set_application_name("Nightcap");
  const mocktail::runtime::RuntimePaths paths =
      mocktail::runtime::RuntimePaths::FromEnvironment(
          mocktail::runtime::ProcessEnvironment());
  SettingsWindow window(paths.config_file(),
                        paths.config_root() / "fflags.json");
  const auto absolute_path = [](const char* name) {
    const char* value = std::getenv(name);
    return value != nullptr && std::filesystem::path(value).is_absolute()
               ? std::filesystem::path(value)
               : std::filesystem::path();
  };
  window.instance_lock =
      absolute_path(mocktail::runtime::kInstanceLockVariable);
  window.android_data_root = paths.android_data_root();
  window.asset_overlay_dir = paths.asset_overlay_dir();
  window.sky_library = paths.sky_library_dir();
  window.font_dir = paths.custom_font_dir();
  window.plugins_dir = paths.config_root() / "plugins";
  window.plugins_storage_dir = paths.data_root() / "plugins" / "storage";
  window.logs_root = paths.logs_root();
  window.roblox_data_lock = mocktail::runtime::RobloxDataLockPath(paths);
  window.roblox_version = mocktail::runtime::ActiveVersionName(paths);
  window.restart_program =
      absolute_path(mocktail::runtime::kRestartProgramVariable);
  window.servers_file =
      nightcap::session::ServerHistoryFile(paths.state_root());
  window.links_marker = nightcap::ui::LinksAskedMarker(paths.state_root());
  window.place_cache = nightcap::places::PlaceCacheDir(paths.cache_root());
  window.play_program = absolute_path(nightcap::launcher::kPlayProgramVariable);
  {
    std::error_code error;
    window.catalog = mocktail::update::RobloxCatalogPath(
        std::filesystem::read_symlink("/proc/self/exe", error),
        MOCKTAIL_DEFAULT_COMPATIBILITY_MANIFEST);
  }
  // The updater records a failed build against the game's binary.
  const std::filesystem::path runtime_binary =
      absolute_path("MOCKTAIL_UPDATE_RUNTIME_BINARY");
  if (const mocktail::compat::BuildIdResult runtime = mocktail::compat::ReadElfBuildId(
          (runtime_binary.empty() ? window.play_program : runtime_binary).string());
      runtime) {
    window.runtime_build_id = runtime.build_id;
  }
  const mocktail::update::RobloxUpdateOffer offer = mocktail::update::ReadRobloxUpdateOffer(
      paths.data_root(), window.catalog, window.runtime_build_id);
  window.roblox_download_bytes = offer.download_bytes;
  window.strip_facts.roblox_installed = offer.installed_name;
  window.strip_facts.roblox_newer = offer.newer_name;
  window.strip_facts.nightcap_version =
      mocktail::runtime::CurrentSessionBuildInformation().version;
  // `mocktail` passes these; GApplication must not see them.
  int options = 1;
  if (argc >= 3 && std::string_view(argv[1]) == "--page" &&
      std::string_view(argv[2]) == "settings") {
    window.start_on_settings = true;
    options = 3;
  }
  if (options < argc && std::string_view(argv[options]) == "--") {
    window.game_options.assign(argv + options + 1, argv + argc);
  }

  // The application ID matches the desktop entry so the window gets
  // Nightcap's icon. Nightcap itself does not own the name on the session
  // bus, and neither does this window.
  AdwApplication* application =
      adw_application_new(kApplicationId, G_APPLICATION_NON_UNIQUE);
  g_signal_connect(application, "activate", G_CALLBACK(OnActivate), &window);
  const int status = g_application_run(G_APPLICATION(application), 1, argv);
  g_object_unref(application);
  if (!window.pending_game) return status;
  std::vector<char*> arguments;
  for (std::string& argument : window.pending_game->arguments) {
    arguments.push_back(argument.data());
  }
  arguments.push_back(nullptr);
  std::vector<char*> environment;
  for (std::string& variable : window.pending_game->environment) {
    environment.push_back(variable.data());
  }
  environment.push_back(nullptr);
  std::fflush(nullptr);
  execve(arguments.front(), arguments.data(), environment.data());
  std::fprintf(stderr, "cannot start Nightcap: %s\n", std::strerror(errno));
  return EXIT_FAILURE;
}
