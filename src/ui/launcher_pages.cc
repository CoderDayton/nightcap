#include "launcher_pages.h"

#include <adwaita.h>
#include <time.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <iostream>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "accessible_rows.h"
#include "runtime/https_json.h"
#include "runtime/launcher.h"
#include "runtime/place_cache.h"
#include "runtime/place_metadata.h"
#include "runtime/server_history.h"
#include "runtime/server_status.h"
#include "ui/alert_dialog.h"
#include "ui/game_shortcut.h"
#include "ui/launcher_model.h"
#include "ui/settings_model.h"
#include "mocktail/vr/runtime_manifests.h"

namespace nightcap::ui {

using namespace mocktail::ui;
namespace {

using nightcap::session::PastServer;

constexpr std::size_t kShelfSize = 3;
constexpr int kShelfArtHeight = 128;
// A custom picture is decoded no larger than this, whatever the file's size.
constexpr int kBannerPictureWidth = 1920;
constexpr int kBannerPictureHeight = 1080;
// Places looked up per start; the rest wait for the next one.
constexpr std::size_t kPlaceLookupsPerStart = 30;
constexpr std::size_t kIconBytesMaximum = 1024 * 1024;

struct Launcher {
  LauncherHost host;
  GtkWidget* status_title = nullptr;
  GtkWidget* status_dot = nullptr;
  // Home's banner, and its scene and picture layers.
  GtkWidget* banner = nullptr;
  GtkWidget* backdrop = nullptr;
  GtkWidget* scene = nullptr;
  GtkWidget* picture = nullptr;
  // The picture shown or loading, so a refresh does not decode it again unless
  // the file changed.
  std::string picture_path;
  std::filesystem::file_time_type picture_time;
  GtkWidget* version_slot = nullptr;
  GtkWidget* quick = nullptr;
  GtkWidget* edit = nullptr;
  GtkWidget* shelf = nullptr;
  GtkWidget* shelf_empty = nullptr;
  GtkWidget* servers = nullptr;
  GtkWidget* skip = nullptr;
  GtkWidget* play = nullptr;
  // Shown while vr.play_button is on.
  GtkWidget* play_vr = nullptr;
  bool game_starting = false;
  bool game_running = false;
  bool updating = false;
  // Why Play VR cannot find a runtime, or empty.
  std::string vr_tooltip;
  gint64 vr_tooltip_time = 0;
  bool hovered = false;
  bool filling = false;
  guint refresh_source = 0;
  // The tiles shown, so a refresh can update them in place and keep focus.
  std::vector<const Setting*> quick_shown;
  std::vector<GtkWidget*> quick_controls;
  // Place names and icons from the cache, and the thread that fills it.
  std::map<std::int64_t, nightcap::places::CachedPlace> places;
  std::map<std::int64_t, GdkTexture*> icons;
  // The Rejoin server check in flight; `checked_link` is read once it is done.
  std::thread checker;
  std::atomic<bool> cancel_check{false};
  std::atomic<bool> checked{false};
  std::string checked_link;
  guint check_timer = 0;
  std::thread fetcher;
  std::atomic<bool> cancel_fetch{false};
  std::atomic<bool> fetch_done{false};
  // Places the fetcher stored since the last tick; only they are redrawn.
  std::mutex landed_mutex;
  std::vector<std::int64_t> landed;
  guint fetch_timer = 0;
  // Each card and row shown, so arriving names and icons fill them in place
  // and keep keyboard focus.
  struct PlaceView {
    PastServer server;
    GtkWidget* art = nullptr;
    // The shelf card's overlay or the list's row.
    GtkWidget* holder = nullptr;
    // The shelf card's name; null for a row, whose title is the name.
    GtkWidget* name = nullptr;
    bool large = false;
    bool has_icon = false;
    std::string shown_name;
  };
  std::vector<PlaceView> shelf_views;
  std::vector<PlaceView> server_views;
};

void RemoveChildren(GtkWidget* box) {
  if (GTK_IS_FLOW_BOX(box)) {
    gtk_flow_box_remove_all(GTK_FLOW_BOX(box));
    return;
  }
  while (GtkWidget* child = gtk_widget_get_first_child(box)) {
    gtk_box_remove(GTK_BOX(box), child);
  }
}

// Four equal tiles a line; a narrow window's breakpoint makes it two. Their
// labels ellipsize, so the row never forces the window wider.
GtkWidget* TileRow(int spacing) {
  GtkWidget* row = gtk_flow_box_new();
  gtk_flow_box_set_selection_mode(GTK_FLOW_BOX(row), GTK_SELECTION_NONE);
  gtk_flow_box_set_homogeneous(GTK_FLOW_BOX(row), TRUE);
  gtk_flow_box_set_min_children_per_line(GTK_FLOW_BOX(row), 4);
  gtk_flow_box_set_max_children_per_line(GTK_FLOW_BOX(row), 4);
  gtk_flow_box_set_column_spacing(GTK_FLOW_BOX(row), spacing);
  gtk_flow_box_set_row_spacing(GTK_FLOW_BOX(row), spacing);
  gtk_widget_add_css_class(row, "tile-row");
  return row;
}

void AddTile(GtkWidget* row, GtkWidget* tile) {
  gtk_flow_box_append(GTK_FLOW_BOX(row), tile);
  gtk_widget_set_focusable(gtk_widget_get_parent(tile), FALSE);
}

// The server with its place's name from the cache when the history has none.
PastServer Shown(const Launcher* launcher, PastServer server) {
  if (server.place_name.empty()) {
    const auto found = launcher->places.find(server.place_id);
    if (found != launcher->places.end()) server.place_name = found->second.name;
  }
  return server;
}

void LoadPlaces(Launcher* launcher, const std::vector<PastServer>& servers) {
  for (const PastServer& server : servers) {
    if (launcher->places.count(server.place_id) != 0) continue;
    if (auto cached = nightcap::places::ReadCachedPlace(launcher->host.place_cache,
                                                        server.place_id)) {
      launcher->places.emplace(server.place_id, std::move(*cached));
    }
  }
}

GdkTexture* PlaceIcon(Launcher* launcher, std::int64_t place_id) {
  if (const auto known = launcher->icons.find(place_id); known != launcher->icons.end()) {
    return known->second;
  }
  GdkTexture* texture = nullptr;
  const auto place = launcher->places.find(place_id);
  if (place != launcher->places.end() && !place->second.icon.empty()) {
    texture = gdk_texture_new_from_filename(place->second.icon.c_str(), nullptr);
  }
  launcher->icons.emplace(place_id, texture);
  return texture;
}

void ForgetPlace(Launcher* launcher, std::int64_t place_id) {
  if (const auto icon = launcher->icons.find(place_id); icon != launcher->icons.end()) {
    if (icon->second != nullptr) g_object_unref(icon->second);
    launcher->icons.erase(icon);
  }
  launcher->places.erase(place_id);
}

void ForgetPlaces(Launcher* launcher) {
  for (auto& [place, texture] : launcher->icons) {
    if (texture != nullptr) g_object_unref(texture);
  }
  launcher->icons.clear();
  launcher->places.clear();
}

GtkWidget* Label(const std::string& text, const char* css = nullptr,
                 float xalign = 0) {
  GtkWidget* label = gtk_label_new(text.c_str());
  gtk_label_set_xalign(GTK_LABEL(label), xalign);
  if (css != nullptr) gtk_widget_add_css_class(label, css);
  return label;
}

std::string Initials(const PastServer& server) {
  if (server.place_name.empty()) return {};
  std::string initials;
  bool word = true;
  for (const char c : server.place_name) {
    if (c == ' ' || c == '-' || c == '_') {
      word = true;
    } else if (word && initials.size() < 2 &&
               std::isalnum(static_cast<unsigned char>(c)) != 0) {
      initials += static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
      word = false;
    } else {
      word = false;
    }
  }
  return initials;
}

// The game's icon, or a coloured square with its initials until the icon is
// cached. Large art is a shelf card's; small art a list row's.
GtkWidget* ServerArt(Launcher* launcher, const PastServer& server, bool large) {
  GtkWidget* art = nullptr;
  if (GdkTexture* icon = PlaceIcon(launcher, server.place_id)) {
    GtkWidget* picture = gtk_picture_new_for_paintable(GDK_PAINTABLE(icon));
    gtk_picture_set_content_fit(GTK_PICTURE(picture), GTK_CONTENT_FIT_COVER);
    gtk_picture_set_can_shrink(GTK_PICTURE(picture), TRUE);
    // As an overlay the picture fills the art's size without setting it, and
    // the frame rounds its corners.
    GtkWidget* overlay = gtk_overlay_new();
    GtkWidget* space = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_set_hexpand(space, TRUE);
    gtk_widget_set_vexpand(space, TRUE);
    gtk_overlay_set_child(GTK_OVERLAY(overlay), space);
    gtk_overlay_add_overlay(GTK_OVERLAY(overlay), picture);
    GtkWidget* frame = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_add_css_class(frame, large ? "server-art" : "server-art-small");
    gtk_widget_set_overflow(frame, GTK_OVERFLOW_HIDDEN);
    gtk_box_append(GTK_BOX(frame), overlay);
    // Set explicitly so the spacer's expand doesn't widen a list row's icon.
    gtk_widget_set_hexpand(frame, large);
    gtk_widget_set_vexpand(frame, FALSE);
    if (!large) {
      gtk_widget_set_size_request(frame, 36, 36);
      gtk_widget_set_halign(frame, GTK_ALIGN_START);
    }
    art = frame;
  } else {
    const std::string initials = Initials(server);
    art = initials.empty() ? gtk_image_new_from_icon_name("nightcap-game-symbolic")
                           : gtk_label_new(initials.c_str());
    if (initials.empty()) {
      gtk_image_set_pixel_size(GTK_IMAGE(art), large ? 40 : 18);
    }
    gtk_widget_add_css_class(art, large ? "server-art" : "server-art-small");
    const std::string tint =
        "tint-" + std::to_string(static_cast<unsigned long long>(server.place_id) % 6);
    gtk_widget_add_css_class(art, tint.c_str());
  }
  if (large) {
    gtk_widget_set_size_request(art, -1, kShelfArtHeight);
  } else {
    gtk_widget_set_valign(art, GTK_ALIGN_CENTER);
  }
  return art;
}

std::string PlayedTime(std::int64_t played) {
  const std::time_t time = static_cast<std::time_t>(played);
  std::tm local{};
  localtime_r(&time, &local);
  char am_pm[8] = {};
  std::strftime(am_pm, sizeof(am_pm), "%p", &local);
  char text[32] = {};
  std::strftime(text, sizeof(text), am_pm[0] != '\0' ? "%I:%M %p" : "%H:%M",
                &local);
  std::string shown = text;
  if (am_pm[0] != '\0' && shown.front() == '0') shown.erase(0, 1);
  return shown;
}

void Launch(Launcher* launcher, const std::string& link) {
  // A join while the game is open goes to it; only Play has nothing to send.
  if ((launcher->game_starting || launcher->game_running) && link.empty()) return;
  launcher->host.launch(link);
}

gboolean OnCheckTick(gpointer user_data) {
  auto* launcher = static_cast<Launcher*>(user_data);
  if (!launcher->checked) return G_SOURCE_CONTINUE;
  launcher->checker.join();
  launcher->check_timer = 0;
  // Launching may close the window, and the launcher with it.
  const std::string link = std::move(launcher->checked_link);
  Launch(launcher, link);
  return G_SOURCE_REMOVE;
}

void Rejoin(Launcher* launcher, const PastServer& server) {
  if (!nightcap::session::NeedsServerCheck(server) ||
      launcher->host.value(kCheckServersKey) == "false") {
    Launch(launcher, nightcap::session::RejoinLink(server));
    return;
  }
  if (launcher->checker.joinable()) return;
  launcher->host.toast("Checking the server\u2026");
  launcher->checked = false;
  launcher->checker = std::thread([launcher, server] {
    launcher->checked_link =
        nightcap::session::RejoinAfterCheck(server, &launcher->cancel_check);
    launcher->checked = true;
  });
  launcher->check_timer = g_timeout_add(50, OnCheckTick, launcher);
}

void OnRejoin(GtkButton* button, gpointer launcher) {
  Rejoin(static_cast<Launcher*>(launcher),
         *static_cast<const PastServer*>(g_object_get_data(G_OBJECT(button), "server")));
}

GtkWidget* RejoinButton(Launcher* launcher, const PastServer& server,
                        bool compact) {
  GtkWidget* button =
      compact ? gtk_button_new_from_icon_name("nightcap-play-symbolic")
              : gtk_button_new_with_label("Rejoin");
  if (compact) {
    gtk_widget_add_css_class(button, "circular");
    gtk_widget_set_tooltip_text(button, "Rejoin");
  }
  gtk_widget_set_valign(button, GTK_ALIGN_CENTER);
  g_object_set_data_full(
      G_OBJECT(button), "server", new PastServer(server),
      [](gpointer data) { delete static_cast<PastServer*>(data); });
  SetAccessibleLabel(button, "Rejoin " + ServerName(server));
  g_signal_connect(button, "clicked", G_CALLBACK(OnRejoin), launcher);
  return button;
}

void OnCardReleased(GtkGestureClick* click, int presses, double x, double y, gpointer rejoin) {
  // A double click is one join.
  if (presses > 1) return;
  GtkWidget* card = gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(click));
  if (gtk_widget_contains(card, x, y)) g_signal_emit_by_name(rejoin, "clicked");
}

// `rejoin` claims a click on itself, so one click never joins twice.
void ClickCardToRejoin(GtkWidget* card, GtkWidget* rejoin) {
  GtkGesture* click = gtk_gesture_click_new();
  gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(click), GDK_BUTTON_PRIMARY);
  g_signal_connect(click, "released", G_CALLBACK(OnCardReleased), rejoin);
  gtk_widget_add_controller(card, GTK_EVENT_CONTROLLER(click));
  gtk_widget_set_cursor_from_name(card, "pointer");
}

