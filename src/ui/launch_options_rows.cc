#include "launch_options_rows.h"

#include <algorithm>
#include <cstdlib>
#include <utility>
#include <vector>

#include "runtime/launch_options.h"
#include "ui/alert_dialog.h"

namespace nightcap::ui {
namespace {

namespace launch = nightcap::launch;

constexpr char kDataKey[] = "nightcap-launch-options";
constexpr const char* kScalers[] = {"auto", "stretch", "fit", "fill"};
constexpr const char* kScalerNames[] = {"Auto", "Stretch", "Fit", "Fill"};
constexpr const char* kScalerNotes[] = {
    "Auto lets gamescope pick.",
    "Stretch fills the screen whatever the game's shape.",
    "Fit keeps the game's shape, with bars at the sides.",
    "Fill keeps the game's shape and crops what doesn't fit."};
constexpr int kPresets[][2] = {{1024, 768}, {1280, 960}, {1440, 1080}};

template <typename T>
T* Attach(GtkWidget* widget, T value) {
  T* data = new T(std::move(value));
  g_object_set_data_full(G_OBJECT(widget), kDataKey, data,
                         [](gpointer old) { delete static_cast<T*>(old); });
  return data;
}

void SetPlainText(GtkWidget* row, const std::string& title,
                  const std::string& subtitle) {
  adw_preferences_row_set_use_markup(ADW_PREFERENCES_ROW(row), FALSE);
  adw_preferences_row_set_title(ADW_PREFERENCES_ROW(row), title.c_str());
  if (ADW_IS_ACTION_ROW(row)) {
    adw_action_row_set_subtitle(ADW_ACTION_ROW(row), subtitle.c_str());
  } else if (ADW_IS_EXPANDER_ROW(row)) {
    adw_expander_row_set_subtitle(ADW_EXPANDER_ROW(row), subtitle.c_str());
  }
}

std::string HostSearchPath() {
  // A bundle's own PATH does not reach the programs the wrapper runs.
  const char* bundled = std::getenv("MOCKTAIL_HOST_ENV");
  const char* path = std::getenv(bundled != nullptr && std::string(bundled) == "1"
                                     ? "MOCKTAIL_HOST_PATH"
                                     : "PATH");
  return path != nullptr ? path : "";
}

std::string FindOnHost(const std::string& program) {
  return launch::FindProgram(program, HostSearchPath());
}

std::string Size(int width, int height) {
  return width > 0 && height > 0
             ? std::to_string(width) + "×" + std::to_string(height)
             : "auto";
}

struct Wrapper {
  LaunchOptionsHost host;
  GtkWidget* tools = nullptr;
  GtkWidget* preview = nullptr;
  std::vector<std::pair<std::string, GtkWidget*>> buttons;
  bool showing = false;

