#include "plugins_page.h"

#include <adwaita.h>

#include <algorithm>
#include <string>
#include <utility>
#include <vector>

#include "accessible_rows.h"
#include "launcher_pages.h"
#include "plugins/capability.h"
#include "plugins/prefs.h"
#include "ui/plugins_page_model.h"

namespace mocktail {
namespace ui {
namespace {

namespace plugins = nightcap::plugins;
using nlohmann::json;

constexpr char kPageKey[] = "nightcap-plugins-page";

struct Page {
  PluginsPageHost host;
  PluginsDocument document;
  std::string load_error;
  AdwNavigationView* nav = nullptr;
  GtkWidget* list = nullptr;
  GtkWidget* detail = nullptr;
  GtkWidget* chip = nullptr;
  // Whether the open plugin's page shows the "Review…" row.
  bool review_shown = false;
  std::string open_id;
  guint refresh_source = 0;
  // Set while a row is changed by code, so its handler doesn't write.
  bool updating = false;
  // An import is being copied and checked off the main thread.
  bool importing = false;

  explicit Page(PluginsPageHost from)
      : host(std::move(from)), document(host.plugins_dir, host.storage_dir) {}
  ~Page() {
    if (refresh_source != 0) g_source_remove(refresh_source);
  }
};

// What a row's handler acts on, freed with the row.
struct Target {
  Target(Page* page, std::string id, std::string key = {})
      : page(page), id(std::move(id)), key(std::move(key)) {}
  Page* page;
  std::string id;
  std::string key;
  std::vector<std::string> values;
};

Target* Attach(gpointer object, Target target) {
  auto* data = new Target(std::move(target));
  g_object_set_data_full(G_OBJECT(object), "nightcap-target", data,
                         [](gpointer p) { delete static_cast<Target*>(p); });
  return data;
}

Target* TargetOf(gpointer object) {
  return static_cast<Target*>(g_object_get_data(G_OBJECT(object), "nightcap-target"));
}

void Clear(GtkWidget* box) {
  while (GtkWidget* child = gtk_widget_get_first_child(box)) {
    gtk_box_remove(GTK_BOX(box), child);
  }
}

// Plugin text is untrusted: never markup.
void Titled(GtkWidget* row, const std::string& title, const std::string& subtitle = "") {
  adw_preferences_row_set_use_markup(ADW_PREFERENCES_ROW(row), FALSE);
  adw_preferences_row_set_title(ADW_PREFERENCES_ROW(row), title.c_str());
  if (ADW_IS_ACTION_ROW(row) && !subtitle.empty()) {
    adw_action_row_set_subtitle(ADW_ACTION_ROW(row), subtitle.c_str());
  }
}

GtkWidget* Group(const char* title, const char* description = nullptr) {
  GtkWidget* group = adw_preferences_group_new();
  if (title != nullptr) adw_preferences_group_set_title(ADW_PREFERENCES_GROUP(group), title);
  if (description != nullptr) {
    adw_preferences_group_set_description(ADW_PREFERENCES_GROUP(group), description);
  }
  return group;
}

void Add(GtkWidget* group, GtkWidget* row) {
  adw_preferences_group_add(ADW_PREFERENCES_GROUP(group), row);
}

GtkWidget* Label(const std::string& text, const char* css = nullptr) {
  GtkWidget* label = gtk_label_new(text.c_str());
  gtk_label_set_xalign(GTK_LABEL(label), 0);
  gtk_label_set_wrap(GTK_LABEL(label), TRUE);
  if (css != nullptr) gtk_widget_add_css_class(label, css);
  return label;
}

void StyleChip(GtkWidget* chip, PluginStatus status) {
  gtk_label_set_text(GTK_LABEL(chip), std::string(PluginStatusLabel(status)).c_str());
  for (const char* tone : {"ok", "warn", "error"}) gtk_widget_remove_css_class(chip, tone);
  const char* tone = status == PluginStatus::kRunning         ? "ok"
                     : status == PluginStatus::kNeedsApproval ? "warn"
                     : status == PluginStatus::kFailed        ? "error"
                                                              : nullptr;
  if (tone != nullptr) gtk_widget_add_css_class(chip, tone);
}

GtkWidget* Chip(PluginStatus status) {
  GtkWidget* chip = gtk_label_new("");
  gtk_widget_add_css_class(chip, "status-badge");
  gtk_widget_set_valign(chip, GTK_ALIGN_CENTER);
  StyleChip(chip, status);
  return chip;
}

GtkWidget* Button(const char* label, GCallback clicked, gpointer data) {
  GtkWidget* button = gtk_button_new_with_label(label);
  gtk_widget_set_valign(button, GTK_ALIGN_CENTER);
  g_signal_connect(button, "clicked", clicked, data);
  return button;
}

// Scrolls `box` in the same clamp as the other pages.
GtkWidget* Scroller(GtkWidget* box) {
  gtk_widget_set_margin_top(box, nightcap::ui::kPageMarginTop);
  gtk_widget_set_margin_bottom(box, nightcap::ui::kPageMarginTop);
  gtk_widget_set_margin_start(box, nightcap::ui::kPageMargin);
  gtk_widget_set_margin_end(box, nightcap::ui::kPageMargin);
  GtkWidget* clamp = adw_clamp_new();
  adw_clamp_set_maximum_size(ADW_CLAMP(clamp), nightcap::ui::kPageMaxWidth);
  adw_clamp_set_tightening_threshold(ADW_CLAMP(clamp),
                                     nightcap::ui::kPageMaxWidth);
  adw_clamp_set_child(ADW_CLAMP(clamp), box);
  GtkWidget* scroller = gtk_scrolled_window_new();
  gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroller), GTK_POLICY_NEVER,
                                 GTK_POLICY_AUTOMATIC);
  gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroller), clamp);
  return scroller;
}