const Setting* SettingOf(gpointer object) {
  return static_cast<const Setting*>(g_object_get_data(G_OBJECT(object), "setting"));
}

void OnQuickSwitch(GObject* object, GParamSpec*, gpointer user_data) {
  auto* launcher = static_cast<Launcher*>(user_data);
  if (launcher->filling) return;
  const bool on = gtk_switch_get_active(GTK_SWITCH(object));
  launcher->host.set(SettingOf(object)->key, on ? "true" : "false");
}

gboolean OnRefreshIdle(gpointer user_data);

void OnQuickChoice(GObject* object, GParamSpec*, gpointer user_data) {
  auto* launcher = static_cast<Launcher*>(user_data);
  if (launcher->filling) return;
  const Setting* setting = SettingOf(object);
  const guint selected = gtk_drop_down_get_selected(GTK_DROP_DOWN(object));
  if (setting->kind == SettingKind::kFrameRate) {
    if (selected == static_cast<guint>(FrameRateMode::kCustom)) {
      // A custom rate needs a number, which the Graphics page asks for. The
      // tile goes back to the saved rate.
      launcher->host.open_page("graphics");
      launcher->host.toast("Set a custom frame rate here");
      if (launcher->refresh_source == 0) {
        launcher->refresh_source = g_idle_add(OnRefreshIdle, launcher);
      }
      return;
    }
    if (selected < setting->choices.size()) {
      FrameRate rate;
      rate.mode = static_cast<FrameRateMode>(selected);
      launcher->host.set(setting->key, FrameRateValue(rate));
    }
    return;
  }
  if (selected < setting->choices.size()) {
    launcher->host.set(setting->key, std::string(setting->choices[selected].value));
  }
}

void SetupChoiceLabel(GtkSignalListItemFactory*, GObject* item, gpointer short_label) {
  GtkWidget* label = gtk_label_new(nullptr);
  gtk_label_set_xalign(GTK_LABEL(label), 0);
  if (short_label != nullptr) {
    // A small natural width keeps four tiles on a line; hexpand then lets
    // the text use the whole button and cuts it only when the tile is narrow.
    gtk_label_set_ellipsize(GTK_LABEL(label), PANGO_ELLIPSIZE_END);
    gtk_label_set_max_width_chars(GTK_LABEL(label), 8);
    gtk_widget_set_hexpand(label, TRUE);
  }
  gtk_list_item_set_child(GTK_LIST_ITEM(item), label);
}

void BindChoiceLabel(GtkSignalListItemFactory*, GObject* item, gpointer) {
  auto* text = GTK_STRING_OBJECT(gtk_list_item_get_item(GTK_LIST_ITEM(item)));
  gtk_label_set_text(GTK_LABEL(gtk_list_item_get_child(GTK_LIST_ITEM(item))),
                     gtk_string_object_get_string(text));
}

GtkListItemFactory* ChoiceLabels(bool short_label) {
  GtkListItemFactory* factory = gtk_signal_list_item_factory_new();
  g_signal_connect(factory, "setup", G_CALLBACK(SetupChoiceLabel),
                   short_label ? GINT_TO_POINTER(1) : nullptr);
  g_signal_connect(factory, "bind", G_CALLBACK(BindChoiceLabel), nullptr);
  return factory;
}

bool SwitchOn(const Setting& setting, const std::string& value) {
  return (value.empty() ? std::string(setting.default_value) : value) == "true";
}

// A dropdown's choices for `value`, with the one it shows in `selected`.
std::vector<std::string> ChoiceTexts(const Setting& setting, const std::string& value,
                                     guint* selected) {
  std::vector<std::string> labels;
  for (const SettingChoice& choice : setting.choices) labels.emplace_back(choice.label);
  *selected = 0;
  if (setting.kind == SettingKind::kFrameRate) {
    const FrameRate rate = ParseFrameRate(value);
    *selected = static_cast<guint>(rate.mode);
    if (rate.mode == FrameRateMode::kCustom && *selected < labels.size()) {
      labels[*selected] = std::to_string(rate.custom) + " FPS";
    }
    return labels;
  }
  const std::size_t index = ChoiceIndex(setting, value);
  if (index == kNoChoice) {
    labels.emplace_back(value);
    *selected = static_cast<guint>(labels.size() - 1);
  } else {
    *selected = static_cast<guint>(index);
  }
  return labels;
}

GtkWidget* QuickTile(Launcher* launcher, const Setting& setting) {
  // One cell of the strip: the group across the top, then the name and its
  // switch. A dropdown takes the name's place.
  GtkWidget* tile = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
  gtk_widget_add_css_class(tile, "quick-tile");
  GtkWidget* text = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
  gtk_widget_set_vexpand(text, TRUE);
  gtk_widget_set_valign(text, GTK_ALIGN_CENTER);
  gtk_box_append(GTK_BOX(tile), text);
  GtkWidget* caption = Label(std::string(QuickSettingContext(setting.key)), "caption");
  gtk_widget_add_css_class(caption, "dim-label");
  gtk_label_set_ellipsize(GTK_LABEL(caption), PANGO_ELLIPSIZE_END);
  gtk_label_set_max_width_chars(GTK_LABEL(caption), 10);
  gtk_box_append(GTK_BOX(text), caption);
  const std::string value = launcher->host.value(setting.key);
  GtkWidget* control = nullptr;
  if (setting.kind == SettingKind::kToggle) {
    GtkWidget* name = Label(std::string(setting.title), "heading");
    gtk_label_set_wrap(GTK_LABEL(name), TRUE);
    gtk_label_set_lines(GTK_LABEL(name), 2);
    gtk_label_set_ellipsize(GTK_LABEL(name), PANGO_ELLIPSIZE_END);
    gtk_label_set_max_width_chars(GTK_LABEL(name), 10);
    gtk_widget_set_tooltip_text(name, std::string(setting.title).c_str());
    gtk_widget_set_hexpand(name, TRUE);
    GtkWidget* line = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    gtk_box_append(GTK_BOX(line), name);
    gtk_box_append(GTK_BOX(text), line);
    control = gtk_switch_new();
    gtk_switch_set_active(GTK_SWITCH(control), SwitchOn(setting, value));
    gtk_widget_set_valign(control, GTK_ALIGN_CENTER);
    g_signal_connect(control, "notify::active", G_CALLBACK(OnQuickSwitch), launcher);
    gtk_box_append(GTK_BOX(line), control);
  } else {
    guint selected = 0;
    const std::vector<std::string> labels = ChoiceTexts(setting, value, &selected);
    std::vector<const char*> strings;
    for (const std::string& label : labels) strings.push_back(label.c_str());
    strings.push_back(nullptr);
    control = gtk_drop_down_new_from_strings(strings.data());
    // The button's text is cut short so four tiles fit a line; the list shows
    // each choice whole.
    GtkListItemFactory* button = ChoiceLabels(true);
    GtkListItemFactory* list = ChoiceLabels(false);
    gtk_drop_down_set_factory(GTK_DROP_DOWN(control), button);
    gtk_drop_down_set_list_factory(GTK_DROP_DOWN(control), list);
    g_object_unref(button);
    g_object_unref(list);
    gtk_drop_down_set_selected(GTK_DROP_DOWN(control), selected);
    gtk_widget_add_css_class(control, "quick-choice");
    gtk_widget_set_tooltip_text(control, std::string(setting.title).c_str());
    g_signal_connect(control, "notify::selected", G_CALLBACK(OnQuickChoice), launcher);
    gtk_box_append(GTK_BOX(text), control);
  }
  g_object_set_data(G_OBJECT(control), "tile", tile);
  g_object_set_data(G_OBJECT(control), "setting", const_cast<Setting*>(&setting));
  SetAccessibleLabel(control, std::string(setting.title));
  gtk_widget_set_sensitive(tile, launcher->host.active(setting.key));
  gtk_widget_set_hexpand(tile, TRUE);
  launcher->quick_controls.push_back(control);
  return tile;
}