  std::vector<std::string> Words(std::string* error = nullptr) const {
    std::vector<std::string> words;
    launch::SplitCommandLine(host.wrapper(), &words, error);
    return words;
  }
};

std::string Preview(const Wrapper& wrapper, bool* shown) {
  std::string line;
  bool any_variable = false;
  std::string error;
  std::vector<std::string> words = wrapper.Words(&error);
  std::vector<launch::Variable> variables =
      launch::ParseVariables(wrapper.host.variables());
  for (launch::Variable& variable : launch::TakeAssignments(&words)) {
    variables.push_back(std::move(variable));
  }
  for (const launch::Variable& variable : variables) {
    if (!variable.enabled) continue;
    any_variable = true;
    line += variable.name + '=' +
            (variable.value.empty()
                 ? std::string()
                 : launch::JoinCommandLine({variable.value})) +
            ' ';
  }
  *shown = any_variable || !wrapper.host.wrapper().empty();
  if (!error.empty()) return "It can't start: " + error;
  if (words.empty()) return line + "nightcap";
  const std::vector<std::string> wrapped =
      launch::WrapCommand(words, {"nightcap"});
  std::string missing = launch::MissingProgram(words, HostSearchPath());
  if (missing.empty() && FindOnHost(wrapped.front()).empty()) {
    missing = wrapped.front();
  }
  if (!missing.empty()) {
    return missing +
           " isn't installed, so the game starts without the wrapper";
  }
  return line + launch::JoinCommandLine(wrapped);
}

void ShowWrapper(Wrapper* wrapper) {
  wrapper->showing = true;
  std::string error;
  const std::vector<std::string> words = wrapper->Words(&error);
  std::string summary = "%command% marks where Nightcap goes; else it goes last";
  for (const auto& [name, button] : wrapper->buttons) {
    gtk_widget_set_sensitive(button, error.empty());
    if (name == "gamescope") {
      const auto options = launch::ReadGamescope(words);
      if (options) {
        gtk_widget_add_css_class(button, "suggested-action");
        summary = "gamescope  " + Size(options->width, options->height) + " → " +
                  Size(options->output_width, options->output_height);
      } else {
        gtk_widget_remove_css_class(button, "suggested-action");
      }
    } else {
      gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(button),
                                   launch::HasProgram(words, name));
    }
  }
  SetPlainText(wrapper->tools, "Start through", summary);
  bool shown = false;
  const std::string preview = Preview(*wrapper, &shown);
  SetPlainText(wrapper->preview, "The game starts as", preview);
  gtk_widget_set_visible(wrapper->preview, shown);
  wrapper->showing = false;
}

void OnToolToggled(GtkToggleButton* button, gpointer user_data) {
  auto* wrapper = static_cast<Wrapper*>(user_data);
  if (wrapper->showing) return;
  const char* name = gtk_button_get_label(GTK_BUTTON(button));
  wrapper->host.save_wrapper(launch::JoinCommandLine(launch::WithProgram(
      wrapper->Words(), name, gtk_toggle_button_get_active(button))));
}

struct GamescopeDialog {
  Wrapper* wrapper = nullptr;
  AdwDialog* dialog = nullptr;
  // Game width and height, then output width and height.
  AdwSpinRow* sizes[4] = {};
  AdwComboRow* scaler = nullptr;
  AdwSwitchRow* fullscreen = nullptr;
  GtkLabel* note = nullptr;
  // A scaler the file names that the list does not, such as integer.
  std::string unlisted;
  int screen_width = 0;
  int screen_height = 0;
};

int SpinValue(AdwSpinRow* row) {
  return static_cast<int>(adw_spin_row_get_value(row));
}

void CheckGamescope(GamescopeDialog* state) {
  const bool whole =
      (SpinValue(state->sizes[0]) > 0) == (SpinValue(state->sizes[1]) > 0) &&
      (SpinValue(state->sizes[2]) > 0) == (SpinValue(state->sizes[3]) > 0);
  adw_alert_dialog_set_response_enabled(ADW_ALERT_DIALOG(state->dialog), "save",
                                        whole);
  const guint chosen = adw_combo_row_get_selected(state->scaler);
  gtk_label_set_text(
      state->note,
      chosen < G_N_ELEMENTS(kScalerNotes) ? kScalerNotes[chosen] : "");
}

void OnGamescopeChanged(GObject*, GParamSpec*, gpointer user_data) {
  CheckGamescope(static_cast<GamescopeDialog*>(user_data));
}

void OnPreset(GtkButton* button, gpointer user_data) {
  auto* state = static_cast<GamescopeDialog*>(user_data);
  const int preset =
      GPOINTER_TO_INT(g_object_get_data(G_OBJECT(button), kDataKey));
  adw_spin_row_set_value(state->sizes[0], kPresets[preset][0]);
  adw_spin_row_set_value(state->sizes[1], kPresets[preset][1]);
}

void OnThisScreen(GtkButton*, gpointer user_data) {
  auto* state = static_cast<GamescopeDialog*>(user_data);
  adw_spin_row_set_value(state->sizes[2], state->screen_width);
  adw_spin_row_set_value(state->sizes[3], state->screen_height);
}

void OnGamescopeResponse(AdwAlertDialog*, const char* response,
                         gpointer user_data) {
  auto* state = static_cast<GamescopeDialog*>(user_data);
  const std::string answer = response;
  if (answer != "save" && answer != "remove") return;
  std::optional<launch::Gamescope> options;
  if (answer == "save") {
    options.emplace();
    options->width = SpinValue(state->sizes[0]);
    options->height = SpinValue(state->sizes[1]);
    options->output_width = SpinValue(state->sizes[2]);
    options->output_height = SpinValue(state->sizes[3]);
    const guint chosen = adw_combo_row_get_selected(state->scaler);
    options->scaler = chosen < G_N_ELEMENTS(kScalers) ? kScalers[chosen]
                                                      : state->unlisted;
    options->fullscreen = adw_switch_row_get_active(state->fullscreen);
  }
  state->wrapper->host.save_wrapper(launch::JoinCommandLine(
      launch::WithGamescope(state->wrapper->Words(), options)));
}

void ReadScreenSize(GtkWidget* widget, int* width, int* height) {
  GdkDisplay* display = gtk_widget_get_display(widget);
  GdkSurface* surface =
      gtk_native_get_surface(gtk_widget_get_native(widget));
  GdkMonitor* monitor =
      surface != nullptr
          ? gdk_display_get_monitor_at_surface(display, surface)
          : nullptr;
  if (monitor == nullptr) return;
  GdkRectangle area;
  gdk_monitor_get_geometry(monitor, &area);
  const double scale = gdk_monitor_get_scale(monitor);
  *width = static_cast<int>(area.width * scale + 0.5);
  *height = static_cast<int>(area.height * scale + 0.5);
}

void OnGamescopeClicked(GtkButton* button, gpointer user_data) {
  auto* wrapper = static_cast<Wrapper*>(user_data);
  const std::optional<launch::Gamescope> present =
      launch::ReadGamescope(wrapper->Words());
  AdwDialog* dialog = adw_alert_dialog_new(
      "gamescope",
      "Draws the game at one size and scales it to another. A 4:3 game size "
      "with Stretch gives stretched resolution. A size of 0 is left to "
      "gamescope.");
  auto* alert = ADW_ALERT_DIALOG(dialog);
  if (present) {
    adw_alert_dialog_add_response(alert, "remove", "Remove");
    adw_alert_dialog_set_response_appearance(alert, "remove",
                                             ADW_RESPONSE_DESTRUCTIVE);
  }
  adw_alert_dialog_add_responses(alert, "cancel", "Cancel", "save",
                                 present ? "Save" : "Add gamescope", nullptr);
  adw_alert_dialog_set_response_appearance(alert, "save",
                                           ADW_RESPONSE_SUGGESTED);
  adw_alert_dialog_set_default_response(alert, "save");
  adw_alert_dialog_set_close_response(alert, "cancel");

  GtkWidget* content = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
  auto* state = Attach(content, GamescopeDialog{});
  state->wrapper = wrapper;
  state->dialog = dialog;
  ReadScreenSize(GTK_WIDGET(button), &state->screen_width,
                 &state->screen_height);
  launch::Gamescope options = present.value_or(launch::Gamescope{});
  if (!present) {
    options.output_width = state->screen_width;
    options.output_height = state->screen_height;
    options.fullscreen = true;
  }

  GtkWidget* list = gtk_list_box_new();
  gtk_list_box_set_selection_mode(GTK_LIST_BOX(list), GTK_SELECTION_NONE);
  gtk_widget_add_css_class(list, "boxed-list");
  const char* titles[] = {"Game width", "Game height", "Output width",
                          "Output height"};
  const int values[] = {options.width, options.height, options.output_width,
                        options.output_height};
  for (int i = 0; i < 4; ++i) {
    GtkWidget* row = adw_spin_row_new_with_range(0, 16384, 1);
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(row), titles[i]);
    state->sizes[i] = ADW_SPIN_ROW(row);
    adw_spin_row_set_value(state->sizes[i], values[i]);
    g_signal_connect(row, "notify::value", G_CALLBACK(OnGamescopeChanged),
                     state);
    gtk_list_box_append(GTK_LIST_BOX(list), row);
    if (i == 1) {
      GtkWidget* presets = adw_preferences_row_new();
      gtk_list_box_row_set_activatable(GTK_LIST_BOX_ROW(presets), FALSE);
      GtkWidget* column = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
      gtk_widget_set_margin_top(column, 9);
      gtk_widget_set_margin_bottom(column, 9);
      gtk_widget_set_margin_start(column, 12);
      gtk_widget_set_margin_end(column, 12);
      GtkWidget* caption = gtk_label_new("4:3 game sizes");
      gtk_label_set_xalign(GTK_LABEL(caption), 0);
      gtk_box_append(GTK_BOX(column), caption);
      GtkWidget* box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
      gtk_box_set_homogeneous(GTK_BOX(box), TRUE);
      for (int preset = 0; preset < 3; ++preset) {
        GtkWidget* pick = gtk_button_new_with_label(
            Size(kPresets[preset][0], kPresets[preset][1]).c_str());
        g_object_set_data(G_OBJECT(pick), kDataKey, GINT_TO_POINTER(preset));
        g_signal_connect(pick, "clicked", G_CALLBACK(OnPreset), state);
        gtk_box_append(GTK_BOX(box), pick);
      }
      gtk_box_append(GTK_BOX(column), box);
      gtk_list_box_row_set_child(GTK_LIST_BOX_ROW(presets), column);
      gtk_list_box_append(GTK_LIST_BOX(list), presets);
    }
  }
  GtkWidget* screen = adw_action_row_new();
  adw_preferences_row_set_title(ADW_PREFERENCES_ROW(screen),
                                "Fill the output sizes");
  GtkWidget* fill = gtk_button_new_with_label("This screen");
  gtk_widget_set_valign(fill, GTK_ALIGN_CENTER);
  gtk_widget_set_sensitive(fill, state->screen_width > 0);
  g_signal_connect(fill, "clicked", G_CALLBACK(OnThisScreen), state);
  adw_action_row_add_suffix(ADW_ACTION_ROW(screen), fill);
  gtk_list_box_append(GTK_LIST_BOX(list), screen);

