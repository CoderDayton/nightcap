#include "key_recorder.h"

#include <utility>

#include "accessible_rows.h"
#include "runtime/bindable_keys.h"

namespace nightcap::ui {
namespace {

using mocktail::ui::SetAccessibleLabel;
using runtime::BindableKey;

constexpr char kStateKey[] = "nightcap-key-recorder";
// GDK numbers keys 8 above Linux on Wayland and X11.
constexpr guint kLinuxKeyOffset = 8;

struct Recorder {
  std::string title;
  std::function<void(const std::string&)> chosen;
  GtkWidget* record = nullptr;
  GtkWidget* unset = nullptr;
  std::string name;
  bool recording = false;
  bool listening = false;
};

void ShowIdle(Recorder* recorder) {
  const BindableKey* key = runtime::FindKeyByName(recorder->name);
  const std::string label = key != nullptr ? std::string(key->label) : "Off";
  gtk_button_set_label(GTK_BUTTON(recorder->record), label.c_str());
  SetAccessibleLabel(recorder->record, recorder->title + ": " + label);
  gtk_widget_set_visible(recorder->unset, key != nullptr);
}

void StopRecording(Recorder* recorder) {
  if (!recorder->recording) return;
  recorder->recording = false;
  gtk_widget_remove_css_class(recorder->record, "suggested-action");
  ShowIdle(recorder);
}

void Choose(Recorder* recorder, const BindableKey& key) {
  StopRecording(recorder);
  recorder->chosen(std::string(key.name));
}

gboolean OnKey(GtkEventControllerKey*, guint keyval, guint keycode,
               GdkModifierType, gpointer user_data) {
  auto* recorder = static_cast<Recorder*>(user_data);
  if (!recorder->recording) return FALSE;
  if (keyval == GDK_KEY_Escape) {
    StopRecording(recorder);
    return TRUE;
  }
  const BindableKey* key = keycode > kLinuxKeyOffset
                               ? runtime::FindKeyByLinuxKey(static_cast<int>(
                                     keycode - kLinuxKeyOffset))
                               : nullptr;
  if (key != nullptr) {
    Choose(recorder, *key);
  } else {
    gtk_button_set_label(GTK_BUTTON(recorder->record), "Can't use that key");
  }
  return TRUE;
}

void OnClick(GtkGestureClick* gesture, int, double, double,
             gpointer user_data) {
  auto* recorder = static_cast<Recorder*>(user_data);
  if (!recorder->recording) return;
  gtk_gesture_set_state(GTK_GESTURE(gesture), GTK_EVENT_SEQUENCE_CLAIMED);
  // GDK counts the scroll directions as buttons 4 to 7.
  int button = 0;
  switch (gtk_gesture_single_get_current_button(GTK_GESTURE_SINGLE(gesture))) {
    case 2:
      button = 2;
      break;
    case 8:
      button = 4;
      break;
    case 9:
      button = 5;
      break;
    default:
      break;
  }
  const BindableKey* key = runtime::FindKeyByCode(runtime::kMouseKeys + button);
  if (button != 0 && key != nullptr) {
    Choose(recorder, *key);
  } else {
    StopRecording(recorder);
  }
}

// On the window, to get the key before anything else does. They stay there:
// GTK crashes when a controller is removed from its own handler.
void Listen(Recorder* recorder) {
  if (std::exchange(recorder->listening, true)) return;
  GtkWidget* window = GTK_WIDGET(gtk_widget_get_root(recorder->record));
  GtkEventController* keys = gtk_event_controller_key_new();
  gtk_event_controller_set_propagation_phase(keys, GTK_PHASE_CAPTURE);
  g_signal_connect(keys, "key-pressed", G_CALLBACK(OnKey), recorder);
  gtk_widget_add_controller(window, keys);
  GtkGesture* clicks = gtk_gesture_click_new();
  gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(clicks), 0);
  gtk_event_controller_set_propagation_phase(GTK_EVENT_CONTROLLER(clicks),
                                             GTK_PHASE_CAPTURE);
  g_signal_connect(clicks, "pressed", G_CALLBACK(OnClick), recorder);
  gtk_widget_add_controller(window, GTK_EVENT_CONTROLLER(clicks));
}

void OnRecord(GtkButton* button, gpointer user_data) {
  auto* recorder = static_cast<Recorder*>(user_data);
  if (recorder->recording) return;
  Listen(recorder);
  recorder->recording = true;
  gtk_widget_grab_focus(recorder->record);
  gtk_widget_add_css_class(recorder->record, "suggested-action");
  gtk_button_set_label(button, "Press a key");
  SetAccessibleLabel(recorder->record, recorder->title + ": press a key");
}

}  // namespace

GtkWidget* NewKeyRecorder(const std::string& title,
                          std::function<void(const std::string&)> chosen) {
  auto* recorder = new Recorder;
  recorder->title = title;
  recorder->chosen = std::move(chosen);
  GtkWidget* box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
  gtk_widget_set_valign(box, GTK_ALIGN_CENTER);
  g_object_set_data_full(G_OBJECT(box), kStateKey, recorder, [](gpointer data) {
    delete static_cast<Recorder*>(data);
  });

  recorder->unset = gtk_button_new_from_icon_name("nightcap-close-symbolic");
  gtk_widget_add_css_class(recorder->unset, "flat");
  gtk_widget_set_tooltip_text(recorder->unset, "No key");
  SetAccessibleLabel(recorder->unset, title + ": no key");
  g_signal_connect(recorder->unset, "clicked",
                   G_CALLBACK(+[](GtkButton*, gpointer user_data) {
                     static_cast<Recorder*>(user_data)->chosen("off");
                   }),
                   recorder);
  gtk_box_append(GTK_BOX(box), recorder->unset);

  recorder->record = gtk_button_new_with_label("");
  gtk_widget_set_size_request(recorder->record, 110, -1);
  g_signal_connect(recorder->record, "clicked", G_CALLBACK(OnRecord), recorder);
  // Also when the window loses focus.
  GtkEventController* focus = gtk_event_controller_focus_new();
  g_signal_connect_swapped(focus, "leave", G_CALLBACK(StopRecording), recorder);
  gtk_widget_add_controller(recorder->record, focus);
  g_signal_connect_swapped(recorder->record, "unrealize",
                           G_CALLBACK(StopRecording), recorder);
  gtk_box_append(GTK_BOX(box), recorder->record);
  ShowIdle(recorder);
  return box;
}

void ShowRecordedKey(GtkWidget* widget, std::string_view name) {
  auto* recorder =
      static_cast<Recorder*>(g_object_get_data(G_OBJECT(widget), kStateKey));
  recorder->name = name;
  if (!recorder->recording) ShowIdle(recorder);
}

}  // namespace nightcap::ui