// Sets a shown tile to the saved value. False when its dropdown's choices
// changed, which needs a new tile.
bool UpdateQuickTile(Launcher* launcher, GtkWidget* control, const Setting& setting) {
  const std::string value = launcher->host.value(setting.key);
  auto* tile = static_cast<GtkWidget*>(g_object_get_data(G_OBJECT(control), "tile"));
  gtk_widget_set_sensitive(tile, launcher->host.active(setting.key));
  if (setting.kind == SettingKind::kToggle) {
    gtk_switch_set_active(GTK_SWITCH(control), SwitchOn(setting, value));
    return true;
  }
  guint selected = 0;
  const std::vector<std::string> labels = ChoiceTexts(setting, value, &selected);
  GListModel* model = gtk_drop_down_get_model(GTK_DROP_DOWN(control));
  if (g_list_model_get_n_items(model) != labels.size()) return false;
  for (guint index = 0; index < labels.size(); ++index) {
    if (labels[index] != gtk_string_list_get_string(GTK_STRING_LIST(model), index)) {
      return false;
    }
  }
  gtk_drop_down_set_selected(GTK_DROP_DOWN(control), selected);
  return true;
}

std::vector<const Setting*> QuickInUse(Launcher* launcher) {
  const std::string saved = launcher->host.value(kQuickSettingsKey);
  return ChosenQuickSettings(
      QuickSettingsInUse(saved, std::getenv(kQuickSettingsVariable)));
}

void FillQuick(Launcher* launcher) {
  const std::vector<const Setting*> chosen = QuickInUse(launcher);
  // Updating in place keeps keyboard focus on the control just used.
  bool updated = chosen == launcher->quick_shown;
  for (std::size_t index = 0; updated && index < chosen.size(); ++index) {
    updated = UpdateQuickTile(launcher, launcher->quick_controls[index], *chosen[index]);
  }
  if (updated) return;
  RemoveChildren(launcher->quick);
  launcher->quick_controls.clear();
  launcher->quick_shown = chosen;
  for (const Setting* setting : chosen) {
    AddTile(launcher->quick, QuickTile(launcher, *setting));
  }
}

void ShowEdit(Launcher* launcher) {
  const bool shown = launcher->hovered || gtk_widget_has_focus(launcher->edit);
  gtk_widget_set_opacity(launcher->edit, shown ? 1 : 0);
}

void OnHeroEnter(GtkEventControllerMotion*, double, double, gpointer user_data) {
  auto* launcher = static_cast<Launcher*>(user_data);
  launcher->hovered = true;
  ShowEdit(launcher);
}

void OnHeroLeave(GtkEventControllerMotion*, gpointer user_data) {
  auto* launcher = static_cast<Launcher*>(user_data);
  launcher->hovered = false;
  ShowEdit(launcher);
}

void OnEditFocus(GtkEventControllerFocus*, gpointer user_data) {
  ShowEdit(static_cast<Launcher*>(user_data));
}

struct QuickPicker {
  Launcher* launcher = nullptr;
  std::vector<const Setting*> picked;
  std::vector<std::pair<const Setting*, GtkWidget*>> checks;
  GtkWidget* count = nullptr;
  GtkWidget* done = nullptr;
  bool filling = false;
};

void ShowPicked(QuickPicker* picker) {
  picker->filling = true;
  const bool full = picker->picked.size() >= kQuickSettingsMax;
  for (const auto& [setting, check] : picker->checks) {
    const bool on = std::find(picker->picked.begin(), picker->picked.end(),
                              setting) != picker->picked.end();
    gtk_check_button_set_active(GTK_CHECK_BUTTON(check), on);
    gtk_widget_set_sensitive(gtk_widget_get_parent(gtk_widget_get_parent(check)),
                             on || !full);
  }
  const std::string count = std::to_string(picker->picked.size()) + " of " +
                            std::to_string(kQuickSettingsMax) + " chosen";
  gtk_label_set_text(GTK_LABEL(picker->count), count.c_str());
  gtk_widget_set_sensitive(picker->done, !picker->picked.empty());
  picker->filling = false;
}

void OnPickToggled(GtkCheckButton* check, gpointer user_data) {
  auto* picker = static_cast<QuickPicker*>(user_data);
  if (picker->filling) return;
  const Setting* setting = SettingOf(check);
  auto found = std::find(picker->picked.begin(), picker->picked.end(), setting);
  if (gtk_check_button_get_active(check)) {
    if (found == picker->picked.end() &&
        picker->picked.size() < kQuickSettingsMax) {
      picker->picked.push_back(setting);
    }
  } else if (found != picker->picked.end()) {
    picker->picked.erase(found);
  }
  ShowPicked(picker);
}

void OnPickReset(GtkButton*, gpointer user_data) {
  auto* picker = static_cast<QuickPicker*>(user_data);
  picker->picked = ChosenQuickSettings("");
  ShowPicked(picker);
}

void OnPickCancel(GtkButton* button, gpointer) {
  adw_dialog_close(ADW_DIALOG(gtk_widget_get_ancestor(GTK_WIDGET(button),
                                                      ADW_TYPE_DIALOG)));
}

void OnPickDone(GtkButton* button, gpointer user_data) {
  auto* picker = static_cast<QuickPicker*>(user_data);
  const std::string saved = FormatQuickSettings(picker->picked);
  // The defaults are left unset, so a later release can change them.
  picker->launcher->host.save(
      kQuickSettingsKey,
      saved == FormatQuickSettings(ChosenQuickSettings("")) ? "" : saved);
  // Tiles set from saved values must not save them again.
  picker->launcher->filling = true;
  FillQuick(picker->launcher);
  picker->launcher->filling = false;
  OnPickCancel(button, nullptr);
}

void OnEditClicked(GtkButton* button, gpointer user_data) {
  auto* launcher = static_cast<Launcher*>(user_data);
  auto* picker = new QuickPicker;
  picker->launcher = launcher;
  picker->picked = QuickInUse(launcher);

  AdwDialog* dialog = adw_dialog_new();
  adw_dialog_set_title(dialog, "Quick settings");
  adw_dialog_set_content_width(dialog, 460);
  adw_dialog_set_content_height(dialog, 620);
  g_object_set_data_full(G_OBJECT(dialog), "picker", picker,
                         [](gpointer data) { delete static_cast<QuickPicker*>(data); });

  GtkWidget* header = adw_header_bar_new();
  adw_header_bar_set_show_end_title_buttons(ADW_HEADER_BAR(header), FALSE);
  adw_header_bar_set_show_start_title_buttons(ADW_HEADER_BAR(header), FALSE);
  GtkWidget* cancel = gtk_button_new_with_label("Cancel");
  g_signal_connect(cancel, "clicked", G_CALLBACK(OnPickCancel), nullptr);
  adw_header_bar_pack_start(ADW_HEADER_BAR(header), cancel);
  picker->done = gtk_button_new_with_label("Done");
  gtk_widget_add_css_class(picker->done, "suggested-action");
  g_signal_connect(picker->done, "clicked", G_CALLBACK(OnPickDone), picker);
  adw_header_bar_pack_end(ADW_HEADER_BAR(header), picker->done);

  GtkWidget* body = gtk_box_new(GTK_ORIENTATION_VERTICAL, 18);
  gtk_widget_set_margin_top(body, 6);
  gtk_widget_set_margin_bottom(body, 18);
  gtk_widget_set_margin_start(body, 18);
  gtk_widget_set_margin_end(body, 18);
  GtkWidget* intro = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
  GtkWidget* hint =
      Label("Pick up to " + std::to_string(kQuickSettingsMax) + " to show on Home.");
  gtk_widget_add_css_class(hint, "dim-label");
  gtk_widget_set_hexpand(hint, TRUE);
  picker->count = Label("", "caption-heading");
  GtkWidget* reset = gtk_button_new_with_label("Reset");
  gtk_widget_add_css_class(reset, "flat");
  gtk_widget_set_tooltip_text(reset, "Go back to the default four");
  g_signal_connect(reset, "clicked", G_CALLBACK(OnPickReset), picker);
  gtk_box_append(GTK_BOX(intro), hint);
  gtk_box_append(GTK_BOX(intro), picker->count);
  gtk_box_append(GTK_BOX(intro), reset);
  gtk_box_append(GTK_BOX(body), intro);

  GtkWidget* group = nullptr;
  std::string_view group_title;
  for (const QuickSettingCandidate& candidate : QuickSettingCandidates()) {
    if (group == nullptr || candidate.page_title != group_title) {
      group = adw_preferences_group_new();
      group_title = candidate.page_title;
      adw_preferences_group_set_title(ADW_PREFERENCES_GROUP(group),
                                      std::string(group_title).c_str());
      gtk_box_append(GTK_BOX(body), group);
    }
    GtkWidget* row = adw_action_row_new();
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(row),
                                  std::string(candidate.setting->title).c_str());
    adw_preferences_row_set_use_markup(ADW_PREFERENCES_ROW(row), FALSE);
    adw_action_row_set_subtitle(ADW_ACTION_ROW(row),
                                std::string(candidate.context).c_str());
    GtkWidget* check = gtk_check_button_new();
    gtk_widget_set_valign(check, GTK_ALIGN_CENTER);
    g_object_set_data(G_OBJECT(check), "setting",
                      const_cast<Setting*>(candidate.setting));
    g_signal_connect(check, "toggled", G_CALLBACK(OnPickToggled), picker);
    adw_action_row_add_prefix(ADW_ACTION_ROW(row), check);
    adw_action_row_set_activatable_widget(ADW_ACTION_ROW(row), check);
    adw_preferences_group_add(ADW_PREFERENCES_GROUP(group), row);
    picker->checks.emplace_back(candidate.setting, check);
  }

  GtkWidget* scrolled = gtk_scrolled_window_new();
  gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scrolled), GTK_POLICY_NEVER,
                                 GTK_POLICY_AUTOMATIC);
  gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scrolled), body);
  GtkWidget* toolbar = adw_toolbar_view_new();
  adw_toolbar_view_add_top_bar(ADW_TOOLBAR_VIEW(toolbar), header);
  adw_toolbar_view_set_content(ADW_TOOLBAR_VIEW(toolbar), scrolled);
  adw_dialog_set_child(dialog, toolbar);
  ShowPicked(picker);
  adw_dialog_present(dialog, GTK_WIDGET(button));
}

// Home's night scene. Points are fractions of the banner; a hill line's y is
// a fraction of its band at the bottom.
struct ScenePoint {
  double x;
  double y;
};
constexpr ScenePoint kStars[] = {
    {0.06, 0.36}, {0.12, 0.13}, {0.19, 0.42}, {0.27, 0.22}, {0.34, 0.08},
    {0.41, 0.30}, {0.47, 0.15}, {0.55, 0.38}, {0.60, 0.10}, {0.71, 0.26},
    {0.77, 0.07}, {0.83, 0.34}, {0.89, 0.18}, {0.95, 0.40}, {0.98, 0.09}};
constexpr ScenePoint kFarHills[] = {
    {0, 0.58},    {0.08, 0.46}, {0.17, 0.54}, {0.28, 0.34}, {0.40, 0.50}, {0.50, 0.41},
    {0.61, 0.56}, {0.72, 0.30}, {0.83, 0.47}, {0.92, 0.38}, {1, 0.46}};
constexpr ScenePoint kNearHills[] = {
    {0, 0.52},    {0.11, 0.40}, {0.23, 0.56}, {0.37, 0.36}, {0.51, 0.52},
    {0.65, 0.40}, {0.79, 0.56}, {0.91, 0.44}, {1, 0.50}};