  GtkStringList* names = gtk_string_list_new(nullptr);
  for (const char* name : kScalerNames) gtk_string_list_append(names, name);
  guint chosen = 0;
  if (!options.scaler.empty()) {
    const auto* found =
        std::find(std::begin(kScalers), std::end(kScalers), options.scaler);
    chosen = static_cast<guint>(found - std::begin(kScalers));
    if (found == std::end(kScalers)) {
      state->unlisted = options.scaler;
      gtk_string_list_append(names, options.scaler.c_str());
    }
  }
  GtkWidget* scaler = adw_combo_row_new();
  state->scaler = ADW_COMBO_ROW(scaler);
  adw_preferences_row_set_title(ADW_PREFERENCES_ROW(scaler), "Scaling");
  adw_combo_row_set_model(state->scaler, G_LIST_MODEL(names));
  g_object_unref(names);
  adw_combo_row_set_selected(state->scaler, chosen);
  g_signal_connect(scaler, "notify::selected", G_CALLBACK(OnGamescopeChanged),
                   state);
  gtk_list_box_append(GTK_LIST_BOX(list), scaler);

  GtkWidget* fullscreen = adw_switch_row_new();
  state->fullscreen = ADW_SWITCH_ROW(fullscreen);
  adw_preferences_row_set_title(ADW_PREFERENCES_ROW(fullscreen), "Fullscreen");
  adw_switch_row_set_active(state->fullscreen, options.fullscreen);
  gtk_list_box_append(GTK_LIST_BOX(list), fullscreen);

