#ifndef NIGHTCAP_UI_ALERT_DIALOG_H_
#define NIGHTCAP_UI_ALERT_DIALOG_H_

#include <adwaita.h>

namespace nightcap::ui {

// A two-button question, not yet presented. Closing it answers `cancel_id`.
// Without `default_id`, Enter answers nothing.
inline AdwDialog* NewAlertDialog(const char* heading, const char* body,
                                 const char* cancel_id,
                                 const char* cancel_label,
                                 const char* action_id,
                                 const char* action_label,
                                 AdwResponseAppearance appearance,
                                 const char* default_id = nullptr) {
  AdwDialog* dialog = adw_alert_dialog_new(heading, body);
  auto* alert = ADW_ALERT_DIALOG(dialog);
  adw_alert_dialog_add_responses(alert, cancel_id, cancel_label, action_id,
                                 action_label, nullptr);
  adw_alert_dialog_set_response_appearance(alert, action_id, appearance);
  if (default_id != nullptr) {
    adw_alert_dialog_set_default_response(alert, default_id);
  }
  adw_alert_dialog_set_close_response(alert, cancel_id);
  return dialog;
}

}  // namespace nightcap::ui

#endif  // NIGHTCAP_UI_ALERT_DIALOG_H_