void SetRgb(cairo_t* cr, unsigned rgb) {
  cairo_set_source_rgb(cr, ((rgb >> 16) & 0xff) / 255.0, ((rgb >> 8) & 0xff) / 255.0,
                       (rgb & 0xff) / 255.0);
}

// `band` is the hills' height in pixels, so a taller banner adds sky, not hill.
template <std::size_t N>
void FillHills(cairo_t* cr, int width, int height, double band,
               const ScenePoint (&line)[N], unsigned rgb) {
  const double top = height - band;
  cairo_move_to(cr, 0, height);
  for (const ScenePoint& point : line) {
    cairo_line_to(cr, point.x * width, top + point.y * band);
  }
  cairo_line_to(cr, width, height);
  cairo_close_path(cr);
  SetRgb(cr, rgb);
  cairo_fill(cr);
}

void DrawScene(GtkDrawingArea*, cairo_t* cr, int width, int height, gpointer) {
  const auto started = std::chrono::steady_clock::now();
  cairo_pattern_t* sky = cairo_pattern_create_linear(0, 0, 0, height);
  for (const auto& [at, rgb] : {std::pair<double, unsigned>{0, 0x16151e},
                                {0.38, 0x1b1927},
                                {0.66, 0x2a2340},
                                {0.86, 0x45364f},
                                {1, 0x33293d}}) {
    cairo_pattern_add_color_stop_rgb(sky, at, ((rgb >> 16) & 0xff) / 255.0,
                                     ((rgb >> 8) & 0xff) / 255.0, (rgb & 0xff) / 255.0);
  }
  cairo_set_source(cr, sky);
  cairo_paint(cr);
  cairo_pattern_destroy(sky);

  cairo_set_source_rgba(cr, 1, 1, 1, 0.5);
  for (const ScenePoint& star : kStars) {
    cairo_arc(cr, star.x * width, star.y * height, 1, 0, 2 * M_PI);
    cairo_fill(cr);
  }

  // A crescent: the moon with an offset disc cut out of it. It sits in the
  // header bar's band, clear of the words and the status at any width.
  const double moon_x = width * 0.58;
  const double moon_y = 38;
  const double radius = 18;
  cairo_push_group(cr);
  cairo_set_source_rgb(cr, 0.92, 0.9, 0.97);
  cairo_arc(cr, moon_x, moon_y, radius, 0, 2 * M_PI);
  cairo_fill(cr);
  cairo_set_operator(cr, CAIRO_OPERATOR_CLEAR);
  cairo_arc(cr, moon_x + radius * 0.52, moon_y - radius * 0.28, radius, 0, 2 * M_PI);
  cairo_fill(cr);
  cairo_pop_group_to_source(cr);
  cairo_paint_with_alpha(cr, 0.5);

  FillHills(cr, width, height, 134, kFarHills, 0x282236);
  FillHills(cr, width, height, 88, kNearHills, 0x18151f);

  static bool logged = false;
  if (!logged) {
    logged = true;
    const auto elapsed = std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::steady_clock::now() - started);
    std::cerr << "  [launcher] drew Home's scene at " << width << 'x' << height << " in "
              << elapsed.count() / 1000.0 << " ms\n";
  }
}

// The banner's background layers, faded out toward the bottom and drawn at
// the window's opacity as one group. Fading to clear rather than to the page's
// colour lets the banner meet a see-through page without a seam.
struct NightcapBackdrop {
  GtkWidget parent;
  double opacity;
};
struct NightcapBackdropClass {
  GtkWidgetClass parent_class;
};
G_DEFINE_TYPE(NightcapBackdrop, nightcap_backdrop, GTK_TYPE_WIDGET)

void nightcap_backdrop_init(NightcapBackdrop* self) { self->opacity = 1; }

void BackdropDispose(GObject* object) {
  while (GtkWidget* child = gtk_widget_get_first_child(GTK_WIDGET(object))) {
    gtk_widget_unparent(child);
  }
  G_OBJECT_CLASS(nightcap_backdrop_parent_class)->dispose(object);
}

void BackdropSnapshot(GtkWidget* widget, GtkSnapshot* snapshot) {
  const float width = static_cast<float>(gtk_widget_get_width(widget));
  const float height = static_cast<float>(gtk_widget_get_height(widget));
  gtk_snapshot_push_opacity(snapshot,
                            reinterpret_cast<NightcapBackdrop*>(widget)->opacity);
  gtk_snapshot_push_mask(snapshot, GSK_MASK_MODE_ALPHA);
  const graphene_rect_t bounds = GRAPHENE_RECT_INIT(0, 0, width, height);
  const graphene_point_t top = GRAPHENE_POINT_INIT(0, 0);
  const graphene_point_t bottom = GRAPHENE_POINT_INIT(0, height);
  const GskColorStop fade[] = {{0, {1, 1, 1, 1}}, {0.45f, {1, 1, 1, 1}}, {1, {1, 1, 1, 0}}};
  gtk_snapshot_append_linear_gradient(snapshot, &bounds, &top, &bottom, fade, 3);
  gtk_snapshot_pop(snapshot);
  for (GtkWidget* child = gtk_widget_get_first_child(widget); child != nullptr;
       child = gtk_widget_get_next_sibling(child)) {
    gtk_widget_snapshot_child(widget, child, snapshot);
  }
  gtk_snapshot_pop(snapshot);
  gtk_snapshot_pop(snapshot);
}

void nightcap_backdrop_class_init(NightcapBackdropClass* klass) {
  G_OBJECT_CLASS(klass)->dispose = BackdropDispose;
  GTK_WIDGET_CLASS(klass)->snapshot = BackdropSnapshot;
  gtk_widget_class_set_layout_manager_type(GTK_WIDGET_CLASS(klass), GTK_TYPE_BIN_LAYOUT);
}

void ShowBackground(GtkWidget* banner, HomeBackground kind) {
  const auto layer = [banner](const char* name) {
    return static_cast<GtkWidget*>(g_object_get_data(G_OBJECT(banner), name));
  };
  gtk_widget_set_visible(layer("scene"), kind == HomeBackground::kNightcap);
  gtk_widget_set_visible(layer("fill"), kind == HomeBackground::kOff);
  gtk_widget_set_visible(layer("picture"), kind == HomeBackground::kCustom);
  gtk_widget_set_visible(layer("shade"), kind == HomeBackground::kCustom);
}

std::string FileName(const char* path) {
  gchar* name = g_path_get_basename(path);
  std::string shown = name;
  g_free(name);
  return shown;
}

// Decodes the picture already scaled to fit kBannerPictureWidth x
// kBannerPictureHeight, so a large photo costs no more than a small one.
void LoadPicture(GTask* task, gpointer, gpointer data, GCancellable*) {
  const auto* path = static_cast<const char*>(data);
  const auto started = std::chrono::steady_clock::now();
  GError* error = nullptr;
  GdkPixbuf* pixbuf = gdk_pixbuf_new_from_file_at_scale(path, kBannerPictureWidth,
                                                        kBannerPictureHeight, TRUE, &error);
  if (pixbuf == nullptr) {
    g_task_return_error(task, error);
    return;
  }
  const int width = gdk_pixbuf_get_width(pixbuf);
  const int height = gdk_pixbuf_get_height(pixbuf);
  GBytes* pixels = gdk_pixbuf_read_pixel_bytes(pixbuf);
  GdkTexture* texture = gdk_memory_texture_new(
      width, height,
      gdk_pixbuf_get_has_alpha(pixbuf) ? GDK_MEMORY_R8G8B8A8 : GDK_MEMORY_R8G8B8, pixels,
      static_cast<gsize>(gdk_pixbuf_get_rowstride(pixbuf)));
  g_bytes_unref(pixels);
  g_object_unref(pixbuf);
  const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
      std::chrono::steady_clock::now() - started);
  std::cerr << "  [launcher] loaded Home's picture " << FileName(path) << " at " << width
            << 'x' << height << " in " << elapsed.count() << " ms\n";
  g_task_return_pointer(task, texture, g_object_unref);
}

void OnPictureLoaded(GObject* source, GAsyncResult* result, gpointer) {
  GtkWidget* picture = GTK_WIDGET(source);
  const auto* path = static_cast<const char*>(g_task_get_task_data(G_TASK(result)));
  GError* error = nullptr;
  auto* texture =
      static_cast<GdkTexture*>(g_task_propagate_pointer(G_TASK(result), &error));
  // Every load, of a new path or a changed file, takes the next number; a
  // slower earlier one must not land over it.
  if (g_object_get_data(G_OBJECT(picture), "load") !=
      g_object_get_data(G_OBJECT(result), "load")) {
    if (texture != nullptr) g_object_unref(texture);
    g_clear_error(&error);
    return;
  }
  if (texture == nullptr) {
    std::cerr << "  [launcher] Home's picture " << FileName(path) << ": "
              << (error != nullptr ? error->message : "unreadable") << "; showing Off\n";
    g_clear_error(&error);
    // The task keeps the picture alive, not the banner: a closed window
    // unparents both.
    GtkWidget* backdrop = gtk_widget_get_parent(picture);
    GtkWidget* banner = backdrop != nullptr ? gtk_widget_get_parent(backdrop) : nullptr;
    if (banner == nullptr) return;
    g_object_set_data(G_OBJECT(banner), "picture-failed", GINT_TO_POINTER(1));
    ShowBackground(banner, HomeBackground::kOff);
    return;
  }
  gtk_picture_set_paintable(GTK_PICTURE(picture), GDK_PAINTABLE(texture));
  g_object_unref(texture);
}

void FillBackground(Launcher* launcher) {
  const HomeBackgroundChoice choice = HomeBackgroundInUse(
      launcher->host.value(kHomeBackgroundKey), std::getenv(kHomeBackgroundVariable),
      launcher->host.value(kHomeBackgroundImageKey),
      std::getenv(kHomeBackgroundImageVariable));
  GtkWidget* banner = launcher->banner;
  std::error_code time_error;
  const std::filesystem::file_time_type picture_time =
      choice.kind == HomeBackground::kCustom
          ? std::filesystem::last_write_time(choice.image, time_error)
          : std::filesystem::file_time_type();
  if (choice.kind == HomeBackground::kCustom &&
      (choice.image != launcher->picture_path || picture_time != launcher->picture_time)) {
    launcher->picture_path = choice.image;
    launcher->picture_time = picture_time;
    g_object_set_data(G_OBJECT(banner), "picture-failed", nullptr);
    gtk_picture_set_paintable(GTK_PICTURE(launcher->picture), nullptr);
    const gpointer load = GUINT_TO_POINTER(
        GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(launcher->picture), "load")) + 1);
    g_object_set_data(G_OBJECT(launcher->picture), "load", load);
    GTask* task = g_task_new(launcher->picture, nullptr, OnPictureLoaded, nullptr);
    g_task_set_task_data(task, g_strdup(choice.image.c_str()), g_free);
    g_object_set_data(G_OBJECT(task), "load", load);
    g_task_run_in_thread(task, LoadPicture);
    g_object_unref(task);
  }
  auto* backdrop = reinterpret_cast<NightcapBackdrop*>(launcher->backdrop);
  const double opacity = WindowOpacityInUse(launcher->host.value(kWindowOpacityKey),
                                            std::getenv(kWindowOpacityVariable)) /
                         100.0;
  if (backdrop->opacity != opacity) {
    backdrop->opacity = opacity;
    gtk_widget_queue_draw(launcher->backdrop);
  }
  const bool failed = g_object_get_data(G_OBJECT(banner), "picture-failed") != nullptr;
  ShowBackground(banner, choice.kind == HomeBackground::kCustom && failed
                             ? HomeBackground::kOff
                             : choice.kind);
}