  gtk_box_append(GTK_BOX(content), list);
  GtkWidget* note = gtk_label_new(nullptr);
  state->note = GTK_LABEL(note);
  gtk_label_set_wrap(state->note, TRUE);
  gtk_widget_add_css_class(note, "caption");
  gtk_widget_add_css_class(note, "dim-label");
  gtk_box_append(GTK_BOX(content), note);
  adw_alert_dialog_set_extra_child(alert, content);
  CheckGamescope(state);
  g_signal_connect(dialog, "response", G_CALLBACK(OnGamescopeResponse), state);
  adw_dialog_present(dialog, GTK_WIDGET(button));
}

struct Variables {
  LaunchOptionsHost host;
  GtkWidget* row = nullptr;
  std::vector<GtkWidget*> children;
  std::string shown;
  bool filled = false;
};

struct Item {
  Variables* list = nullptr;
  int index = 0;
  launch::Variable variable;
};

struct Editor {
  Variables* list = nullptr;
  int index = -1;
  bool enabled = true;
  AdwDialog* dialog = nullptr;
  GtkWidget* name = nullptr;
  GtkWidget* value = nullptr;
  bool splitting = false;
};

void CheckVariable(Editor* editor) {
  const std::string name =
      gtk_editable_get_text(GTK_EDITABLE(editor->name));
  const bool valid = launch::IsVariableName(name);
  auto* alert = ADW_ALERT_DIALOG(editor->dialog);
  adw_alert_dialog_set_response_enabled(alert, "save", valid);
  std::string note =
      "Passed as written, without quotes or $ expansion. Applies the next "
      "time the game starts.";
  if (name.empty()) {
    note = "Give the variable a name";
  } else if (!valid) {
    note = "Use letters, digits and _, and don't start with a digit";
  } else if (launch::IsManagedVariable(name)) {
    note = "Nightcap or your desktop already sets " + name +
           " for the game; this replaces it.";
  }
  adw_alert_dialog_set_body(alert, note.c_str());
}