GtkWindow* WindowOf(Page* page) {
  return GTK_WINDOW(gtk_widget_get_root(GTK_WIDGET(page->nav)));
}

void Present(Page* page, AdwDialog* dialog) {
  adw_dialog_present(dialog, GTK_WIDGET(page->nav));
}

void FillList(Page* page);
void FillDetail(Page* page);
void OpenPlugin(Page* page, const std::string& id);
void ShowApproval(Page* page, const std::string& id);
void ShowInstall(Page* page, StagedPlugin staged);

void Rebuild(Page* page) {
  FillList(page);
  if (page->detail == nullptr) return;
  if (page->document.Find(page->open_id) == nullptr) {
    adw_navigation_view_pop(page->nav);
    return;
  }
  FillDetail(page);
}

gboolean OnRefresh(gpointer data) {
  auto* page = static_cast<Page*>(data);
  page->refresh_source = 0;
  page->load_error.clear();
  page->document.Load(&page->load_error);
  Rebuild(page);
  return G_SOURCE_REMOVE;
}

// Deferred: a row must not be destroyed inside its own handler.
void RefreshSoon(Page* page) {
  if (page->refresh_source == 0) page->refresh_source = g_idle_add(OnRefresh, page);
}

void Report(Page* page, bool ok, const std::string& error) {
  if (!ok) page->host.show_error(error);
}

void OnFolderLaunched(GObject* source, GAsyncResult* result, gpointer data) {
  GError* error = nullptr;
  if (!gtk_file_launcher_launch_finish(GTK_FILE_LAUNCHER(source), result, &error)) {
    auto* nav = static_cast<GObject*>(data);
    auto* page = static_cast<Page*>(g_object_get_data(nav, kPageKey));
    if (page != nullptr && !g_error_matches(error, GTK_DIALOG_ERROR, GTK_DIALOG_ERROR_DISMISSED)) {
      page->host.show_error(error->message);
    }
    g_error_free(error);
  }
  g_object_unref(data);
}

void OpenFolder(Page* page, const std::filesystem::path& folder) {
  GFile* file = g_file_new_for_path(folder.c_str());
  GtkFileLauncher* launcher = gtk_file_launcher_new(file);
  gtk_file_launcher_launch(launcher, WindowOf(page), nullptr, OnFolderLaunched,
                           g_object_ref(page->nav));
  g_object_unref(launcher);
  g_object_unref(file);
}

struct NewPlugin {
  Page* page;
  GtkWidget* name;
  GtkWidget* id;
  bool id_edited = false;
  bool suggesting = false;
};

void UpdateCreate(NewPlugin* form, AdwAlertDialog* dialog) {
  const std::string name = gtk_editable_get_text(GTK_EDITABLE(form->name));
  const std::string id = gtk_editable_get_text(GTK_EDITABLE(form->id));
  adw_alert_dialog_set_response_enabled(dialog, "create",
                                        !name.empty() && plugins::IsValidPluginId(id));
}

void OnNewNameChanged(GtkEditable*, gpointer data) {
  auto* dialog = ADW_ALERT_DIALOG(data);
  auto* form = static_cast<NewPlugin*>(g_object_get_data(G_OBJECT(dialog), "form"));
  if (!form->id_edited) {
    form->suggesting = true;
    gtk_editable_set_text(
        GTK_EDITABLE(form->id),
        SuggestPluginId(gtk_editable_get_text(GTK_EDITABLE(form->name))).c_str());
    form->suggesting = false;
  }
  UpdateCreate(form, dialog);
}

void OnNewIdChanged(GtkEditable*, gpointer data) {
  auto* dialog = ADW_ALERT_DIALOG(data);
  auto* form = static_cast<NewPlugin*>(g_object_get_data(G_OBJECT(dialog), "form"));
  if (!form->suggesting) form->id_edited = true;
  UpdateCreate(form, dialog);
}

void OnNewResponse(AdwAlertDialog* dialog, const char* response, gpointer) {
  if (std::string_view(response) != "create") return;
  auto* form = static_cast<NewPlugin*>(g_object_get_data(G_OBJECT(dialog), "form"));
  Page* page = form->page;
  std::string error;
  const auto id = page->document.Create(gtk_editable_get_text(GTK_EDITABLE(form->name)),
                                        gtk_editable_get_text(GTK_EDITABLE(form->id)), &error);
  if (!id) {
    page->host.show_error("Can't create the plugin: " + error);
    return;
  }
  RefreshSoon(page);
  OpenFolder(page, page->host.plugins_dir / *id);
  page->host.toast("Created. Its folder is open; switch it on to run it.");
}