void FillStatus(Launcher* launcher) {
  const bool ready = !launcher->host.roblox_version.empty();
  const std::string text =
      HomeStatusText(launcher->game_starting, launcher->game_running,
                     launcher->host.roblox_version, launcher->host.roblox_download_bytes);
  gtk_label_set_text(GTK_LABEL(launcher->status_title), text.c_str());
  gtk_widget_remove_css_class(launcher->status_dot, ready ? "warn" : "ok");
  gtk_widget_add_css_class(launcher->status_dot, ready ? "ok" : "warn");
}

GtkWidget* ShelfEmpty() {
  GtkWidget* empty = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
  gtk_widget_add_css_class(empty, "shelf-empty");
  GtkWidget* icon = gtk_image_new_from_icon_name("nightcap-history-symbolic");
  gtk_image_set_pixel_size(GTK_IMAGE(icon), 40);
  gtk_widget_add_css_class(icon, "dim-label");
  gtk_widget_set_margin_bottom(icon, 6);
  GtkWidget* title = Label("No servers yet", "heading");
  GtkWidget* hint = Label("Servers you join show up here, so you can go back to them.");
  gtk_widget_add_css_class(hint, "dim-label");
  gtk_label_set_wrap(GTK_LABEL(hint), TRUE);
  gtk_label_set_justify(GTK_LABEL(hint), GTK_JUSTIFY_CENTER);
  for (GtkWidget* part : {icon, title, hint}) {
    gtk_widget_set_halign(part, GTK_ALIGN_CENTER);
    gtk_box_append(GTK_BOX(empty), part);
  }
  return empty;
}

void FillShelf(Launcher* launcher) {
  RemoveChildren(launcher->shelf);
  launcher->shelf_views.clear();
  const std::vector<PastServer> history =
      nightcap::session::ReadServerHistory(launcher->host.servers_file);
  LoadPlaces(launcher, history);
  const std::vector<PastServer> recent = RecentServers(history, kShelfSize);
  gtk_widget_set_visible(launcher->shelf_empty, recent.empty());
  gtk_widget_set_visible(launcher->shelf, !recent.empty());
  const std::time_t now = std::time(nullptr);
  for (const PastServer& listed : recent) {
    const PastServer server = Shown(launcher, listed);
    GtkWidget* card = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    AddTile(launcher->shelf, card);
    GtkWidget* overlay = gtk_overlay_new();
    GtkWidget* art = ServerArt(launcher, server, true);
    gtk_overlay_set_child(GTK_OVERLAY(overlay), art);
    GtkWidget* badge = Label(ServerKind(server), "server-badge");
    gtk_widget_set_halign(badge, GTK_ALIGN_START);
    gtk_widget_set_valign(badge, GTK_ALIGN_END);
    gtk_widget_set_margin_start(badge, 8);
    gtk_widget_set_margin_bottom(badge, 8);
    gtk_overlay_add_overlay(GTK_OVERLAY(overlay), badge);
    gtk_box_append(GTK_BOX(card), overlay);

    GtkWidget* row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    GtkWidget* text = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    gtk_widget_set_hexpand(text, TRUE);
    GtkWidget* name = Label(ServerName(server), "heading");
    gtk_label_set_ellipsize(GTK_LABEL(name), PANGO_ELLIPSIZE_END);
    gtk_label_set_max_width_chars(GTK_LABEL(name), 10);
    gtk_widget_set_tooltip_text(name, ServerName(server).c_str());
    GtkWidget* when = Label(PlayedAgo(server.last_played, now), "caption");
    gtk_widget_add_css_class(when, "dim-label");
    // Three cards a line at any width, so neither label may set the minimum.
    gtk_label_set_ellipsize(GTK_LABEL(when), PANGO_ELLIPSIZE_END);
    gtk_label_set_max_width_chars(GTK_LABEL(when), 10);
    gtk_box_append(GTK_BOX(text), name);
    gtk_box_append(GTK_BOX(text), when);
    gtk_box_append(GTK_BOX(row), text);
    GtkWidget* rejoin = RejoinButton(launcher, server, true);
    gtk_box_append(GTK_BOX(row), rejoin);
    gtk_box_append(GTK_BOX(card), row);
    ClickCardToRejoin(card, rejoin);
    launcher->shelf_views.push_back({listed, art, overlay, name, true,
                                     launcher->icons[server.place_id] != nullptr,
                                     ServerName(server)});
  }
}

void FillSkip(Launcher* launcher) {
  gtk_switch_set_active(GTK_SWITCH(launcher->skip),
                        launcher->host.value(kOpenGameDirectlyKey) == "true");
}

void FillHome(Launcher* launcher) {
  launcher->filling = true;
  FillStatus(launcher);
  FillBackground(launcher);
  FillQuick(launcher);
  FillShelf(launcher);
  FillSkip(launcher);
  launcher->filling = false;
}

void StartPlaceLookups(Launcher* launcher);

void OnHomeMapped(GtkWidget*, gpointer user_data) {
  auto* launcher = static_cast<Launcher*>(user_data);
  FillHome(launcher);
  StartPlaceLookups(launcher);
}

void OnAllServers(GtkButton*, gpointer user_data) {
  static_cast<Launcher*>(user_data)->host.open_page("servers");
}

// The page's width and margins, the same on every launcher and settings page.
GtkWidget* Clamped(GtkWidget* content) {
  gtk_widget_add_css_class(content, "launcher-page");
  gtk_widget_set_margin_top(content, kPageMarginTop);
  gtk_widget_set_margin_bottom(content, kPageMarginTop);
  gtk_widget_set_margin_start(content, kPageMargin);
  gtk_widget_set_margin_end(content, kPageMargin);
  GtkWidget* clamp = adw_clamp_new();
  adw_clamp_set_maximum_size(ADW_CLAMP(clamp), kPageMaxWidth);
  adw_clamp_set_tightening_threshold(ADW_CLAMP(clamp), kPageMaxWidth);
  adw_clamp_set_child(ADW_CLAMP(clamp), content);
  return clamp;
}

GtkWidget* Scrolled(GtkWidget* child) {
  GtkWidget* scrolled = gtk_scrolled_window_new();
  gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scrolled), GTK_POLICY_NEVER,
                                 GTK_POLICY_AUTOMATIC);
  gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scrolled), child);
  return scrolled;
}

// Full width and under the window's header bar, which Home makes clear. Its
// words line up with the page below it.
GtkWidget* BuildBanner(Launcher* launcher) {
  GtkWidget* banner = gtk_overlay_new();
  launcher->banner = banner;
  gtk_widget_add_css_class(banner, "home-banner");
  gtk_widget_set_overflow(banner, GTK_OVERFLOW_HIDDEN);
  launcher->backdrop = GTK_WIDGET(g_object_new(nightcap_backdrop_get_type(), nullptr));
  gtk_widget_set_can_target(launcher->backdrop, FALSE);
  gtk_overlay_set_child(GTK_OVERLAY(banner), launcher->backdrop);

  launcher->scene = gtk_drawing_area_new();
  gtk_drawing_area_set_draw_func(GTK_DRAWING_AREA(launcher->scene), DrawScene, nullptr,
                                 nullptr);
  GtkWidget* fill = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
  gtk_widget_add_css_class(fill, "home-banner-fill");
  launcher->picture = gtk_picture_new();
  gtk_picture_set_content_fit(GTK_PICTURE(launcher->picture), GTK_CONTENT_FIT_COVER);
  gtk_picture_set_can_shrink(GTK_PICTURE(launcher->picture), TRUE);
  // Darker on the left, where the words are, whatever the picture.
  GtkWidget* shade = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
  gtk_widget_add_css_class(shade, "home-banner-shade");
  for (GtkWidget* layer : {launcher->scene, fill, launcher->picture, shade}) {
    gtk_widget_set_parent(layer, launcher->backdrop);
  }
  g_object_set_data(G_OBJECT(banner), "scene", launcher->scene);
  g_object_set_data(G_OBJECT(banner), "fill", fill);
  g_object_set_data(G_OBJECT(banner), "picture", launcher->picture);
  g_object_set_data(G_OBJECT(banner), "shade", shade);

  GtkWidget* content = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
  gtk_widget_set_margin_start(content, kPageMargin);
  gtk_widget_set_margin_end(content, kPageMargin);
  gtk_widget_set_margin_bottom(content, 16);
  GtkWidget* top = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 14);
  gtk_widget_add_css_class(top, "home-top");
  // A taller banner opens sky above the words; they stay by the strip.
  gtk_widget_set_vexpand(top, TRUE);
  gtk_widget_set_valign(top, GTK_ALIGN_END);
  if (GtkWidget* logo = launcher->host.logo ? launcher->host.logo(52) : nullptr) {
    gtk_widget_set_valign(logo, GTK_ALIGN_CENTER);
    gtk_box_append(GTK_BOX(top), logo);
  }
  GtkWidget* words = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
  gtk_widget_set_hexpand(words, TRUE);
  gtk_widget_set_valign(words, GTK_ALIGN_CENTER);
  GtkWidget* name = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
  gtk_box_append(GTK_BOX(name), Label("Nightcap", "home-wordmark"));
  launcher->version_slot = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
  gtk_widget_set_valign(launcher->version_slot, GTK_ALIGN_CENTER);
  gtk_box_append(GTK_BOX(name), launcher->version_slot);
  gtk_box_append(GTK_BOX(words), name);
  GtkWidget* tagline = Label("Roblox, running natively on Linux", "home-tagline");
  gtk_label_set_ellipsize(GTK_LABEL(tagline), PANGO_ELLIPSIZE_END);
  gtk_box_append(GTK_BOX(words), tagline);
  gtk_box_append(GTK_BOX(top), words);
  GtkWidget* status = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
  gtk_widget_add_css_class(status, "home-status");
  gtk_widget_set_valign(status, GTK_ALIGN_CENTER);
  launcher->status_dot = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
  gtk_widget_add_css_class(launcher->status_dot, "status-dot");
  gtk_widget_set_valign(launcher->status_dot, GTK_ALIGN_CENTER);
  launcher->status_title = Label("");
  gtk_label_set_ellipsize(GTK_LABEL(launcher->status_title), PANGO_ELLIPSIZE_END);
  gtk_box_append(GTK_BOX(status), launcher->status_dot);
  gtk_box_append(GTK_BOX(status), launcher->status_title);
  gtk_box_append(GTK_BOX(top), status);
  gtk_box_append(GTK_BOX(content), top);

  GtkWidget* quick_header = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
  GtkWidget* quick_title = Label("QUICK SETTINGS", "caption-heading");
  gtk_widget_add_css_class(quick_title, "accent");
  gtk_widget_set_hexpand(quick_title, TRUE);
  gtk_widget_set_valign(quick_title, GTK_ALIGN_CENTER);
  launcher->edit = gtk_button_new();
  GtkWidget* edit_content = adw_button_content_new();
  adw_button_content_set_icon_name(ADW_BUTTON_CONTENT(edit_content),
                                   "nightcap-edit-symbolic");
  adw_button_content_set_label(ADW_BUTTON_CONTENT(edit_content), "Edit");
  gtk_button_set_child(GTK_BUTTON(launcher->edit), edit_content);
  gtk_widget_add_css_class(launcher->edit, "flat");
  gtk_widget_add_css_class(launcher->edit, "quick-edit");
  gtk_widget_set_tooltip_text(launcher->edit, "Choose the quick settings");
  gtk_widget_set_opacity(launcher->edit, 0);
  g_signal_connect(launcher->edit, "clicked", G_CALLBACK(OnEditClicked), launcher);
  GtkEventController* focus = gtk_event_controller_focus_new();
  g_signal_connect(focus, "enter", G_CALLBACK(OnEditFocus), launcher);
  g_signal_connect(focus, "leave", G_CALLBACK(OnEditFocus), launcher);
  gtk_widget_add_controller(launcher->edit, focus);
  gtk_box_append(GTK_BOX(quick_header), quick_title);
  gtk_box_append(GTK_BOX(quick_header), launcher->edit);
  gtk_widget_set_margin_top(quick_header, 36);
  gtk_widget_set_margin_bottom(quick_header, 6);
  gtk_box_append(GTK_BOX(content), quick_header);

  // Cells 1 px apart over the strip's lighter fill, which shows as dividers.
  launcher->quick = TileRow(1);
  gtk_widget_add_css_class(launcher->quick, "quick-strip");
  gtk_widget_set_overflow(launcher->quick, GTK_OVERFLOW_HIDDEN);
  gtk_box_append(GTK_BOX(content), launcher->quick);
  GtkEventController* motion = gtk_event_controller_motion_new();
  g_signal_connect(motion, "enter", G_CALLBACK(OnHeroEnter), launcher);
  g_signal_connect(motion, "leave", G_CALLBACK(OnHeroLeave), launcher);
  gtk_widget_add_controller(banner, motion);

  GtkWidget* clamp = adw_clamp_new();
  adw_clamp_set_maximum_size(ADW_CLAMP(clamp), kPageMaxWidth);
  adw_clamp_set_tightening_threshold(ADW_CLAMP(clamp), kPageMaxWidth);
  adw_clamp_set_child(ADW_CLAMP(clamp), content);
  gtk_overlay_add_overlay(GTK_OVERLAY(banner), clamp);
  gtk_overlay_set_measure_overlay(GTK_OVERLAY(banner), clamp, TRUE);
  return banner;
}