void OnNameChanged(GtkEditable* name, gpointer user_data) {
  auto* editor = static_cast<Editor*>(user_data);
  if (editor->splitting) return;
  const std::string text = gtk_editable_get_text(name);
  // A pasted NAME=value fills both fields, and a typed = moves on to the value.
  if (const std::size_t equals = text.find('=');
      equals != std::string::npos) {
    editor->splitting = true;
    if (equals + 1 < text.size()) {
      gtk_editable_set_text(GTK_EDITABLE(editor->value),
                            text.substr(equals + 1).c_str());
    }
    gtk_editable_set_text(name, text.substr(0, equals).c_str());
    gtk_widget_grab_focus(editor->value);
    gtk_editable_set_position(GTK_EDITABLE(editor->value), -1);
    editor->splitting = false;
  }
  CheckVariable(editor);
}

void OnVariableResponse(AdwAlertDialog*, const char* response,
                        gpointer user_data) {
  auto* editor = static_cast<Editor*>(user_data);
  if (std::string(response) != "save") return;
  launch::Variable variable;
  variable.name = gtk_editable_get_text(GTK_EDITABLE(editor->name));
  variable.value = gtk_editable_get_text(GTK_EDITABLE(editor->value));
  std::replace(variable.value.begin(), variable.value.end(), '\n', ' ');
  variable.enabled = editor->enabled;
  const LaunchOptionsHost& host = editor->list->host;
  host.save_variables(
      launch::EditVariables(host.variables(), editor->index, &variable));
}

void EditVariable(Variables* list, int index, const launch::Variable* current,
                  GtkWidget* parent) {
  const std::string heading =
      current != nullptr ? "Edit " + current->name : "Add a Variable";
  AdwDialog* dialog = NewAlertDialog(
      heading.c_str(), "", "cancel", "Cancel", "save",
      current != nullptr ? "Save" : "Add variable", ADW_RESPONSE_SUGGESTED,
      "save");
  GtkWidget* fields = gtk_list_box_new();
  gtk_list_box_set_selection_mode(GTK_LIST_BOX(fields), GTK_SELECTION_NONE);
  gtk_widget_add_css_class(fields, "boxed-list");
  auto* editor = Attach(fields, Editor{list, index,
                                       current == nullptr || current->enabled,
                                       dialog});
  for (GtkWidget** entry : {&editor->name, &editor->value}) {
    *entry = adw_entry_row_new();
    adw_entry_row_set_activates_default(ADW_ENTRY_ROW(*entry), TRUE);
    gtk_list_box_append(GTK_LIST_BOX(fields), *entry);
  }
  adw_preferences_row_set_title(ADW_PREFERENCES_ROW(editor->name),
                                "Name, such as RADV_PERFTEST");
  adw_preferences_row_set_title(ADW_PREFERENCES_ROW(editor->value),
                                "Value, such as gpl");
  if (current != nullptr) {
    gtk_editable_set_text(GTK_EDITABLE(editor->name), current->name.c_str());
    gtk_editable_set_text(GTK_EDITABLE(editor->value), current->value.c_str());
  }
  g_signal_connect(editor->name, "changed", G_CALLBACK(OnNameChanged), editor);
  adw_alert_dialog_set_extra_child(ADW_ALERT_DIALOG(dialog), fields);
  CheckVariable(editor);
  g_signal_connect(dialog, "response", G_CALLBACK(OnVariableResponse), editor);
  adw_dialog_present(dialog, parent);
}