void OnNewPlugin(GtkButton*, gpointer data) {
  auto* page = static_cast<Page*>(data);
  AdwDialog* dialog = adw_alert_dialog_new(
      "New plugin", "Nightcap writes the TypeScript starter into its own folder.");
  auto* form = new NewPlugin{page, adw_entry_row_new(), adw_entry_row_new()};
  g_object_set_data_full(G_OBJECT(dialog), "form", form,
                         [](gpointer p) { delete static_cast<NewPlugin*>(p); });
  Titled(form->name, "Name");
  Titled(form->id, "Folder name");
  GtkWidget* rows = gtk_list_box_new();
  gtk_list_box_set_selection_mode(GTK_LIST_BOX(rows), GTK_SELECTION_NONE);
  gtk_widget_add_css_class(rows, "boxed-list");
  gtk_list_box_append(GTK_LIST_BOX(rows), form->name);
  gtk_list_box_append(GTK_LIST_BOX(rows), form->id);
  adw_alert_dialog_set_extra_child(ADW_ALERT_DIALOG(dialog), rows);
  adw_alert_dialog_add_responses(ADW_ALERT_DIALOG(dialog), "cancel", "Cancel", "create",
                                 "Create", nullptr);
  adw_alert_dialog_set_response_appearance(ADW_ALERT_DIALOG(dialog), "create",
                                           ADW_RESPONSE_SUGGESTED);
  adw_alert_dialog_set_response_enabled(ADW_ALERT_DIALOG(dialog), "create", FALSE);
  adw_alert_dialog_set_default_response(ADW_ALERT_DIALOG(dialog), "create");
  adw_alert_dialog_set_close_response(ADW_ALERT_DIALOG(dialog), "cancel");
  g_signal_connect(form->name, "changed", G_CALLBACK(OnNewNameChanged), dialog);
  g_signal_connect(form->id, "changed", G_CALLBACK(OnNewIdChanged), dialog);
  g_signal_connect(dialog, "response", G_CALLBACK(OnNewResponse), nullptr);
  Present(page, dialog);
}

// Copying, unzipping and scanning up to 64 MiB runs on a worker, on its own
// document: the page's is reloaded on the main thread meanwhile.
struct StageJob {
  std::filesystem::path plugins_dir;
  std::filesystem::path storage_dir;
  std::string source;
  std::optional<StagedPlugin> staged;
  std::string error;
  ~StageJob() {
    if (staged) PluginsDocument::Discard(*staged);
  }
};

void StageInThread(GTask* task, gpointer, gpointer data, GCancellable*) {
  auto* job = static_cast<StageJob*>(data);
  PluginsDocument document(job->plugins_dir, job->storage_dir);
  job->staged = document.Stage(job->source, &job->error);
  g_task_return_boolean(task, TRUE);
}

void OnStaged(GObject* nav, GAsyncResult* result, gpointer) {
  auto* job = static_cast<StageJob*>(g_task_get_task_data(G_TASK(result)));
  auto* page = static_cast<Page*>(g_object_get_data(nav, kPageKey));
  if (page == nullptr) return;
  page->importing = false;
  RefreshSoon(page);
  if (!job->staged) {
    page->host.show_error("Can't import it: " + job->error);
    return;
  }
  StagedPlugin staged = std::move(*job->staged);
  job->staged.reset();
  ShowInstall(page, std::move(staged));
}

void Imported(Page* page, GFile* file) {
  char* path = g_file_get_path(file);
  if (path == nullptr) {
    page->host.show_error("Only local files can be imported.");
    return;
  }
  auto* job = new StageJob{page->host.plugins_dir, page->host.storage_dir, path, {}, {}};
  g_free(path);
  page->importing = true;
  RefreshSoon(page);
  // The nav owns the page; the task's ref keeps both alive if the window closes.
  GTask* task = g_task_new(page->nav, nullptr, OnStaged, nullptr);
  g_task_set_task_data(task, job, [](gpointer p) { delete static_cast<StageJob*>(p); });
  g_task_run_in_thread(task, StageInThread);
  g_object_unref(task);
}

void OnImportPicked(GObject* source, GAsyncResult* result, gpointer data) {
  auto* nav = static_cast<GObject*>(data);
  auto* page = static_cast<Page*>(g_object_get_data(nav, kPageKey));
  GtkFileDialog* dialog = GTK_FILE_DIALOG(source);
  const bool folder = g_object_get_data(source, "folder") != nullptr;
  GError* error = nullptr;
  GFile* file = folder ? gtk_file_dialog_select_folder_finish(dialog, result, &error)
                       : gtk_file_dialog_open_finish(dialog, result, &error);
  if (file != nullptr) {
    if (page != nullptr) Imported(page, file);
    g_object_unref(file);
  } else {
    if (page != nullptr && !g_error_matches(error, GTK_DIALOG_ERROR, GTK_DIALOG_ERROR_DISMISSED)) {
      page->host.show_error(error->message);
    }
    g_clear_error(&error);
  }
  g_object_unref(nav);
}

void Pick(Page* page, bool folder) {
  GtkFileDialog* dialog = gtk_file_dialog_new();
  gtk_file_dialog_set_title(dialog, folder ? "Import a plugin folder" : "Import a plugin .zip");
  if (folder) {
    g_object_set_data(G_OBJECT(dialog), "folder", GINT_TO_POINTER(1));
    gtk_file_dialog_select_folder(dialog, WindowOf(page), nullptr, OnImportPicked,
                                  g_object_ref(page->nav));
  } else {
    GtkFileFilter* zips = gtk_file_filter_new();
    gtk_file_filter_set_name(zips, "Zip archives");
    gtk_file_filter_add_suffix(zips, "zip");
    GListStore* filters = g_list_store_new(GTK_TYPE_FILE_FILTER);
    g_list_store_append(filters, zips);
    gtk_file_dialog_set_filters(dialog, G_LIST_MODEL(filters));
    g_object_unref(filters);
    g_object_unref(zips);
    gtk_file_dialog_open(dialog, WindowOf(page), nullptr, OnImportPicked,
                         g_object_ref(page->nav));
  }
  g_object_unref(dialog);
}

void OnImportZip(GtkButton*, gpointer data) { Pick(static_cast<Page*>(data), false); }
void OnImportFolder(GtkButton*, gpointer data) { Pick(static_cast<Page*>(data), true); }

