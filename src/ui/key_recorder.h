#ifndef NIGHTCAP_UI_KEY_RECORDER_H_
#define NIGHTCAP_UI_KEY_RECORDER_H_

#include <gtk/gtk.h>

#include <functional>
#include <string>
#include <string_view>

namespace nightcap::ui {

// A button that takes the next key or mouse button pressed, and one beside it
// that turns the setting off. `chosen` gets a name from
// runtime/bindable_keys.h, or "off".
GtkWidget* NewKeyRecorder(const std::string& title,
                          std::function<void(const std::string&)> chosen);
void ShowRecordedKey(GtkWidget* recorder, std::string_view name);

}  // namespace nightcap::ui

#endif  // NIGHTCAP_UI_KEY_RECORDER_H_
