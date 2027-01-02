#ifndef NIGHTCAP_UI_LAUNCH_OPTIONS_ROWS_H_
#define NIGHTCAP_UI_LAUNCH_OPTIONS_ROWS_H_

#include <adwaita.h>

#include <functional>
#include <string>

namespace nightcap::ui {

struct LaunchOptionsHost {
  // The wrapper as its field holds it, and the variables as saved.
  std::function<std::string()> wrapper;
  std::function<std::string()> variables;
  std::function<void(const std::string&)> save_wrapper;
  std::function<void(const std::string&)> save_variables;
};

// Adds the installed wrappers and the command preview under the wrapper field.
// The result shows the current values in them again.
std::function<void()> AddWrapperRows(AdwPreferencesGroup* group,
                                     GtkEditable* field,
                                     LaunchOptionsHost host);

// The variables, each with its switch, inside one expander row.
GtkWidget* NewVariablesRow(LaunchOptionsHost host,
                           std::function<void()>* refresh);

}

#endif