void OnResetResponse(AdwAlertDialog*, const char* response, gpointer data) {
  if (std::string_view(response) != "reset") return;
  auto* page = static_cast<Page*>(data);
  std::string error;
  Report(page, page->document.ResetState(&error), error);
  RefreshSoon(page);
}

void OnReset(GtkButton*, gpointer data) {
  auto* page = static_cast<Page*>(data);
  AdwDialog* dialog = adw_alert_dialog_new(
      "Reset plugin settings?",
      "Every plugin is switched off and its permissions are forgotten. Their files, "
      "preferences and saved data stay.");
  adw_alert_dialog_add_responses(ADW_ALERT_DIALOG(dialog), "cancel", "Cancel", "reset",
                                 "Reset", nullptr);
  adw_alert_dialog_set_response_appearance(ADW_ALERT_DIALOG(dialog), "reset",
                                           ADW_RESPONSE_DESTRUCTIVE);
  adw_alert_dialog_set_close_response(ADW_ALERT_DIALOG(dialog), "cancel");
  g_signal_connect(dialog, "response", G_CALLBACK(OnResetResponse), page);
  Present(page, dialog);
}

void OnPluginActivated(AdwActionRow* row, gpointer) {
  Target* target = TargetOf(row);
  OpenPlugin(target->page, target->id);
}

void FillList(Page* page) {
  GtkWidget* box = page->list;
  Clear(box);
  if (!page->load_error.empty()) {
    GtkWidget* group = Group("Plugin settings can't be read");
    GtkWidget* row = adw_action_row_new();
    Titled(row, "No plugin runs until they're reset", page->load_error);
    adw_action_row_add_suffix(ADW_ACTION_ROW(row), Button("Reset…", G_CALLBACK(OnReset), page));
    Add(group, row);
    gtk_box_append(GTK_BOX(box), group);
  }

  GtkWidget* installed = Group("Installed");
  if (page->document.plugins().empty()) {
    GtkWidget* row = adw_action_row_new();
    Titled(row, "No plugins yet", "Create one, or import a folder or .zip someone shared.");
    Add(installed, row);
  }
  for (const PluginEntry& entry : page->document.plugins()) {
    GtkWidget* row = adw_action_row_new();
    const std::string subtitle =
        entry.manifest ? entry.manifest->version + " · " + entry.manifest->author : entry.error;
    Titled(row, entry.name(), subtitle);
    adw_action_row_set_subtitle_lines(ADW_ACTION_ROW(row), 1);
    adw_action_row_add_suffix(ADW_ACTION_ROW(row), Chip(entry.status));
    adw_action_row_add_suffix(ADW_ACTION_ROW(row), gtk_image_new_from_icon_name("nightcap-go-next-symbolic"));
    gtk_list_box_row_set_activatable(GTK_LIST_BOX_ROW(row), TRUE);
    Attach(row, {page, entry.id});
    g_signal_connect(row, "activated", G_CALLBACK(OnPluginActivated), nullptr);
    Add(installed, row);
  }
  gtk_box_append(GTK_BOX(box), installed);

  GtkWidget* add = Group("Add plugins");
  GtkWidget* create = adw_action_row_new();
  Titled(create, "New plugin", "Starts from the TypeScript starter and opens its folder.");
  adw_action_row_add_suffix(ADW_ACTION_ROW(create),
                            Button("Create…", G_CALLBACK(OnNewPlugin), page));
  Add(add, create);
  GtkWidget* import = adw_action_row_new();
  Titled(import, "Import a plugin",
         page->importing ? "Checking it…"
                         : "A plugin folder, or a .zip of one. You see what it can do first.");
  GtkWidget* buttons = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
  gtk_widget_set_sensitive(buttons, !page->importing);
  gtk_box_append(GTK_BOX(buttons), Button("Folder…", G_CALLBACK(OnImportFolder), page));
  gtk_box_append(GTK_BOX(buttons), Button("Zip…", G_CALLBACK(OnImportZip), page));
  adw_action_row_add_suffix(ADW_ACTION_ROW(import), buttons);
  Add(add, import);
  gtk_box_append(GTK_BOX(box), add);
}

std::string CanDoList(const std::vector<plugins::Capability>& capabilities) {
  std::string text;
  for (plugins::Capability capability : capabilities) {
    text += "\n• " + std::string(plugins::Describe(capability).sentence);
  }
  return text;
}

// Owned by the dialog: closing it any way but Install deletes the staged copy.
struct InstallPrompt {
  Page* page;
  StagedPlugin staged;
  bool installed = false;
  ~InstallPrompt() {
    if (!installed) PluginsDocument::Discard(staged);
  }
};

void OnInstallResponse(AdwAlertDialog* dialog, const char* response, gpointer) {
  auto* prompt = static_cast<InstallPrompt*>(g_object_get_data(G_OBJECT(dialog), "prompt"));
  if (std::string_view(response) != "install") return;
  std::string error;
  prompt->installed = prompt->page->document.Install(prompt->staged, &error);
  Report(prompt->page, prompt->installed, error);
  if (prompt->installed) prompt->page->host.toast("Installed. It starts with Nightcap.");
  RefreshSoon(prompt->page);
}