void OnAddVariable(GtkButton* button, gpointer user_data) {
  EditVariable(static_cast<Variables*>(user_data), -1, nullptr,
               GTK_WIDGET(button));
}

void OnEditVariable(GtkButton* button, gpointer user_data) {
  const Item* item = static_cast<Item*>(user_data);
  EditVariable(item->list, item->index, &item->variable,
               item->list->row);
}

// Saving rebuilds the rows, which frees `item`: read it first.
void OnRemoveVariable(GtkButton*, gpointer user_data) {
  const Item* item = static_cast<Item*>(user_data);
  const LaunchOptionsHost& host = item->list->host;
  host.save_variables(
      launch::EditVariables(host.variables(), item->index, nullptr));
}

void OnVariableSwitched(GObject* toggle, GParamSpec*, gpointer user_data) {
  const Item* item = static_cast<Item*>(user_data);
  launch::Variable variable = item->variable;
  variable.enabled = gtk_switch_get_active(GTK_SWITCH(toggle));
  // A save that fails leaves the text as it was; the switch must still go back.
  item->list->filled = false;
  const LaunchOptionsHost& host = item->list->host;
  host.save_variables(
      launch::EditVariables(host.variables(), item->index, &variable));
}

GtkWidget* RowButton(const char* icon, const std::string& label) {
  GtkWidget* button = gtk_button_new_from_icon_name(icon);
  gtk_widget_add_css_class(button, "flat");
  gtk_widget_set_valign(button, GTK_ALIGN_CENTER);
  gtk_widget_set_tooltip_text(button, label.c_str());
  gtk_accessible_update_property(GTK_ACCESSIBLE(button),
                                 GTK_ACCESSIBLE_PROPERTY_LABEL, label.c_str(),
                                 -1);
  return button;
}