GtkWidget* BuildHome(Launcher* launcher) {
  GtkWidget* page = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
  // In a tall window the banner and the space under the shelf share the
  // extra height equally.
  GtkWidget* banner = BuildBanner(launcher);
  gtk_widget_set_vexpand(banner, TRUE);
  gtk_box_append(GTK_BOX(page), banner);
  GtkWidget* content = gtk_box_new(GTK_ORIENTATION_VERTICAL, 24);

  GtkWidget* shelf_header = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
  GtkWidget* shelf_title = Label("Jump back in", "heading");
  gtk_widget_set_hexpand(shelf_title, TRUE);
  GtkWidget* all = gtk_button_new_with_label("All servers");
  gtk_widget_add_css_class(all, "flat");
  g_signal_connect(all, "clicked", G_CALLBACK(OnAllServers), launcher);
  gtk_box_append(GTK_BOX(shelf_header), shelf_title);
  gtk_box_append(GTK_BOX(shelf_header), all);
  GtkWidget* shelf_section = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
  gtk_box_append(GTK_BOX(shelf_section), shelf_header);
  launcher->shelf = TileRow(14);
  gtk_flow_box_set_min_children_per_line(GTK_FLOW_BOX(launcher->shelf), kShelfSize);
  gtk_flow_box_set_max_children_per_line(GTK_FLOW_BOX(launcher->shelf), kShelfSize);
  gtk_box_append(GTK_BOX(shelf_section), launcher->shelf);
  launcher->shelf_empty = ShelfEmpty();
  gtk_box_append(GTK_BOX(shelf_section), launcher->shelf_empty);
  gtk_box_append(GTK_BOX(content), shelf_section);
  // The banner already spaces the shelf from what is above it.
  GtkWidget* clamp = Clamped(content);
  gtk_widget_set_margin_top(content, 8);
  gtk_box_append(GTK_BOX(page), clamp);
  GtkWidget* below = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
  gtk_widget_set_vexpand(below, TRUE);
  gtk_box_append(GTK_BOX(page), below);

  GtkWidget* scrolled = Scrolled(page);
  g_signal_connect(scrolled, "map", G_CALLBACK(OnHomeMapped), launcher);
  return scrolled;
}

void FillServers(Launcher* launcher);

void OnClearResponse(AdwAlertDialog*, const char* response, gpointer user_data) {
  if (g_strcmp0(response, "clear") != 0) return;
  auto* launcher = static_cast<Launcher*>(user_data);
  std::string error;
  if (!nightcap::session::UpdateServerHistory(
          launcher->host.servers_file,
          [](nightcap::session::ServerList& list) { list.clear(); }, &error)) {
    launcher->host.toast(error.empty() ? "Could not clear the history" : error);
    return;
  }
  FillServers(launcher);
  launcher->host.toast("Cleared the server history");
}

void OnClearClicked(GtkButton* button, gpointer user_data) {
  AdwDialog* question = NewAlertDialog(
      "Clear server history?",
      "Nightcap forgets every server in the list, with the codes of private "
      "servers.",
      "cancel", "Cancel", "clear", "Clear", ADW_RESPONSE_DESTRUCTIVE, "cancel");
  g_signal_connect(question, "response", G_CALLBACK(OnClearResponse), user_data);
  adw_dialog_present(question, GTK_WIDGET(button));
}

// A Servers row's menu, owned by its button.
struct RowMenu {
  Launcher* launcher = nullptr;
  PastServer server;
  // Empty when others can't join this server.
  std::string link;
  GtkWidget* button = nullptr;
  // Null where that shortcut can't be offered.
  GtkWidget* desktop = nullptr;
  GtkWidget* applications = nullptr;
};

void OnRowMenuShown(GtkWidget*, gpointer user_data) {
  const auto* menu = static_cast<const RowMenu*>(user_data);
  const GameShortcutPlaces& places = menu->launcher->host.shortcuts;
  const auto label = [menu](GtkWidget* item, const std::filesystem::path& folder,
                            const std::string& where) {
    if (item == nullptr) return;
    const bool had = HasGameShortcut(folder, menu->server.place_id);
    gtk_button_set_label(GTK_BUTTON(item),
                         ((had ? "Remove from " : "Add to ") + where).c_str());
    gtk_widget_set_halign(gtk_button_get_child(GTK_BUTTON(item)), GTK_ALIGN_START);
  };
  label(menu->desktop, places.desktop, "desktop");
  label(menu->applications, places.applications, "app menu");
}

void OnCopyLink(GtkButton*, gpointer user_data) {
  const auto* menu = static_cast<const RowMenu*>(user_data);
  gtk_menu_button_popdown(GTK_MENU_BUTTON(menu->button));
  gdk_clipboard_set_text(gtk_widget_get_clipboard(menu->button), menu->link.c_str());
  menu->launcher->host.toast("Copied the server link");
}

void ToggleShortcut(const RowMenu* menu, const std::filesystem::path& folder,
                    const std::string& where) {
  gtk_menu_button_popdown(GTK_MENU_BUTTON(menu->button));
  Launcher* launcher = menu->launcher;
  const std::int64_t place = menu->server.place_id;
  const PastServer server = Shown(launcher, menu->server);
  const std::string name = ServerName(server);
  const bool had = HasGameShortcut(folder, place);
  const auto cached = launcher->places.find(place);
  const mocktail::Status done =
      had ? RemoveGameShortcut(launcher->host.shortcuts, folder, place)
          : AddGameShortcut(launcher->host.shortcuts, folder, place, name,
                            cached == launcher->places.end() ? std::filesystem::path()
                                                             : cached->second.icon);
  if (!done.ok()) {
    launcher->host.toast(std::string(done.message()));
    return;
  }
  launcher->host.toast((had ? "Removed " + name + " from the "
                            : "Added " + name + " to the ") +
                       where);
}

void OnDesktopShortcut(GtkButton*, gpointer user_data) {
  const auto* menu = static_cast<const RowMenu*>(user_data);
  ToggleShortcut(menu, menu->launcher->host.shortcuts.desktop, "desktop");
}

void OnAppMenuShortcut(GtkButton*, gpointer user_data) {
  const auto* menu = static_cast<const RowMenu*>(user_data);
  ToggleShortcut(menu, menu->launcher->host.shortcuts.applications, "app menu");
}

void OnRemoveServer(GtkButton*, gpointer user_data) {
  const auto* menu = static_cast<const RowMenu*>(user_data);
  gtk_menu_button_popdown(GTK_MENU_BUTTON(menu->button));
  Launcher* launcher = menu->launcher;
  const PastServer server = menu->server;
  std::string error;
  if (!nightcap::session::UpdateServerHistory(
          launcher->host.servers_file,
          [&server](nightcap::session::ServerList& list) {
            list.erase(std::remove_if(list.begin(), list.end(),
                                      [&server](const PastServer& past) {
                                        return past.place_id == server.place_id &&
                                               past.job_id == server.job_id;
                                      }),
                       list.end());
          },
          &error)) {
    launcher->host.toast(error.empty() ? "Could not remove the server" : error);
    return;
  }
  // Destroys `menu` with its row.
  FillServers(launcher);
  launcher->host.toast("Removed the server from the list");
}

GtkWidget* RowMenuButton(Launcher* launcher, const PastServer& server) {
  auto* menu = new RowMenu{launcher, server, nightcap::session::InviteLink(server)};
  menu->button = gtk_menu_button_new();
  gtk_menu_button_set_icon_name(GTK_MENU_BUTTON(menu->button), "nightcap-more-symbolic");
  gtk_widget_add_css_class(menu->button, "flat");
  gtk_widget_set_valign(menu->button, GTK_ALIGN_CENTER);
  gtk_widget_set_tooltip_text(menu->button, "More");
  SetAccessibleLabel(menu->button,
                     "More options for " + ServerName(Shown(launcher, server)));
  g_object_set_data_full(G_OBJECT(menu->button), "menu", menu,
                         [](gpointer data) { delete static_cast<RowMenu*>(data); });

  GtkWidget* items = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
  const auto item = [items, menu](const char* text, void (*clicked)(GtkButton*, gpointer),
                                  const char* css = nullptr) {
    GtkWidget* button = gtk_button_new_with_label(text);
    gtk_widget_add_css_class(button, "flat");
    if (css != nullptr) gtk_widget_add_css_class(button, css);
    gtk_widget_set_halign(gtk_button_get_child(GTK_BUTTON(button)), GTK_ALIGN_START);
    g_signal_connect(button, "clicked", G_CALLBACK(clicked), menu);
    gtk_box_append(GTK_BOX(items), button);
    return button;
  };
  const GameShortcutPlaces& places = launcher->host.shortcuts;
  if (!menu->link.empty()) item("Copy server link", OnCopyLink);
  if (!places.command.empty()) {
    if (!places.desktop.empty()) menu->desktop = item("Add to desktop", OnDesktopShortcut);
    menu->applications = item("Add to app menu", OnAppMenuShortcut);
  }
  item("Remove from this list", OnRemoveServer, "error");

  GtkWidget* popover = gtk_popover_new();
  gtk_popover_set_child(GTK_POPOVER(popover), items);
  g_signal_connect(popover, "show", G_CALLBACK(OnRowMenuShown), menu);
  gtk_menu_button_set_popover(GTK_MENU_BUTTON(menu->button), popover);
  return menu->button;
}