void ShowInstall(Page* page, StagedPlugin staged) {
  const plugins::Manifest& manifest = staged.manifest;
  const std::string heading = "Install " + manifest.name + "?";
  std::string body = manifest.version + " by " + manifest.author + "\n\n";
  body += manifest.capabilities.empty() ? "It asks for no permissions."
                                        : "What it can do:" +
                                              CanDoList(manifest.capabilities);
  // Every flag, in a scrolling box: a flags.json may hold up to 1024.
  GtkWidget* flag_list = nullptr;
  if (!staged.flags.empty()) {
    const std::size_t count = staged.flags.size();
    body += "\n\nAt the next launch it sets " + std::to_string(count) +
            (count == 1 ? " FastFlag, shown below." : " FastFlags, shown below.");
    std::string flags;
    for (const auto& [name, value] : staged.flags) {
      flags += (flags.empty() ? "" : "\n") + name + " = " + value;
    }
    GtkWidget* label = gtk_label_new(flags.c_str());
    gtk_label_set_use_markup(GTK_LABEL(label), FALSE);
    gtk_label_set_wrap(GTK_LABEL(label), TRUE);
    gtk_label_set_wrap_mode(GTK_LABEL(label), PANGO_WRAP_WORD_CHAR);
    gtk_label_set_xalign(GTK_LABEL(label), 0);
    gtk_label_set_yalign(GTK_LABEL(label), 0);
    gtk_widget_add_css_class(label, "monospace");
    gtk_widget_set_margin_start(label, 8);
    gtk_widget_set_margin_end(label, 8);
    flag_list = gtk_scrolled_window_new();
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(flag_list), GTK_POLICY_NEVER,
                                   GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(flag_list), 180);
    gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(flag_list), TRUE);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(flag_list), label);
    gtk_widget_add_css_class(flag_list, "card");
  }
  const bool suspicious = !staged.findings.empty();
  if (suspicious) {
    body += "\n\nIts code does things a plugin shouldn't need:";
    for (const CodeFinding& finding : staged.findings) {
      body += "\n• " + finding.file + ", line " + std::to_string(finding.line) + ": " +
              finding.what;
    }
    body += "\n\nInstall it only if you trust where it came from.";
  }
  if (staged.leftovers) {
    body += "\n\nA plugin removed earlier left data under " + manifest.id +
            ". Installing clears it.";
  }
  AdwDialog* dialog = adw_alert_dialog_new(heading.c_str(), body.c_str());
  if (flag_list != nullptr) adw_alert_dialog_set_extra_child(ADW_ALERT_DIALOG(dialog), flag_list);
  g_object_set_data_full(G_OBJECT(dialog), "prompt",
                         new InstallPrompt{page, std::move(staged)},
                         [](gpointer p) { delete static_cast<InstallPrompt*>(p); });
  auto* alert = ADW_ALERT_DIALOG(dialog);
  adw_alert_dialog_add_responses(alert, "cancel", "Cancel", "install", "Install", nullptr);
  adw_alert_dialog_set_response_appearance(
      alert, "install", suspicious ? ADW_RESPONSE_DESTRUCTIVE : ADW_RESPONSE_SUGGESTED);
  adw_alert_dialog_set_default_response(alert, suspicious ? "cancel" : "install");
  adw_alert_dialog_set_close_response(alert, "cancel");
  g_signal_connect(dialog, "response", G_CALLBACK(OnInstallResponse), nullptr);
  Present(page, dialog);
}

void OnApprovalResponse(AdwAlertDialog* dialog, const char* response, gpointer) {
  if (std::string_view(response) != "allow") return;
  Target* target = TargetOf(dialog);
  Page* page = target->page;
  const PluginEntry* entry = page->document.Find(target->id);
  if (entry == nullptr || !entry->manifest) return;
  std::string error;
  Report(page, page->document.Decide(target->id, entry->manifest->capabilities, &error), error);
  RefreshSoon(page);
}

// An update asking for more. Until it's allowed, it runs with what it had.
void ShowApproval(Page* page, const std::string& id) {
  const PluginEntry* entry = page->document.Find(id);
  if (entry == nullptr || !entry->manifest) return;
  const std::string heading = entry->name() + " asks for more";
  const std::string body =
      "New in this version:" + CanDoList(entry->undecided());
  AdwDialog* dialog = adw_alert_dialog_new(heading.c_str(), body.c_str());
  Attach(dialog, {page, id});
  auto* alert = ADW_ALERT_DIALOG(dialog);
  adw_alert_dialog_add_responses(alert, "later", "Not now", "allow", "Allow", nullptr);
  adw_alert_dialog_set_response_appearance(alert, "allow", ADW_RESPONSE_SUGGESTED);
  adw_alert_dialog_set_default_response(alert, "allow");
  adw_alert_dialog_set_close_response(alert, "later");
  g_signal_connect(dialog, "response", G_CALLBACK(OnApprovalResponse), nullptr);
  Present(page, dialog);
}

void OnReview(GtkButton* button, gpointer) {
  Target* target = TargetOf(button);
  ShowApproval(target->page, target->id);
}

// A switch's change failed: put it back without writing again.
void Revert(Page* page, AdwSwitchRow* row) {
  page->updating = true;
  adw_switch_row_set_active(row, !adw_switch_row_get_active(row));
  page->updating = false;
}

void AfterSwitch(Page* page, AdwSwitchRow* row, bool ok, const std::string& error) {
  if (!ok) {
    page->host.show_error(error);
    Revert(page, row);
    return;
  }
  if (page->chip != nullptr) {
    if (const PluginEntry* entry = page->document.Find(page->open_id)) {
      StyleChip(page->chip, entry->status);
      if ((entry->status == PluginStatus::kNeedsApproval) != page->review_shown) {
        RefreshSoon(page);
      }
    }
  }
  FillList(page);
}