void ShowVariables(Variables* list) {
  const std::string text = list->host.variables();
  if (list->filled && text == list->shown) return;
  list->filled = true;
  list->shown = text;
  auto* expander = ADW_EXPANDER_ROW(list->row);
  for (GtkWidget* child : list->children) {
    adw_expander_row_remove(expander, child);
  }
  list->children.clear();

  std::vector<std::string> problems;
  const std::vector<launch::Variable> variables =
      launch::ParseVariables(text, &problems);
  int index = 0;
  int on = 0;
  for (const launch::Variable& variable : variables) {
    GtkWidget* row = adw_action_row_new();
    SetPlainText(row, variable.name + '=' + variable.value, "");
    adw_action_row_set_title_lines(ADW_ACTION_ROW(row), 2);
    auto* item = Attach(row, Item{list, index++, variable});
    on += variable.enabled ? 1 : 0;

    GtkWidget* toggle = gtk_switch_new();
    gtk_widget_set_valign(toggle, GTK_ALIGN_CENTER);
    gtk_switch_set_active(GTK_SWITCH(toggle), variable.enabled);
    const std::string pass = "Pass " + variable.name + " to the game";
    gtk_accessible_update_property(GTK_ACCESSIBLE(toggle),
                                   GTK_ACCESSIBLE_PROPERTY_LABEL, pass.c_str(),
                                   -1);
    g_signal_connect(toggle, "notify::active", G_CALLBACK(OnVariableSwitched),
                     item);
    adw_action_row_add_prefix(ADW_ACTION_ROW(row), toggle);

    if (launch::IsManagedVariable(variable.name)) {
      GtkWidget* mark = gtk_label_new("Replaces Nightcap's");
      gtk_widget_add_css_class(mark, "dim-label");
      gtk_widget_add_css_class(mark, "caption");
      adw_action_row_add_suffix(ADW_ACTION_ROW(row), mark);
    }
    GtkWidget* edit =
        RowButton("document-edit-symbolic", "Edit " + variable.name);
    g_signal_connect(edit, "clicked", G_CALLBACK(OnEditVariable), item);
    adw_action_row_add_suffix(ADW_ACTION_ROW(row), edit);
    GtkWidget* remove =
        RowButton("user-trash-symbolic", "Remove " + variable.name);
    g_signal_connect(remove, "clicked", G_CALLBACK(OnRemoveVariable), item);
    adw_action_row_add_suffix(ADW_ACTION_ROW(row), remove);

    adw_expander_row_add_row(expander, row);
    list->children.push_back(row);
  }

  const int count = static_cast<int>(variables.size());
  std::string summary =
      "Driver and library settings, such as RADV_PERFTEST";
  if (count > 0) {
    summary = on == count ? std::to_string(count) + " set"
                          : std::to_string(on) + " of " +
                                std::to_string(count) + " on";
  }
  for (const std::string& problem : problems) {
    summary += "\nIn config.yaml, " + problem + ", so the game doesn't get it.";
  }
  SetPlainText(list->row, "Environment variables", summary);
  adw_expander_row_set_enable_expansion(expander, count > 0);
}

}  // namespace

std::function<void()> AddWrapperRows(AdwPreferencesGroup* group,
                                     GtkEditable* field,
                                     LaunchOptionsHost host) {
  GtkWidget* tools = adw_action_row_new();
  auto* wrapper = Attach(tools, Wrapper{});
  wrapper->host = std::move(host);
  wrapper->tools = tools;
  GtkWidget* box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
  gtk_widget_set_valign(box, GTK_ALIGN_CENTER);
  for (const char* name : launch::kOfferedWrappers) {
    if (FindOnHost(name).empty()) continue;
    const bool scope = std::string(name) == "gamescope";
    GtkWidget* button = scope ? gtk_button_new_with_label(name)
                              : gtk_toggle_button_new_with_label(name);
    g_signal_connect(button, scope ? "clicked" : "toggled",
                     scope ? G_CALLBACK(OnGamescopeClicked)
                           : G_CALLBACK(OnToolToggled),
                     wrapper);
    gtk_box_append(GTK_BOX(box), button);
    wrapper->buttons.emplace_back(name, button);
  }
  adw_action_row_add_suffix(ADW_ACTION_ROW(tools), box);
  gtk_widget_set_visible(tools, !wrapper->buttons.empty());
  adw_preferences_group_add(group, tools);

  wrapper->preview = adw_action_row_new();
  gtk_widget_add_css_class(wrapper->preview, "property");
  adw_preferences_group_add(group, wrapper->preview);

  g_signal_connect(field, "changed",
                   G_CALLBACK(+[](GtkEditable*, gpointer data) {
                     ShowWrapper(static_cast<Wrapper*>(data));
                   }),
                   wrapper);
  return [wrapper] { ShowWrapper(wrapper); };
}

GtkWidget* NewVariablesRow(LaunchOptionsHost host,
                           std::function<void()>* refresh) {
  GtkWidget* row = adw_expander_row_new();
  auto* list = Attach(row, Variables{});
  list->host = std::move(host);
  list->row = row;
  GtkWidget* add = gtk_button_new_with_label("Add variable");
  gtk_widget_set_valign(add, GTK_ALIGN_CENTER);
  g_signal_connect(add, "clicked", G_CALLBACK(OnAddVariable), list);
  adw_expander_row_add_suffix(ADW_EXPANDER_ROW(row), add);
  *refresh = [list] { ShowVariables(list); };
  return row;
}

}
