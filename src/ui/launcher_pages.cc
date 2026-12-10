#include "launcher_pages.h"

#include <adwaita.h>
#include <time.h>

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <ctime>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "accessible_rows.h"
#include "runtime/launcher.h"
#include "runtime/server_history.h"
#include "ui/launcher_model.h"
#include "ui/settings_model.h"

namespace mocktail::ui {
namespace {

using nightcap::session::PastServer;

constexpr std::string_view kSkipKey = "launcher.open_game_directly";
constexpr std::size_t kShelfSize = 4;

struct Launcher {
  LauncherHost host;
  GtkWidget* status_title = nullptr;
  GtkWidget* status_detail = nullptr;
  GtkWidget* status_dot = nullptr;
  GtkWidget* quick = nullptr;
  GtkWidget* edit = nullptr;
  GtkWidget* shelf = nullptr;
  GtkWidget* servers = nullptr;
  GtkWidget* skip = nullptr;
  bool hovered = false;
  bool filling = false;
  guint refresh_source = 0;
};

void RemoveChildren(GtkWidget* box) {
  while (GtkWidget* child = gtk_widget_get_first_child(box)) {
    gtk_box_remove(GTK_BOX(box), child);
  }
}

// Four equal tiles. Their labels ellipsize, so the row never forces the
// window wider.
GtkWidget* TileRow(int spacing) {
  GtkWidget* row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, spacing);
  gtk_box_set_homogeneous(GTK_BOX(row), TRUE);
  return row;
}

void AddTile(GtkWidget* row, GtkWidget* tile) {
  gtk_box_append(GTK_BOX(row), tile);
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

// The coloured square that stands in until servers have pictures.
GtkWidget* ServerArt(const PastServer& server, bool large) {
  const std::string initials = Initials(server);
  GtkWidget* art = initials.empty()
                       ? gtk_image_new_from_icon_name(
                             "applications-games-symbolic")
                       : gtk_label_new(initials.c_str());
  if (initials.empty()) {
    gtk_image_set_pixel_size(GTK_IMAGE(art), large ? 40 : 18);
  }
  gtk_widget_add_css_class(art, large ? "server-art" : "server-art-small");
  const std::string tint =
      "tint-" + std::to_string(static_cast<unsigned long long>(server.place_id) % 6);
  gtk_widget_add_css_class(art, tint.c_str());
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
  launcher->host.launch(link);
}

void OnRejoin(GtkButton* button, gpointer user_data) {
  const char* link =
      static_cast<const char*>(g_object_get_data(G_OBJECT(button), "link"));
  Launch(static_cast<Launcher*>(user_data), link != nullptr ? link : "");
}

GtkWidget* RejoinButton(Launcher* launcher, const PastServer& server,
                        bool compact) {
  GtkWidget* button =
      compact ? gtk_button_new_from_icon_name("media-playback-start-symbolic")
              : gtk_button_new_with_label("Rejoin");
  if (compact) {
    gtk_widget_add_css_class(button, "circular");
    gtk_widget_set_tooltip_text(button, "Rejoin");
  }
  gtk_widget_set_valign(button, GTK_ALIGN_CENTER);
  g_object_set_data_full(G_OBJECT(button), "link",
                         g_strdup(nightcap::session::RejoinLink(server).c_str()),
                         g_free);
  SetAccessibleLabel(button, "Rejoin " + ServerName(server));
  g_signal_connect(button, "clicked", G_CALLBACK(OnRejoin), launcher);
  return button;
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
    gtk_label_set_ellipsize(GTK_LABEL(label), PANGO_ELLIPSIZE_END);
    gtk_label_set_max_width_chars(GTK_LABEL(label), 8);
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

GtkWidget* QuickTile(Launcher* launcher, const Setting& setting) {
  GtkWidget* tile = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
  gtk_widget_add_css_class(tile, "quick-tile");
  const bool toggle = setting.kind == SettingKind::kToggle;
  // A switch shows its own state, so the caption names its group and the
  // setting's own name gets the width below.
  GtkWidget* caption = Label(toggle ? std::string(QuickSettingContext(setting.key))
                                    : std::string(setting.title),
                             "caption");
  gtk_widget_add_css_class(caption, "dim-label");
  gtk_label_set_ellipsize(GTK_LABEL(caption), PANGO_ELLIPSIZE_END);
  gtk_label_set_max_width_chars(GTK_LABEL(caption), 10);
  gtk_widget_set_hexpand(caption, TRUE);
  const std::string value = launcher->host.value(setting.key);
  GtkWidget* control = nullptr;
  if (toggle) {
    const bool on = (value.empty() ? std::string(setting.default_value) : value) == "true";
    GtkWidget* top = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    control = gtk_switch_new();
    gtk_switch_set_active(GTK_SWITCH(control), on);
    gtk_widget_set_valign(control, GTK_ALIGN_CENTER);
    g_signal_connect(control, "notify::active", G_CALLBACK(OnQuickSwitch), launcher);
    gtk_box_append(GTK_BOX(top), caption);
    gtk_box_append(GTK_BOX(top), control);
    gtk_box_append(GTK_BOX(tile), top);
    GtkWidget* name = Label(std::string(setting.title), "heading");
    gtk_label_set_wrap(GTK_LABEL(name), TRUE);
    gtk_label_set_lines(GTK_LABEL(name), 2);
    gtk_label_set_ellipsize(GTK_LABEL(name), PANGO_ELLIPSIZE_END);
    gtk_label_set_max_width_chars(GTK_LABEL(name), 10);
    gtk_widget_set_tooltip_text(name, std::string(setting.title).c_str());
    gtk_box_append(GTK_BOX(tile), name);
  } else {
    gtk_box_append(GTK_BOX(tile), caption);
    std::vector<std::string> labels;
    for (const SettingChoice& choice : setting.choices) labels.emplace_back(choice.label);
    guint selected = 0;
    if (setting.kind == SettingKind::kFrameRate) {
      const FrameRate rate = ParseFrameRate(value);
      selected = static_cast<guint>(rate.mode);
      if (rate.mode == FrameRateMode::kCustom && selected < labels.size()) {
        labels[selected] = std::to_string(rate.custom) + " FPS";
      }
    } else {
      const std::size_t index = ChoiceIndex(setting, value);
      if (index == kNoChoice) {
        labels.emplace_back(value);
        selected = static_cast<guint>(labels.size() - 1);
      } else {
        selected = static_cast<guint>(index);
      }
    }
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
    g_signal_connect(control, "notify::selected", G_CALLBACK(OnQuickChoice), launcher);
    gtk_box_append(GTK_BOX(tile), control);
  }
  g_object_set_data(G_OBJECT(control), "setting", const_cast<Setting*>(&setting));
  SetAccessibleLabel(control, std::string(setting.title));
  gtk_widget_set_sensitive(tile, launcher->host.active(setting.key));
  gtk_widget_set_hexpand(tile, TRUE);
  return tile;
}

std::vector<const Setting*> QuickInUse(Launcher* launcher) {
  const std::string saved = launcher->host.value(kQuickSettingsKey);
  return ChosenQuickSettings(
      QuickSettingsInUse(saved, std::getenv(kQuickSettingsVariable)));
}

void FillQuick(Launcher* launcher) {
  RemoveChildren(launcher->quick);
  for (const Setting* setting : QuickInUse(launcher)) {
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
  FillQuick(picker->launcher);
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
  GtkWidget* hint = Label("Pick up to 4 to show on Home.");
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

void FillStatus(Launcher* launcher) {
  const bool ready = !launcher->host.roblox_version.empty();
  gtk_label_set_text(GTK_LABEL(launcher->status_title),
                     ready ? "Ready to play" : "Roblox downloads when you play");
  const std::string detail =
      (ready ? "Roblox " + launcher->host.roblox_version + " · " : std::string()) +
      "Nightcap " + launcher->host.nightcap_version;
  gtk_label_set_text(GTK_LABEL(launcher->status_detail), detail.c_str());
  gtk_widget_remove_css_class(launcher->status_dot, ready ? "warn" : "ok");
  gtk_widget_add_css_class(launcher->status_dot, ready ? "ok" : "warn");
}

void FillShelf(Launcher* launcher) {
  RemoveChildren(launcher->shelf);
  const std::vector<PastServer> recent = RecentServers(
      nightcap::session::ReadServerHistory(launcher->host.servers_file), kShelfSize);
  if (recent.empty()) {
    GtkWidget* empty =
        Label("Servers you join show up here, so you can go back to them.");
    gtk_widget_add_css_class(empty, "dim-label");
    gtk_label_set_wrap(GTK_LABEL(empty), TRUE);
    gtk_box_set_homogeneous(GTK_BOX(launcher->shelf), FALSE);
    AddTile(launcher->shelf, empty);
    return;
  }
  gtk_box_set_homogeneous(GTK_BOX(launcher->shelf), TRUE);
  const std::time_t now = std::time(nullptr);
  for (std::size_t index = 0; index < kShelfSize; ++index) {
    GtkWidget* card = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    AddTile(launcher->shelf, card);
    // Empty slots keep the cards one size.
    if (index >= recent.size()) continue;
    const PastServer& server = recent[index];
    GtkWidget* overlay = gtk_overlay_new();
    GtkWidget* art = ServerArt(server, true);
    gtk_widget_set_size_request(art, -1, 116);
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
    gtk_box_append(GTK_BOX(text), name);
    gtk_box_append(GTK_BOX(text), when);
    gtk_box_append(GTK_BOX(row), text);
    gtk_box_append(GTK_BOX(row), RejoinButton(launcher, server, true));
    gtk_box_append(GTK_BOX(card), row);
  }
}

void FillSkip(Launcher* launcher) {
  gtk_switch_set_active(GTK_SWITCH(launcher->skip),
                        launcher->host.value(kSkipKey) == "true");
}

void FillHome(Launcher* launcher) {
  launcher->filling = true;
  FillStatus(launcher);
  FillQuick(launcher);
  FillShelf(launcher);
  FillSkip(launcher);
  launcher->filling = false;
}

void OnHomeMapped(GtkWidget*, gpointer user_data) {
  FillHome(static_cast<Launcher*>(user_data));
}

void OnAllServers(GtkButton*, gpointer user_data) {
  static_cast<Launcher*>(user_data)->host.open_page("servers");
}

void OnNotesActivated(AdwActionRow*, gpointer user_data) {
  static_cast<Launcher*>(user_data)->host.open_release_notes();
}

GtkWidget* Scrolled(GtkWidget* content) {
  gtk_widget_set_margin_top(content, 18);
  gtk_widget_set_margin_bottom(content, 24);
  gtk_widget_set_margin_start(content, 14);
  gtk_widget_set_margin_end(content, 14);
  GtkWidget* clamp = adw_clamp_new();
  adw_clamp_set_maximum_size(ADW_CLAMP(clamp), 900);
  adw_clamp_set_tightening_threshold(ADW_CLAMP(clamp), 900);
  adw_clamp_set_child(ADW_CLAMP(clamp), content);
  GtkWidget* scrolled = gtk_scrolled_window_new();
  gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scrolled), GTK_POLICY_NEVER,
                                 GTK_POLICY_AUTOMATIC);
  gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scrolled), clamp);
  return scrolled;
}

GtkWidget* BuildHome(Launcher* launcher) {
  GtkWidget* content = gtk_box_new(GTK_ORIENTATION_VERTICAL, 24);

  GtkWidget* hero = gtk_box_new(GTK_ORIENTATION_VERTICAL, 14);
  gtk_widget_add_css_class(hero, "launcher-hero");
  GtkWidget* status = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
  launcher->status_dot = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
  gtk_widget_add_css_class(launcher->status_dot, "status-dot");
  gtk_widget_set_valign(launcher->status_dot, GTK_ALIGN_CENTER);
  launcher->status_title = Label("", "title-3");
  launcher->status_detail = Label("");
  gtk_widget_add_css_class(launcher->status_detail, "dim-label");
  gtk_widget_set_valign(launcher->status_detail, GTK_ALIGN_BASELINE_CENTER);
  gtk_widget_set_valign(launcher->status_title, GTK_ALIGN_BASELINE_CENTER);
  gtk_box_append(GTK_BOX(status), launcher->status_dot);
  gtk_box_append(GTK_BOX(status), launcher->status_title);
  gtk_box_append(GTK_BOX(status), launcher->status_detail);
  gtk_box_append(GTK_BOX(hero), status);

  GtkWidget* quick_header = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
  GtkWidget* quick_title = Label("QUICK SETTINGS", "caption-heading");
  gtk_widget_add_css_class(quick_title, "accent");
  gtk_widget_set_hexpand(quick_title, TRUE);
  gtk_widget_set_valign(quick_title, GTK_ALIGN_CENTER);
  launcher->edit = gtk_button_new();
  GtkWidget* edit_content = adw_button_content_new();
  adw_button_content_set_icon_name(ADW_BUTTON_CONTENT(edit_content),
                                   "document-edit-symbolic");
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
  gtk_box_append(GTK_BOX(hero), quick_header);

  launcher->quick = TileRow(12);
  gtk_box_append(GTK_BOX(hero), launcher->quick);
  GtkEventController* motion = gtk_event_controller_motion_new();
  g_signal_connect(motion, "enter", G_CALLBACK(OnHeroEnter), launcher);
  g_signal_connect(motion, "leave", G_CALLBACK(OnHeroLeave), launcher);
  gtk_widget_add_controller(hero, motion);
  gtk_box_append(GTK_BOX(content), hero);

  GtkWidget* shelf_header = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
  GtkWidget* shelf_title = Label("Jump back in", "title-4");
  gtk_widget_set_hexpand(shelf_title, TRUE);
  GtkWidget* all = gtk_button_new_with_label("All servers");
  gtk_widget_add_css_class(all, "flat");
  g_signal_connect(all, "clicked", G_CALLBACK(OnAllServers), launcher);
  gtk_box_append(GTK_BOX(shelf_header), shelf_title);
  gtk_box_append(GTK_BOX(shelf_header), all);
  GtkWidget* shelf_section = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
  gtk_box_append(GTK_BOX(shelf_section), shelf_header);
  launcher->shelf = TileRow(14);
  gtk_box_append(GTK_BOX(shelf_section), launcher->shelf);
  gtk_box_append(GTK_BOX(content), shelf_section);

  GtkWidget* notes_list = gtk_list_box_new();
  gtk_list_box_set_selection_mode(GTK_LIST_BOX(notes_list), GTK_SELECTION_NONE);
  gtk_widget_add_css_class(notes_list, "boxed-list");
  GtkWidget* notes = adw_action_row_new();
  const std::string notes_title = "What's new in Nightcap " + launcher->host.nightcap_version;
  adw_preferences_row_set_title(ADW_PREFERENCES_ROW(notes), notes_title.c_str());
  adw_action_row_set_subtitle(ADW_ACTION_ROW(notes), "The release notes on GitHub");
  gtk_list_box_row_set_activatable(GTK_LIST_BOX_ROW(notes), TRUE);
  adw_action_row_add_suffix(ADW_ACTION_ROW(notes),
                            gtk_image_new_from_icon_name("adw-external-link-symbolic"));
  g_signal_connect(notes, "activated", G_CALLBACK(OnNotesActivated), launcher);
  gtk_list_box_append(GTK_LIST_BOX(notes_list), notes);
  gtk_box_append(GTK_BOX(content), notes_list);

  GtkWidget* page = Scrolled(content);
  g_signal_connect(page, "map", G_CALLBACK(OnHomeMapped), launcher);
  return page;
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
  AdwDialog* question = adw_alert_dialog_new("Clear server history?", nullptr);
  adw_alert_dialog_set_body(ADW_ALERT_DIALOG(question),
                            "Nightcap forgets every server in the list, with "
                            "the codes of private servers.");
  adw_alert_dialog_add_responses(ADW_ALERT_DIALOG(question), "cancel", "Cancel",
                                 "clear", "Clear", nullptr);
  adw_alert_dialog_set_response_appearance(ADW_ALERT_DIALOG(question), "clear",
                                           ADW_RESPONSE_DESTRUCTIVE);
  adw_alert_dialog_set_default_response(ADW_ALERT_DIALOG(question), "cancel");
  adw_alert_dialog_set_close_response(ADW_ALERT_DIALOG(question), "cancel");
  g_signal_connect(question, "response", G_CALLBACK(OnClearResponse), user_data);
  adw_dialog_present(question, GTK_WIDGET(button));
}

void FillServers(Launcher* launcher) {
  RemoveChildren(launcher->servers);
  const std::vector<ServerDay> days = GroupServersByDay(
      nightcap::session::ReadServerHistory(launcher->host.servers_file),
      std::time(nullptr));
  if (days.empty()) {
    const bool off = launcher->host.value("launcher.server_history") == "0";
    GtkWidget* empty = adw_status_page_new();
    adw_status_page_set_icon_name(ADW_STATUS_PAGE(empty), "network-server-symbolic");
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
    for (const PastServer& server : day.servers) {
      GtkWidget* row = adw_action_row_new();
      adw_preferences_row_set_use_markup(ADW_PREFERENCES_ROW(row), FALSE);
      adw_preferences_row_set_title(ADW_PREFERENCES_ROW(row), ServerName(server).c_str());
      const std::string subtitle =
          ServerKind(server) + " · " + PlayedTime(server.last_played);
      adw_action_row_set_subtitle(ADW_ACTION_ROW(row), subtitle.c_str());
      GtkWidget* art = ServerArt(server, false);
      gtk_widget_set_valign(art, GTK_ALIGN_CENTER);
      adw_action_row_add_prefix(ADW_ACTION_ROW(row), art);
      GtkWidget* rejoin = RejoinButton(launcher, server, false);
      adw_action_row_add_suffix(ADW_ACTION_ROW(row), rejoin);
      adw_action_row_set_activatable_widget(ADW_ACTION_ROW(row), rejoin);
      adw_preferences_group_add(ADW_PREFERENCES_GROUP(group), row);
    }
    gtk_box_append(GTK_BOX(launcher->servers), group);
  }
}

void OnServersMapped(GtkWidget*, gpointer user_data) {
  FillServers(static_cast<Launcher*>(user_data));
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
  GtkWidget* clear = gtk_button_new_with_label("Clear History");
  gtk_widget_add_css_class(clear, "flat");
  g_signal_connect(clear, "clicked", G_CALLBACK(OnClearClicked), launcher);
  gtk_box_append(GTK_BOX(header), about);
  gtk_box_append(GTK_BOX(header), clear);
  gtk_box_append(GTK_BOX(content), header);

  launcher->servers = gtk_box_new(GTK_ORIENTATION_VERTICAL, 22);
  gtk_box_append(GTK_BOX(content), launcher->servers);

  GtkWidget* page = Scrolled(content);
  g_signal_connect(page, "map", G_CALLBACK(OnServersMapped), launcher);
  return page;
}

void OnSkipChanged(GObject* object, GParamSpec*, gpointer user_data) {
  auto* launcher = static_cast<Launcher*>(user_data);
  if (launcher->filling) return;
  launcher->host.set(kSkipKey,
                     gtk_switch_get_active(GTK_SWITCH(object)) ? "true" : "false");
}

void OnPlay(GtkButton*, gpointer user_data) {
  Launch(static_cast<Launcher*>(user_data), "");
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
  gtk_box_append(GTK_BOX(text), Label("Skip launcher", "heading"));
  GtkWidget* detail = Label("Open Roblox directly next time", "caption");
  gtk_widget_add_css_class(detail, "dim-label");
  gtk_box_append(GTK_BOX(text), detail);
  GtkWidget* play = gtk_button_new();
  GtkWidget* play_content = adw_button_content_new();
  adw_button_content_set_icon_name(ADW_BUTTON_CONTENT(play_content),
                                   "media-playback-start-symbolic");
  adw_button_content_set_label(ADW_BUTTON_CONTENT(play_content), "Play");
  gtk_button_set_child(GTK_BUTTON(play), play_content);
  gtk_widget_add_css_class(play, "suggested-action");
  gtk_widget_add_css_class(play, "pill");
  gtk_widget_add_css_class(play, "launch-play");
  gtk_widget_set_valign(play, GTK_ALIGN_CENTER);
  g_signal_connect(play, "clicked", G_CALLBACK(OnPlay), launcher);
  gtk_box_append(GTK_BOX(bar), launcher->skip);
  gtk_box_append(GTK_BOX(bar), text);
  gtk_box_append(GTK_BOX(bar), play);
  return bar;
}

gboolean OnRefreshIdle(gpointer user_data) {
  auto* launcher = static_cast<Launcher*>(user_data);
  launcher->refresh_source = 0;
  launcher->filling = true;
  FillQuick(launcher);
  FillSkip(launcher);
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
  launcher->filling = true;
  FillSkip(launcher);
  launcher->filling = false;
  // The bar lives as long as the window, so it owns the state.
  g_object_set_data_full(G_OBJECT(pages.bar), "launcher", launcher,
                         [](gpointer data) {
                           auto* owned = static_cast<Launcher*>(data);
                           if (owned->refresh_source != 0) {
                             g_source_remove(owned->refresh_source);
                           }
                           delete owned;
                         });
  pages.refresh = [launcher] {
    if (launcher->refresh_source == 0) {
      launcher->refresh_source = g_idle_add(OnRefreshIdle, launcher);
    }
  };
  return pages;
}

}