void OnEnabled(AdwSwitchRow* row, GParamSpec*, gpointer) {
  Target* target = TargetOf(row);
  if (target->page->updating) return;
  std::string error;
  const bool ok =
      target->page->document.SetEnabled(target->id, adw_switch_row_get_active(row), &error);
  AfterSwitch(target->page, row, ok, error);
}

void OnHudHidden(AdwSwitchRow* row, GParamSpec*, gpointer) {
  Target* target = TargetOf(row);
  if (target->page->updating) return;
  std::string error;
  const bool ok =
      target->page->document.SetHudHidden(target->id, adw_switch_row_get_active(row), &error);
  AfterSwitch(target->page, row, ok, error);
}

void SavePreference(Target* target, const json& value) {
  std::string error;
  const bool ok = target->page->document.SetPreference(target->id, target->key, value, &error);
  Report(target->page, ok, error);
  // Puts the control back to what's saved.
  if (!ok) RefreshSoon(target->page);
}

void OnBoolPreference(AdwSwitchRow* row, GParamSpec*, gpointer) {
  SavePreference(TargetOf(row), static_cast<bool>(adw_switch_row_get_active(row)));
}

void OnIntPreference(GtkSpinButton* spin, gpointer data) {
  SavePreference(TargetOf(data), static_cast<std::int64_t>(gtk_spin_button_get_value(spin)));
}

void OnChoicePreference(AdwComboRow* row, GParamSpec*, gpointer) {
  Target* target = TargetOf(row);
  const guint selected = adw_combo_row_get_selected(row);
  if (selected < target->values.size()) SavePreference(target, target->values[selected]);
}

void OnTextPreference(AdwEntryRow* row, gpointer) {
  SavePreference(TargetOf(row), std::string(gtk_editable_get_text(GTK_EDITABLE(row))));
}

GtkWidget* PreferenceRow(Page* page, const std::string& id, const plugins::PrefField& field,
                         const json& value) {
  GtkWidget* row = nullptr;
  Target target{page, id, field.key};
  switch (field.type) {
    case plugins::PrefType::kBool:
      row = adw_switch_row_new();
      adw_switch_row_set_active(ADW_SWITCH_ROW(row), value.is_boolean() && value.get<bool>());
      Attach(row, std::move(target));
      g_signal_connect(row, "notify::active", G_CALLBACK(OnBoolPreference), nullptr);
      break;
    case plugins::PrefType::kInt: {
      // Spin buttons hold doubles; plugin ranges are clamped to what they show exactly.
      const double low = static_cast<double>(std::max<std::int64_t>(field.minimum, -1000000000));
      const double high = static_cast<double>(std::min<std::int64_t>(field.maximum, 1000000000));
      row = NewNumberRow(low, high, static_cast<double>(std::max<std::int64_t>(field.step, 1)));
      GtkSpinButton* spin = SpinOf(row);
      gtk_spin_button_set_value(spin, value.is_number() ? value.get<double>() : low);
      SetAccessibleLabel(GTK_WIDGET(spin), field.title);
      Attach(row, std::move(target));
      g_signal_connect(spin, "value-changed", G_CALLBACK(OnIntPreference), row);
      break;
    }
    case plugins::PrefType::kChoice: {
      row = adw_combo_row_new();
      std::vector<const char*> labels;
      guint selected = 0;
      for (const auto& [option, label] : field.options) {
        if (value.is_string() && value.get<std::string>() == option) selected = labels.size();
        labels.push_back(label.c_str());
        target.values.push_back(option);
      }
      labels.push_back(nullptr);
      GtkStringList* model = gtk_string_list_new(labels.data());
      adw_combo_row_set_model(ADW_COMBO_ROW(row), G_LIST_MODEL(model));
      g_object_unref(model);
      adw_combo_row_set_selected(ADW_COMBO_ROW(row), selected);
      Attach(row, std::move(target));
      g_signal_connect(row, "notify::selected", G_CALLBACK(OnChoicePreference), nullptr);
      break;
    }
    case plugins::PrefType::kText:
      row = adw_entry_row_new();
      adw_entry_row_set_show_apply_button(ADW_ENTRY_ROW(row), TRUE);
      gtk_editable_set_text(GTK_EDITABLE(row),
                            value.is_string() ? value.get<std::string>().c_str() : "");
      gtk_editable_set_max_width_chars(GTK_EDITABLE(row), 0);
      Attach(row, std::move(target));
      g_signal_connect(row, "apply", G_CALLBACK(OnTextPreference), nullptr);
      break;
  }
  Titled(row, field.title, field.description);
  return row;
}

void OnCopyLog(GtkButton* button, gpointer data) {
  const char* text = gtk_label_get_text(GTK_LABEL(data));
  gdk_clipboard_set_text(gtk_widget_get_clipboard(GTK_WIDGET(button)), text);
  TargetOf(button)->page->host.toast("Copied");
}

void OnOpenPluginFolder(AdwButtonRow* row, gpointer) {
  Target* target = TargetOf(row);
  if (const PluginEntry* entry = target->page->document.Find(target->id)) {
    OpenFolder(target->page, entry->folder);
  }
}

void OnRemoveResponse(AdwAlertDialog* dialog, const char* response, gpointer) {
  if (std::string_view(response) != "remove") return;
  Target* target = TargetOf(dialog);
  std::string error;
  Report(target->page, target->page->document.Remove(target->id, &error), error);
  RefreshSoon(target->page);
}

