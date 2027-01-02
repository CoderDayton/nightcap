// The launcher's tray icon: a StatusNotifierItem with a D-Bus menu, since GTK 4
// has no tray of its own.
#ifndef NIGHTCAP_UI_TRAY_ICON_H_
#define NIGHTCAP_UI_TRAY_ICON_H_

#include <gtk/gtk.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace nightcap::ui {

// Without a label, a divider.
struct TrayItem {
  std::string label;
  std::function<bool()> enabled;
  std::function<void()> run;
};

struct TrayOptions {
  std::string title;
  std::string bus_name;
  // Shown when the icon theme has it; otherwise `picture`, which stays the
  // caller's and is only read during Show().
  std::string icon_name;
  GdkTexture* picture = nullptr;
  std::vector<TrayItem> menu;
  std::function<void(const std::string& activation_token)> open;
  std::function<void(const std::string& activation_token)> open_settings;
  // The tray stopped. The icon returns when it does.
  std::function<void()> tray_gone;
};

// Shown while it exists. Every callback may destroy it.
class TrayIcon {
 public:
  // Null when the desktop has no tray.
  static std::unique_ptr<TrayIcon> Show(TrayOptions options);
  ~TrayIcon();

  TrayIcon(const TrayIcon&) = delete;
  TrayIcon& operator=(const TrayIcon&) = delete;

  void MenuChanged();

 private:
  TrayIcon() = default;

  static void OnMethod(GDBusConnection*, const char* sender, const char* path,
                       const char* interface, const char* method, GVariant* parameters,
                       GDBusMethodInvocation* invocation, gpointer user_data);
  static GVariant* OnProperty(GDBusConnection*, const char* sender, const char* path,
                              const char* interface, const char* property, GError** error,
                              gpointer user_data);
  static void OnTrayBack(GDBusConnection*, const char* name, const char* owner,
                         gpointer user_data);
  static void OnTrayGone(GDBusConnection*, const char* name, gpointer user_data);

  bool Register(GError** error);

  GVariant* MenuItemProperties(int id) const;
  GVariant* MenuLayout() const;

  TrayOptions options_;
  GVariant* pixmap_ = nullptr;
  GDBusConnection* bus_ = nullptr;
  GDBusNodeInfo* interfaces_ = nullptr;
  std::vector<guint> objects_;
  guint watch_ = 0;
  bool registered_ = false;
  std::uint32_t menu_revision_ = 1;
  std::string activation_token_;
};

bool RaiseFromTray(const std::string& bus_name, const std::string& activation_token,
                   bool settings);

}  // namespace nightcap::ui

#endif  // NIGHTCAP_UI_TRAY_ICON_H_