void FillServers(Launcher* launcher) {
  RemoveChildren(launcher->servers);
  launcher->server_views.clear();
  std::vector<PastServer> history =
      nightcap::session::ReadServerHistory(launcher->host.servers_file);
  LoadPlaces(launcher, history);
  const std::vector<ServerDay> days = GroupServersByDay(history, std::time(nullptr));
  if (days.empty()) {
    const bool off = launcher->host.value("launcher.server_history") == "0";
    GtkWidget* empty = adw_status_page_new();
    adw_status_page_set_icon_name(ADW_STATUS_PAGE(empty), "nightcap-servers-symbolic");
    adw_status_page_set_title(ADW_STATUS_PAGE(empty),
                              off ? "Server history is off" : "No servers yet");
    adw_status_page_set_description(
        ADW_STATUS_PAGE(empty),
        off ? "Turn it on in Advanced to keep the servers you join."
            : "Servers you join are listed here, so you can go back to them.");
    gtk_widget_add_css_class(empty, "compact");
    gtk_box_append(GTK_BOX(launcher->servers), empty);
    return;
  }
  for (const ServerDay& day : days) {
    GtkWidget* group = adw_preferences_group_new();
    adw_preferences_group_set_title(ADW_PREFERENCES_GROUP(group), day.label.c_str());
    for (const PastServer& listed : day.servers) {
      const PastServer server = Shown(launcher, listed);
      GtkWidget* row = adw_action_row_new();
      adw_preferences_row_set_use_markup(ADW_PREFERENCES_ROW(row), FALSE);
      adw_preferences_row_set_title(ADW_PREFERENCES_ROW(row), ServerName(server).c_str());
      const std::string subtitle =
          ServerKind(server) + " · " + PlayedTime(server.last_played);
      adw_action_row_set_subtitle(ADW_ACTION_ROW(row), subtitle.c_str());
      GtkWidget* art = ServerArt(launcher, server, false);
      adw_action_row_add_prefix(ADW_ACTION_ROW(row), art);
      launcher->server_views.push_back({listed, art, row, nullptr, false,
                                        launcher->icons[server.place_id] != nullptr,
                                        ServerName(server)});
      adw_action_row_add_suffix(ADW_ACTION_ROW(row), RowMenuButton(launcher, listed));
      GtkWidget* rejoin = RejoinButton(launcher, server, false);
      adw_action_row_add_suffix(ADW_ACTION_ROW(row), rejoin);
      adw_action_row_set_activatable_widget(ADW_ACTION_ROW(row), rejoin);
      adw_preferences_group_add(ADW_PREFERENCES_GROUP(group), row);
    }
    gtk_box_append(GTK_BOX(launcher->servers), group);
  }
}

// Fills in `changed` places' names and icons; never replaces a focusable widget.
void UpdatePlaceViews(Launcher* launcher, std::vector<Launcher::PlaceView>* views,
                      const std::set<std::int64_t>& changed) {
  for (Launcher::PlaceView& view : *views) {
    if (changed.count(view.server.place_id) == 0) continue;
    LoadPlaces(launcher, {view.server});
    const PastServer server = Shown(launcher, view.server);
    const std::string name = ServerName(server);
    if (name != view.shown_name) {
      view.shown_name = name;
      if (view.name != nullptr) {
        gtk_label_set_text(GTK_LABEL(view.name), name.c_str());
        gtk_widget_set_tooltip_text(view.name, name.c_str());
      } else {
        adw_preferences_row_set_title(ADW_PREFERENCES_ROW(view.holder), name.c_str());
      }
    }
    // Rebuilt whenever there is an icon: a landed place's file may be new.
    const bool has_icon = PlaceIcon(launcher, server.place_id) != nullptr;
    if (!has_icon && !view.has_icon) continue;
    view.has_icon = has_icon;
    GtkWidget* art = ServerArt(launcher, server, view.large);
    if (view.large) {
      gtk_overlay_set_child(GTK_OVERLAY(view.holder), art);
    } else {
      adw_action_row_remove(ADW_ACTION_ROW(view.holder), view.art);
      adw_action_row_add_prefix(ADW_ACTION_ROW(view.holder), art);
    }
    view.art = art;
  }
}

gboolean OnLookupTick(gpointer user_data) {
  auto* launcher = static_cast<Launcher*>(user_data);
  // Read before taking the list: once done, nothing more lands after it.
  const bool done = launcher->fetch_done.load();
  std::vector<std::int64_t> landed;
  {
    std::lock_guard<std::mutex> lock(launcher->landed_mutex);
    landed.swap(launcher->landed);
  }
  if (!landed.empty()) {
    const std::set<std::int64_t> changed(landed.begin(), landed.end());
    for (const std::int64_t place : changed) ForgetPlace(launcher, place);
    UpdatePlaceViews(launcher, &launcher->shelf_views, changed);
    UpdatePlaceViews(launcher, &launcher->server_views, changed);
  }
  if (done) {
    launcher->fetch_timer = 0;
    return G_SOURCE_REMOVE;
  }
  return G_SOURCE_CONTINUE;
}

// Looks up the names and icons the cache lacks on one thread, newest servers
// first. The cards are redrawn from the cache on the main loop as they land.
void StartPlaceLookups(Launcher* launcher) {
  if (launcher->fetcher.joinable() || launcher->host.place_cache.empty()) return;
  const std::int64_t now = std::time(nullptr);
  std::vector<std::int64_t> wanted;
  std::set<std::int64_t> seen;
  for (const PastServer& server :
       nightcap::session::ReadServerHistory(launcher->host.servers_file)) {
    // Home and Servers list no others, so their places need no lookup.
    if (server.place_id <= 0 || !nightcap::session::CanRejoin(server) ||
        !seen.insert(server.place_id).second) {
      continue;
    }
    if (!nightcap::places::NeedsRefresh(
            nightcap::places::ReadCachedPlace(launcher->host.place_cache,
                                              server.place_id),
            now)) {
      continue;
    }
    wanted.push_back(server.place_id);
    if (wanted.size() == kPlaceLookupsPerStart) break;
  }
  if (wanted.empty()) return;
  const std::filesystem::path dir = launcher->host.place_cache;
  launcher->fetcher = std::thread([launcher, wanted, dir] {
    const auto started = std::chrono::steady_clock::now();
    std::atomic<bool>* cancel = &launcher->cancel_fetch;
    unsigned looked_up = 0;
    unsigned named = 0;
    for (const std::int64_t place : wanted) {
      const nightcap::places::PlaceMetadata found =
          nightcap::places::ResolvePlaceMetadata(place, cancel, "256x256");
      std::string icon;
      if (!cancel->load() && !found.icon_url.empty()) {
        icon = mocktail::runtime::GetHttpsBytes(found.icon_url, kIconBytesMaximum, cancel)
                   .value_or("");
      }
      if (cancel->load()) break;
      std::string error;
      if (!nightcap::places::StoreCachedPlace(dir, place, found.name, icon,
                                              std::time(nullptr), &error)) {
        std::cerr << "  [launcher] place " << place << ": " << error << '\n';
      }
      if (!found.name.empty()) ++named;
      ++looked_up;
      std::lock_guard<std::mutex> lock(launcher->landed_mutex);
      launcher->landed.push_back(place);
    }
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - started);
    std::cerr << "  [launcher] looked up " << looked_up << " of "
              << wanted.size() << " places, " << named << " found, in "
              << elapsed.count() << " ms\n";
    launcher->fetch_done = true;
  });
  launcher->fetch_timer = g_timeout_add(300, OnLookupTick, launcher);
}

void OnServersMapped(GtkWidget*, gpointer user_data) {
  auto* launcher = static_cast<Launcher*>(user_data);
  FillServers(launcher);
  StartPlaceLookups(launcher);
}

void OnJoin(GtkWidget* source, gpointer user_data) {
  auto* launcher = static_cast<Launcher*>(user_data);
  auto* entry = GTK_EDITABLE(g_object_get_data(G_OBJECT(source), "entry"));
  std::string error;
  const std::optional<std::string> link =
      nightcap::launcher::JoinLinkFromInput(gtk_editable_get_text(entry), &error);
  if (!link) {
    launcher->host.toast(error);
    return;
  }
  Launch(launcher, *link);
}

GtkWidget* BuildServers(Launcher* launcher) {
  GtkWidget* content = gtk_box_new(GTK_ORIENTATION_VERTICAL, 22);

  GtkWidget* join = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
  gtk_widget_add_css_class(join, "card");
  gtk_widget_add_css_class(join, "join-card");
  GtkWidget* entry = gtk_entry_new();
  gtk_entry_set_placeholder_text(GTK_ENTRY(entry),
                                 "Join a game by ID or roblox.com link");
  gtk_widget_set_hexpand(entry, TRUE);
  SetAccessibleLabel(entry, "Join a game");
  GtkWidget* join_button = gtk_button_new_with_label("Join");
  g_object_set_data(G_OBJECT(entry), "entry", entry);
  g_object_set_data(G_OBJECT(join_button), "entry", entry);
  g_signal_connect(entry, "activate", G_CALLBACK(OnJoin), launcher);
  g_signal_connect(join_button, "clicked", G_CALLBACK(OnJoin), launcher);
  gtk_box_append(GTK_BOX(join), entry);
  gtk_box_append(GTK_BOX(join), join_button);
  gtk_box_append(GTK_BOX(content), join);

  GtkWidget* header = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
  GtkWidget* about = Label("Rejoin takes you back to the same server while it "
                           "is still running.");
  gtk_label_set_wrap(GTK_LABEL(about), TRUE);
  gtk_widget_add_css_class(about, "dim-label");
  gtk_widget_set_hexpand(about, TRUE);
  GtkWidget* clear = gtk_button_new_with_label("Clear history");
  gtk_widget_add_css_class(clear, "flat");
  g_signal_connect(clear, "clicked", G_CALLBACK(OnClearClicked), launcher);
  gtk_box_append(GTK_BOX(header), about);
  gtk_box_append(GTK_BOX(header), clear);
  gtk_box_append(GTK_BOX(content), header);

  launcher->servers = gtk_box_new(GTK_ORIENTATION_VERTICAL, 22);
  gtk_box_append(GTK_BOX(content), launcher->servers);

  GtkWidget* page = Scrolled(Clamped(content));
  g_signal_connect(page, "map", G_CALLBACK(OnServersMapped), launcher);
  return page;
}