void OnRemove(AdwButtonRow* row, gpointer) {
  Target* target = TargetOf(row);
  const PluginEntry* entry = target->page->document.Find(target->id);
  if (entry == nullptr) return;
  const std::string heading = "Remove " + entry->name() + "?";
  AdwDialog* dialog = adw_alert_dialog_new(
      heading.c_str(),
      "Deletes its folder, preferences, saved data and the FastFlags it set. This can't be "
      "undone.");
  adw_alert_dialog_add_responses(ADW_ALERT_DIALOG(dialog), "cancel", "Cancel", "remove",
                                 "Remove", nullptr);
  adw_alert_dialog_set_response_appearance(ADW_ALERT_DIALOG(dialog), "remove",
                                           ADW_RESPONSE_DESTRUCTIVE);
  adw_alert_dialog_set_close_response(ADW_ALERT_DIALOG(dialog), "cancel");
  Attach(dialog, {target->page, target->id});
  g_signal_connect(dialog, "response", G_CALLBACK(OnRemoveResponse), nullptr);
  Present(target->page, dialog);
}

void OnBack(GtkButton*, gpointer data) {
  adw_navigation_view_pop(static_cast<Page*>(data)->nav);
}

GtkWidget* SwitchRow(Page* page, const std::string& id, const std::string& title,
                     const std::string& subtitle, bool active, GCallback changed) {
  GtkWidget* row = adw_switch_row_new();
  Titled(row, title, subtitle);
  adw_switch_row_set_active(ADW_SWITCH_ROW(row), active);
  Attach(row, {page, id});
  g_signal_connect(row, "notify::active", changed, nullptr);
  return row;
}

void FillDetail(Page* page) {
  GtkWidget* box = page->detail;
  Clear(box);
  page->chip = nullptr;
  page->review_shown = false;
  const PluginEntry* entry = page->document.Find(page->open_id);
  if (entry == nullptr) return;
  const std::string& id = entry->id;

  GtkWidget* back = gtk_button_new();
  GtkWidget* back_content = adw_button_content_new();
  adw_button_content_set_icon_name(ADW_BUTTON_CONTENT(back_content), "nightcap-go-previous-symbolic");
  adw_button_content_set_label(ADW_BUTTON_CONTENT(back_content), "Plugins");
  gtk_button_set_child(GTK_BUTTON(back), back_content);
  gtk_widget_add_css_class(back, "flat");
  gtk_widget_set_halign(back, GTK_ALIGN_START);
  g_signal_connect(back, "clicked", G_CALLBACK(OnBack), page);
  gtk_box_append(GTK_BOX(box), back);

  GtkWidget* hero = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
  GtkWidget* title = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
  gtk_box_append(GTK_BOX(title), Label(entry->name(), "title-2"));
  page->chip = Chip(entry->status);
  gtk_box_append(GTK_BOX(title), page->chip);
  gtk_box_append(GTK_BOX(hero), title);
  if (entry->manifest) {
    gtk_box_append(GTK_BOX(hero), Label(entry->manifest->version + " · by " +
                                            entry->manifest->author,
                                        "dim-label"));
    if (!entry->manifest->description.empty()) {
      gtk_box_append(GTK_BOX(hero), Label(entry->manifest->description));
    }
  }
  gtk_box_append(GTK_BOX(box), hero);

  if (!entry->manifest) {
    GtkWidget* broken = Group("It can't be loaded");
    GtkWidget* row = adw_action_row_new();
    Titled(row, "plugin.json has a problem", entry->error);
    Add(broken, row);
    gtk_box_append(GTK_BOX(box), broken);
  } else {
    const plugins::Manifest& manifest = *entry->manifest;
    GtkWidget* state = Group(nullptr);
    Add(state, SwitchRow(page, id, "Use this plugin", entry->status_detail,
                         entry->state.enabled, G_CALLBACK(OnEnabled)));
    if (entry->status == PluginStatus::kNeedsApproval) {
      page->review_shown = true;
      GtkWidget* row = adw_action_row_new();
      Titled(row, "This version asks for more",
             "It runs without what it added until you allow it.");
      GtkWidget* review = Button("Review…", G_CALLBACK(OnReview), nullptr);
      gtk_widget_add_css_class(review, "suggested-action");
      Attach(review, {page, id});
      adw_action_row_add_suffix(ADW_ACTION_ROW(row), review);
      Add(state, row);
    }
    gtk_box_append(GTK_BOX(box), state);

    GtkWidget* permissions = Group("What it can do");
    if (manifest.capabilities.empty()) {
      GtkWidget* row = adw_action_row_new();
      Titled(row, "It asks for none");
      Add(permissions, row);
    }
    for (plugins::Capability capability : manifest.capabilities) {
      const plugins::CapabilityInfo& info = plugins::Describe(capability);
      std::string subtitle(info.name);
      if (entry->state.granted.count(capability) == 0) subtitle += " · not allowed yet";
      GtkWidget* row = adw_action_row_new();
      Titled(row, std::string(info.sentence), subtitle);
      Add(permissions, row);
    }
    gtk_box_append(GTK_BOX(box), permissions);

    if (!manifest.preferences.empty()) {
      GtkWidget* prefs = Group("Preferences", "These apply right away, even while it runs.");
      const json values = page->document.Preferences(id);
      for (const plugins::PrefField& field : manifest.preferences) {
        Add(prefs, PreferenceRow(page, id, field,
                                 values.contains(field.key) ? values[field.key] : json()));
      }
      gtk_box_append(GTK_BOX(box), prefs);
    }

    const bool panels =
        manifest.panel.has_value() ||
        std::find(manifest.capabilities.begin(), manifest.capabilities.end(),
                  plugins::Capability::kPanels) != manifest.capabilities.end();
    const auto flags = page->document.FlagsSetBy(id);
    if (panels || !flags.empty()) {
      GtkWidget* game = Group("Over the game");
      if (panels) {
        Add(game, SwitchRow(page, id, "Hide its HUD panels", "It keeps running.",
                            entry->state.hud_hidden, G_CALLBACK(OnHudHidden)));
      }
      if (!flags.empty()) {
        GtkWidget* expander = adw_expander_row_new();
        Titled(expander, "FastFlags it sets");
        adw_expander_row_set_subtitle(
            ADW_EXPANDER_ROW(expander),
            (std::to_string(flags.size()) +
             (entry->state.enabled ? " applied at launch" : " applied at launch while it's on"))
                .c_str());
        for (const auto& [name, value] : flags) {
          GtkWidget* row = adw_action_row_new();
          Titled(row, name, value);
          adw_action_row_set_subtitle_selectable(ADW_ACTION_ROW(row), TRUE);
          adw_expander_row_add_row(ADW_EXPANDER_ROW(expander), row);
        }
        Add(game, expander);
      }
      gtk_box_append(GTK_BOX(box), game);
    }
  }

  if (!entry->log.empty()) {
    GtkWidget* log = Group("Recent output", "Its last lines, from the game.");
    std::string text;
    for (const std::string& line : entry->log) text += (text.empty() ? "" : "\n") + line;
    GtkWidget* lines = Label(text, "monospace");
    gtk_label_set_selectable(GTK_LABEL(lines), TRUE);
    gtk_label_set_wrap_mode(GTK_LABEL(lines), PANGO_WRAP_WORD_CHAR);
    GtkWidget* card = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_add_css_class(card, "card");
    gtk_widget_set_margin_top(lines, 12);
    gtk_widget_set_margin_bottom(lines, 12);
    gtk_widget_set_margin_start(lines, 12);
    gtk_widget_set_margin_end(lines, 12);
    gtk_box_append(GTK_BOX(card), lines);
    GtkWidget* copy = Button("Copy", G_CALLBACK(OnCopyLog), lines);
    gtk_widget_add_css_class(copy, "flat");
    Attach(copy, {page, id});
    adw_preferences_group_set_header_suffix(ADW_PREFERENCES_GROUP(log), copy);
    Add(log, card);
    gtk_box_append(GTK_BOX(box), log);
  }

  GtkWidget* files = Group(nullptr);
  GtkWidget* open = adw_button_row_new();
  adw_preferences_row_set_title(ADW_PREFERENCES_ROW(open), "Open folder");
  Attach(open, {page, id});
  g_signal_connect(open, "activated", G_CALLBACK(OnOpenPluginFolder), nullptr);
  Add(files, open);
  GtkWidget* remove = adw_button_row_new();
  adw_preferences_row_set_title(ADW_PREFERENCES_ROW(remove), "Remove…");
  gtk_widget_add_css_class(remove, "destructive-action");
  Attach(remove, {page, id});
  g_signal_connect(remove, "activated", G_CALLBACK(OnRemove), nullptr);
  Add(files, remove);
  gtk_box_append(GTK_BOX(box), files);
}

void OnDetailHidden(AdwNavigationPage*, gpointer data) {
  auto* page = static_cast<Page*>(data);
  page->detail = nullptr;
  page->chip = nullptr;
  page->open_id.clear();
}

void OpenPlugin(Page* page, const std::string& id) {
  const PluginEntry* entry = page->document.Find(id);
  if (entry == nullptr || page->detail != nullptr) return;
  page->open_id = id;
  page->detail = gtk_box_new(GTK_ORIENTATION_VERTICAL, 24);
  AdwNavigationPage* detail =
      adw_navigation_page_new(Scroller(page->detail), entry->name().c_str());
  g_signal_connect(detail, "hidden", G_CALLBACK(OnDetailHidden), page);
  FillDetail(page);
  adw_navigation_view_push(page->nav, detail);
}

void OnListShown(AdwNavigationPage*, gpointer data) { RefreshSoon(static_cast<Page*>(data)); }

// The game rewrites status.json while it runs; reread it whenever the page shows.
void OnMapped(GtkWidget*, gpointer data) { RefreshSoon(static_cast<Page*>(data)); }

}  // namespace

GtkWidget* BuildPluginsPage(PluginsPageHost host) {
  ClearStaleStaging(host.plugins_dir);
  auto* page = new Page(std::move(host));
  GtkWidget* nav = adw_navigation_view_new();
  page->nav = ADW_NAVIGATION_VIEW(nav);
  g_object_set_data_full(G_OBJECT(nav), kPageKey, page,
                         [](gpointer p) { delete static_cast<Page*>(p); });

  GtkWidget* content = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
  GtkWidget* banner = adw_banner_new(
      "Changes here apply the next time Nightcap starts. Preferences apply right away.");
  adw_banner_set_revealed(ADW_BANNER(banner), TRUE);
  gtk_box_append(GTK_BOX(content), banner);
  page->list = gtk_box_new(GTK_ORIENTATION_VERTICAL, 24);
  GtkWidget* scroller = Scroller(page->list);
  gtk_widget_set_vexpand(scroller, TRUE);
  gtk_box_append(GTK_BOX(content), scroller);

  AdwNavigationPage* list = adw_navigation_page_new(content, "Plugins");
  g_signal_connect(list, "showing", G_CALLBACK(OnListShown), page);
  g_signal_connect(nav, "map", G_CALLBACK(OnMapped), page);
  adw_navigation_view_add(page->nav, list);
  page->document.Load(&page->load_error);
  FillList(page);
  return nav;
}

}
}