void OnSkipChanged(GObject* object, GParamSpec*, gpointer user_data) {
  auto* launcher = static_cast<Launcher*>(user_data);
  if (launcher->filling) return;
  launcher->host.set(kOpenGameDirectlyKey,
                     gtk_switch_get_active(GTK_SWITCH(object)) ? "true" : "false");
}

void OnPlay(GtkButton*, gpointer user_data) {
  Launch(static_cast<Launcher*>(user_data), "");
}

std::string Env(const char* name) {
  const char* value = std::getenv(name);
  return value != nullptr ? value : "";
}

mocktail::vr::VrRuntimeCheck CheckVr(Launcher* launcher) {
  const auto setting = [launcher](std::string_view key) {
    return launcher->host.active(key) ? launcher->host.value(key)
                                      : std::string();
  };
  std::string runtime = setting("vr.runtime");
  if (runtime.empty()) runtime = "auto";
  // The variable wins over the file, as it does at launch.
  std::string manifest = Env("XR_RUNTIME_JSON");
  if (manifest.empty()) manifest = setting("vr.runtime_manifest");
  return mocktail::vr::CheckVrRuntime(
      runtime, manifest, Env("HOME"), Env("XDG_CONFIG_HOME"),
      Env("XDG_CONFIG_DIRS"), Env("XDG_RUNTIME_DIR"));
}

void OnVrMissingResponse(AdwAlertDialog*, const char* response,
                         gpointer user_data) {
  if (g_strcmp0(response, "settings") == 0) {
    static_cast<Launcher*>(user_data)->host.open_page("vr");
  }
}

void OnPlayVr(GtkButton* button, gpointer user_data) {
  auto* launcher = static_cast<Launcher*>(user_data);
  if (launcher->game_starting || launcher->game_running) return;
  const std::string missing = CheckVr(launcher).missing;
  if (missing.empty()) {
    launcher->host.play_vr();
    return;
  }
  AdwDialog* dialog = NewAlertDialog(
      "VR can't start", (missing + ".").c_str(), "close", "Close", "settings",
      "VR settings", ADW_RESPONSE_SUGGESTED, "settings");
  g_signal_connect(dialog, "response", G_CALLBACK(OnVrMissingResponse),
                   launcher);
  adw_dialog_present(dialog, GTK_WIDGET(button));
}

// Why Play is grayed, or null.
const char* PlayBlocked(const Launcher& launcher) {
  if (launcher.game_starting) return "Roblox is starting";
  if (launcher.game_running) return "Nightcap is already running";
  return launcher.updating ? "Roblox is updating" : nullptr;
}

// Asked on hover, so it follows a runtime starting or stopping. GTK asks again
// on every pointer move; the check scans /proc, so reuse it for a second.
gboolean OnPlayVrTooltip(GtkWidget*, int, int, gboolean, GtkTooltip* tooltip,
                         gpointer user_data) {
  auto* launcher = static_cast<Launcher*>(user_data);
  if (const char* blocked = PlayBlocked(*launcher)) {
    gtk_tooltip_set_text(tooltip, blocked);
    return TRUE;
  }
  const gint64 now = g_get_monotonic_time();
  if (now - launcher->vr_tooltip_time > G_USEC_PER_SEC) {
    const auto check = CheckVr(launcher);
    launcher->vr_tooltip = check.missing.empty()
                               ? "Ready to play in VR with " + check.runtime
                               : check.missing + ".";
    launcher->vr_tooltip_time = now;
  }
  gtk_tooltip_set_text(tooltip, launcher->vr_tooltip.c_str());
  return TRUE;
}

void FillPlayVr(Launcher* launcher) {
  const bool shown = launcher->host.value(kVrPlayButtonKey) == "true";
  gtk_widget_set_visible(launcher->play_vr, shown);
  if (shown) {
    gtk_widget_add_css_class(launcher->play, "with-vr");
  } else {
    gtk_widget_remove_css_class(launcher->play, "with-vr");
  }
}

GtkWidget* BuildBar(Launcher* launcher) {
  GtkWidget* bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 14);
  gtk_widget_add_css_class(bar, "launch-bar");
  launcher->skip = gtk_switch_new();
  gtk_widget_set_valign(launcher->skip, GTK_ALIGN_CENTER);
  SetAccessibleLabel(launcher->skip, "Skip launcher");
  g_signal_connect(launcher->skip, "notify::active", G_CALLBACK(OnSkipChanged),
                   launcher);
  GtkWidget* text = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
  gtk_widget_set_valign(text, GTK_ALIGN_CENTER);
  gtk_widget_set_hexpand(text, TRUE);
  // Both shorten, so the bar never sets the window's minimum width.
  GtkWidget* title = Label("Skip launcher", "heading");
  gtk_label_set_ellipsize(GTK_LABEL(title), PANGO_ELLIPSIZE_END);
  gtk_box_append(GTK_BOX(text), title);
  GtkWidget* detail = Label("Open Roblox directly next time", "caption");
  gtk_widget_add_css_class(detail, "dim-label");
  gtk_label_set_ellipsize(GTK_LABEL(detail), PANGO_ELLIPSIZE_END);
  gtk_box_append(GTK_BOX(text), detail);
  GtkWidget* play = gtk_button_new();
  GtkWidget* play_content = adw_button_content_new();
  adw_button_content_set_icon_name(ADW_BUTTON_CONTENT(play_content),
                                   "nightcap-play-symbolic");
  adw_button_content_set_label(ADW_BUTTON_CONTENT(play_content), "Play");
  gtk_button_set_child(GTK_BUTTON(play), play_content);
  gtk_widget_add_css_class(play, "suggested-action");
  gtk_widget_add_css_class(play, "launch-play");
  gtk_widget_set_valign(play, GTK_ALIGN_CENTER);
  g_signal_connect(play, "clicked", G_CALLBACK(OnPlay), launcher);
  launcher->play = play;
  GtkWidget* play_vr = gtk_button_new();
  GtkWidget* play_vr_content = adw_button_content_new();
  adw_button_content_set_icon_name(ADW_BUTTON_CONTENT(play_vr_content),
                                   "nightcap-vr-symbolic");
  adw_button_content_set_label(ADW_BUTTON_CONTENT(play_vr_content), "Play VR");
  gtk_button_set_child(GTK_BUTTON(play_vr), play_vr_content);
  gtk_widget_add_css_class(play_vr, "launch-play-vr");
  gtk_widget_set_valign(play_vr, GTK_ALIGN_CENTER);
  gtk_widget_set_visible(play_vr, FALSE);
  g_signal_connect(play_vr, "clicked", G_CALLBACK(OnPlayVr), launcher);
  gtk_widget_set_has_tooltip(play_vr, TRUE);
  g_signal_connect(play_vr, "query-tooltip", G_CALLBACK(OnPlayVrTooltip),
                   launcher);
  launcher->play_vr = play_vr;
  gtk_box_append(GTK_BOX(bar), launcher->skip);
  gtk_box_append(GTK_BOX(bar), text);
  // Play VR and Play are one group of launch actions.
  GtkWidget* actions = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
  gtk_widget_set_valign(actions, GTK_ALIGN_CENTER);
  gtk_box_append(GTK_BOX(actions), play_vr);
  gtk_box_append(GTK_BOX(actions), play);
  gtk_box_append(GTK_BOX(bar), actions);
  return bar;
}

gboolean OnRefreshIdle(gpointer user_data) {
  auto* launcher = static_cast<Launcher*>(user_data);
  launcher->refresh_source = 0;
  launcher->filling = true;
  FillBackground(launcher);
  FillQuick(launcher);
  FillSkip(launcher);
  FillPlayVr(launcher);
  launcher->filling = false;
  return G_SOURCE_REMOVE;
}

}  // namespace

LauncherPages BuildLauncherPages(LauncherHost host) {
  auto* launcher = new Launcher;
  launcher->host = std::move(host);
  LauncherPages pages;
  pages.home = BuildHome(launcher);
  pages.servers = BuildServers(launcher);
  pages.bar = BuildBar(launcher);
  if (const std::size_t moved = RefreshGameShortcuts(launcher->host.shortcuts); moved != 0) {
    std::cout << "  [launcher] repointed " << moved << " game shortcuts\n";
  }
  pages.version_slot = launcher->version_slot;
  // The shelf keeps its three a line: two would leave one card alone.
  pages.tile_rows = {launcher->quick};
  launcher->filling = true;
  FillSkip(launcher);
  FillPlayVr(launcher);
  launcher->filling = false;
  // The bar lives as long as the window, so it owns the state.
  g_object_set_data_full(G_OBJECT(pages.bar), "launcher", launcher,
                         [](gpointer data) {
                           auto* owned = static_cast<Launcher*>(data);
                           if (owned->refresh_source != 0) {
                             g_source_remove(owned->refresh_source);
                           }
                           // A check or lookup in flight stops within one poll.
                           owned->cancel_check = true;
                           if (owned->checker.joinable()) owned->checker.join();
                           if (owned->check_timer != 0) {
                             g_source_remove(owned->check_timer);
                           }
                           owned->cancel_fetch = true;
                           if (owned->fetcher.joinable()) owned->fetcher.join();
                           if (owned->fetch_timer != 0) {
                             g_source_remove(owned->fetch_timer);
                           }
                           ForgetPlaces(owned);
                           delete owned;
                         });
  pages.refresh = [launcher] {
    if (launcher->refresh_source == 0) {
      launcher->refresh_source = g_idle_add(OnRefreshIdle, launcher);
    }
  };
  const auto fill_play = [launcher] {
    const char* blocked = PlayBlocked(*launcher);
    for (GtkWidget* button : {launcher->play, launcher->play_vr}) {
      gtk_widget_set_sensitive(button, blocked == nullptr);
    }
    gtk_widget_set_tooltip_text(launcher->play, blocked);
  };
  pages.set_game_state = [launcher, fill_play](bool starting, bool running) {
    if (launcher->game_starting == starting && launcher->game_running == running) return;
    launcher->game_starting = starting;
    launcher->game_running = running;
    FillStatus(launcher);
    fill_play();
  };
  pages.refresh_history = [launcher, home = pages.home, servers = pages.servers] {
    if (gtk_widget_get_mapped(home)) OnHomeMapped(home, launcher);
    if (gtk_widget_get_mapped(servers)) OnServersMapped(servers, launcher);
  };
  const auto last_server = [launcher] {
    return RecentServers(nightcap::session::ReadServerHistory(launcher->host.servers_file), 1);
  };
  pages.has_last_server = [last_server] { return !last_server().empty(); };
  pages.rejoin_last_server = [launcher, last_server] {
    const std::vector<PastServer> last = last_server();
    if (!last.empty()) Rejoin(launcher, last.front());
  };
  pages.last_server_link = [launcher] {
    return NewestInviteLink(
        nightcap::session::ReadServerHistory(launcher->host.servers_file));
  };
  pages.set_updating = [launcher, fill_play](bool updating) {
    launcher->updating = updating;
    fill_play();
  };
  pages.set_roblox_version = [launcher](const std::string& version) {
    launcher->host.roblox_version = version;
    if (!version.empty()) launcher->host.roblox_download_bytes = 0;
    FillStatus(launcher);
  };
  return pages;
}

}  // namespace nightcap::ui
