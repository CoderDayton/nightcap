#include "tray_icon.h"

#include <cstddef>
#include <iostream>
#include <string_view>
#include <utility>

namespace nightcap::ui {
namespace {

constexpr char kWatcher[] = "org.kde.StatusNotifierWatcher";
constexpr char kWatcherPath[] = "/StatusNotifierWatcher";
constexpr char kItem[] = "org.kde.StatusNotifierItem";
constexpr char kItemPath[] = "/StatusNotifierItem";
constexpr char kMenu[] = "com.canonical.dbusmenu";
constexpr char kMenuPath[] = "/MenuBar";
constexpr int kCallTimeoutMs = 1000;

constexpr char kInterfaces[] = R"xml(<node>
<interface name="org.kde.StatusNotifierItem">
  <property name="Category" type="s" access="read"/>
  <property name="Id" type="s" access="read"/>
  <property name="Title" type="s" access="read"/>
  <property name="Status" type="s" access="read"/>
  <property name="WindowId" type="i" access="read"/>
  <property name="IconName" type="s" access="read"/>
  <property name="IconPixmap" type="a(iiay)" access="read"/>
  <property name="ToolTip" type="(sa(iiay)ss)" access="read"/>
  <property name="ItemIsMenu" type="b" access="read"/>
  <property name="Menu" type="o" access="read"/>
  <method name="ProvideXdgActivationToken"><arg name="token" type="s" direction="in"/></method>
  <method name="ContextMenu"><arg type="i" direction="in"/><arg type="i" direction="in"/></method>
  <method name="Activate"><arg type="i" direction="in"/><arg type="i" direction="in"/></method>
  <method name="SecondaryActivate"><arg type="i" direction="in"/><arg type="i" direction="in"/></method>
  <method name="Scroll"><arg type="i" direction="in"/><arg type="s" direction="in"/></method>
  <!-- Nightcap's own, for a second start with settings asked for. -->
  <method name="ShowSettings"/>
</interface>
<interface name="com.canonical.dbusmenu">
  <property name="Version" type="u" access="read"/>
  <property name="Status" type="s" access="read"/>
  <method name="GetLayout">
    <arg name="parentId" type="i" direction="in"/>
    <arg name="recursionDepth" type="i" direction="in"/>
    <arg name="propertyNames" type="as" direction="in"/>
    <arg name="revision" type="u" direction="out"/>
    <arg name="layout" type="(ia{sv}av)" direction="out"/>
  </method>
  <method name="GetGroupProperties">
    <arg name="ids" type="ai" direction="in"/>
    <arg name="propertyNames" type="as" direction="in"/>
    <arg name="properties" type="a(ia{sv})" direction="out"/>
  </method>
  <method name="GetProperty">
    <arg name="id" type="i" direction="in"/>
    <arg name="name" type="s" direction="in"/>
    <arg name="value" type="v" direction="out"/>
  </method>
  <method name="Event">
    <arg name="id" type="i" direction="in"/>
    <arg name="eventId" type="s" direction="in"/>
    <arg name="data" type="v" direction="in"/>
    <arg name="timestamp" type="u" direction="in"/>
  </method>
  <method name="AboutToShow">
    <arg name="id" type="i" direction="in"/>
    <arg name="needUpdate" type="b" direction="out"/>
  </method>
  <signal name="LayoutUpdated"><arg name="revision" type="u"/><arg name="parent" type="i"/></signal>
</interface>
</node>)xml";

// StatusNotifierItem wants ARGB32 in network byte order.
GVariant* Pixmap(GdkTexture* picture) {
  GVariantBuilder pixmaps;
  g_variant_builder_init(&pixmaps, G_VARIANT_TYPE("a(iiay)"));
  if (picture != nullptr) {
    const int width = gdk_texture_get_width(picture);
    const int height = gdk_texture_get_height(picture);
    const std::size_t stride = static_cast<std::size_t>(width) * 4;
    const std::size_t size = stride * static_cast<std::size_t>(height);
    auto* pixels = static_cast<guchar*>(g_malloc(size));
    GdkTextureDownloader* downloader = gdk_texture_downloader_new(picture);
    gdk_texture_downloader_set_format(downloader, GDK_MEMORY_A8R8G8B8);
    gdk_texture_downloader_download_into(downloader, pixels, stride);
    gdk_texture_downloader_free(downloader);
    g_variant_builder_add(
        &pixmaps, "(ii@ay)", width, height,
        g_variant_new_from_data(G_VARIANT_TYPE("ay"), pixels, size, TRUE, g_free, pixels));
  }
  return g_variant_ref_sink(g_variant_builder_end(&pixmaps));
}

bool HasTray(GDBusConnection* bus) {
  GVariant* reply = g_dbus_connection_call_sync(
      bus, kWatcher, kWatcherPath, "org.freedesktop.DBus.Properties", "Get",
      g_variant_new("(ss)", kWatcher, "IsStatusNotifierHostRegistered"), G_VARIANT_TYPE("(v)"),
      G_DBUS_CALL_FLAGS_NONE, kCallTimeoutMs, nullptr, nullptr);
  if (reply == nullptr) return false;
  GVariant* value = nullptr;
  g_variant_get(reply, "(v)", &value);
  const bool shown =
      g_variant_is_of_type(value, G_VARIANT_TYPE_BOOLEAN) && g_variant_get_boolean(value);
  g_variant_unref(value);
  g_variant_unref(reply);
  return shown;
}

}  // namespace

std::unique_ptr<TrayIcon> TrayIcon::Show(TrayOptions options) {
  GError* error = nullptr;
  const auto failed = [&error](const char* step) {
    std::cerr << "  [launcher] no tray icon: " << step
              << (error != nullptr ? std::string(": ") + error->message : std::string()) << '\n';
    g_clear_error(&error);
    return nullptr;
  };
  char* address = g_dbus_address_get_for_bus_sync(G_BUS_TYPE_SESSION, nullptr, &error);
  if (address == nullptr) return failed("no session bus");
  std::unique_ptr<TrayIcon> tray(new TrayIcon);
  // An item has no call to take it down: it goes when its connection does, so
  // it cannot share the application's.
  tray->bus_ = g_dbus_connection_new_for_address_sync(
      address,
      static_cast<GDBusConnectionFlags>(G_DBUS_CONNECTION_FLAGS_AUTHENTICATION_CLIENT |
                                        G_DBUS_CONNECTION_FLAGS_MESSAGE_BUS_CONNECTION),
      nullptr, nullptr, &error);
  g_free(address);
  if (tray->bus_ == nullptr) return failed("no session bus");
  if (!HasTray(tray->bus_)) return failed("the desktop has no tray");

  tray->options_ = std::move(options);
  GtkIconTheme* theme = gtk_icon_theme_get_for_display(gdk_display_get_default());
  if (!gtk_icon_theme_has_icon(theme, tray->options_.icon_name.c_str())) {
    tray->options_.icon_name.clear();
  }
  tray->pixmap_ = Pixmap(tray->options_.icon_name.empty() ? tray->options_.picture : nullptr);
  tray->options_.picture = nullptr;

  tray->interfaces_ = g_dbus_node_info_new_for_xml(kInterfaces, &error);
  if (tray->interfaces_ == nullptr) return failed("its interfaces do not parse");
  static const GDBusInterfaceVTable table = {OnMethod, OnProperty, nullptr, {nullptr}};
  const std::pair<const char*, const char*> objects[] = {{kItem, kItemPath}, {kMenu, kMenuPath}};
  for (const auto& [interface, path] : objects) {
    const guint object = g_dbus_connection_register_object(
        tray->bus_, path, g_dbus_node_info_lookup_interface(tray->interfaces_, interface), &table,
        tray.get(), nullptr, &error);
    if (object == 0) return failed("its object was refused");
    tray->objects_.push_back(object);
  }
  if (!tray->Register(&error)) return failed("the tray refused it");
  GVariant* reply = g_dbus_connection_call_sync(
      tray->bus_, "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus",
      "RequestName",
      g_variant_new("(su)", tray->options_.bus_name.c_str(), G_BUS_NAME_OWNER_FLAGS_DO_NOT_QUEUE),
      nullptr, G_DBUS_CALL_FLAGS_NONE, kCallTimeoutMs, nullptr, nullptr);
  if (reply != nullptr) g_variant_unref(reply);
  tray->watch_ =
      g_bus_watch_name_on_connection(tray->bus_, kWatcher, G_BUS_NAME_WATCHER_FLAGS_NONE,
                                     OnTrayBack, OnTrayGone, tray.get(), nullptr);
  return tray;
}

bool TrayIcon::Register(GError** error) {
  GVariant* reply = g_dbus_connection_call_sync(
      bus_, kWatcher, kWatcherPath, kWatcher, "RegisterStatusNotifierItem",
      g_variant_new("(s)", g_dbus_connection_get_unique_name(bus_)), nullptr,
      G_DBUS_CALL_FLAGS_NONE, kCallTimeoutMs, nullptr, error);
  if (reply == nullptr) return false;
  g_variant_unref(reply);
  registered_ = true;
  return true;
}

TrayIcon::~TrayIcon() {
  if (watch_ != 0) g_bus_unwatch_name(watch_);
  if (bus_ != nullptr) {
    // Closing keeps the objects, so a call already queued would reach this one.
    for (const guint object : objects_) g_dbus_connection_unregister_object(bus_, object);
    // The reply to the click that is taking the icon down may still be queued.
    g_dbus_connection_flush_sync(bus_, nullptr, nullptr);
    g_dbus_connection_close_sync(bus_, nullptr, nullptr);
    g_object_unref(bus_);
  }
  if (interfaces_ != nullptr) g_dbus_node_info_unref(interfaces_);
  if (pixmap_ != nullptr) g_variant_unref(pixmap_);
}

void TrayIcon::MenuChanged() {
  g_dbus_connection_emit_signal(bus_, nullptr, kMenuPath, kMenu, "LayoutUpdated",
                                g_variant_new("(ui)", ++menu_revision_, 0), nullptr);
}

// Item 0 is the menu itself; the entries count from 1.
GVariant* TrayIcon::MenuItemProperties(int id) const {
  GVariantBuilder properties;
  g_variant_builder_init(&properties, G_VARIANT_TYPE("a{sv}"));
  if (id == 0) {
    g_variant_builder_add(&properties, "{sv}", "children-display",
                          g_variant_new_string("submenu"));
  } else if (id > 0 && static_cast<std::size_t>(id) <= options_.menu.size()) {
    const TrayItem& item = options_.menu[static_cast<std::size_t>(id) - 1];
    if (item.label.empty()) {
      g_variant_builder_add(&properties, "{sv}", "type", g_variant_new_string("separator"));
    } else {
      g_variant_builder_add(&properties, "{sv}", "label",
                            g_variant_new_string(item.label.c_str()));
      g_variant_builder_add(&properties, "{sv}", "enabled",
                            g_variant_new_boolean(!item.enabled || item.enabled()));
    }
  }
  return g_variant_builder_end(&properties);
}

GVariant* TrayIcon::MenuLayout() const {
  GVariantBuilder children;
  g_variant_builder_init(&children, G_VARIANT_TYPE("av"));
  for (int id = 1; static_cast<std::size_t>(id) <= options_.menu.size(); ++id) {
    g_variant_builder_add(
        &children, "v",
        g_variant_new("(i@a{sv}av)", id, MenuItemProperties(id), nullptr));
  }
  return g_variant_new("(i@a{sv}av)", 0, MenuItemProperties(0), &children);
}

void TrayIcon::OnMethod(GDBusConnection*, const char*, const char*, const char*,
                        const char* method_name, GVariant* parameters,
                        GDBusMethodInvocation* invocation, gpointer user_data) {
  auto* tray = static_cast<TrayIcon*>(user_data);
  const std::string_view method = method_name;
  if (method == "GetLayout") {
    int parent = 0;
    g_variant_get_child(parameters, 0, "i", &parent);
    GVariant* layout =
        parent == 0 ? tray->MenuLayout()
                    : g_variant_new("(i@a{sv}av)", parent, tray->MenuItemProperties(parent), nullptr);
    g_dbus_method_invocation_return_value(
        invocation, g_variant_new("(u@(ia{sv}av))", tray->menu_revision_, layout));
    return;
  }
  if (method == "GetGroupProperties") {
    GVariantBuilder items;
    g_variant_builder_init(&items, G_VARIANT_TYPE("a(ia{sv})"));
    GVariantIter* ids = nullptr;
    g_variant_get_child(parameters, 0, "ai", &ids);
    int id = 0;
    while (g_variant_iter_next(ids, "i", &id)) {
      g_variant_builder_add(&items, "(i@a{sv})", id, tray->MenuItemProperties(id));
    }
    g_variant_iter_free(ids);
    g_dbus_method_invocation_return_value(invocation, g_variant_new("(a(ia{sv}))", &items));
    return;
  }
  if (method == "GetProperty") {
    int id = 0;
    const char* name = nullptr;
    g_variant_get(parameters, "(i&s)", &id, &name);
    GVariant* properties = g_variant_ref_sink(tray->MenuItemProperties(id));
    GVariant* value = g_variant_lookup_value(properties, name, nullptr);
    g_variant_unref(properties);
    if (value == nullptr) {
      g_dbus_method_invocation_return_error_literal(invocation, G_DBUS_ERROR,
                                                    G_DBUS_ERROR_INVALID_ARGS, "no such property");
      return;
    }
    g_dbus_method_invocation_return_value(invocation, g_variant_new("(v)", value));
    g_variant_unref(value);
    return;
  }
  if (method == "AboutToShow") {
    // A join changes what is enabled, and nothing calls MenuChanged for it.
    g_dbus_method_invocation_return_value(invocation, g_variant_new("(b)", TRUE));
    return;
  }
  if (method == "ProvideXdgActivationToken") {
    const char* token = nullptr;
    g_variant_get(parameters, "(&s)", &token);
    tray->activation_token_ = token;
    g_dbus_method_invocation_return_value(invocation, nullptr);
    return;
  }

  // Copied out: the callback may destroy `tray`.
  std::function<void()> run;
  if (method == "Activate" || method == "ShowSettings") {
    run = [open = method == "Activate" ? tray->options_.open : tray->options_.open_settings,
           token = std::exchange(tray->activation_token_, {})] { open(token); };
  } else if (method == "Event") {
    int id = 0;
    const char* event = nullptr;
    g_variant_get(parameters, "(i&svu)", &id, &event, nullptr, nullptr);
    if (std::string_view(event) == "clicked" && id > 0 &&
        static_cast<std::size_t>(id) <= tray->options_.menu.size()) {
      const TrayItem& item = tray->options_.menu[static_cast<std::size_t>(id) - 1];
      if (!item.enabled || item.enabled()) run = item.run;
    }
  }
  g_dbus_method_invocation_return_value(invocation, nullptr);
  if (run) run();
}

GVariant* TrayIcon::OnProperty(GDBusConnection*, const char*, const char*, const char* interface,
                               const char* property_name, GError** error, gpointer user_data) {
  const auto* tray = static_cast<const TrayIcon*>(user_data);
  const std::string_view property = property_name;
  if (std::string_view(interface) == kMenu) {
    return property == "Version" ? g_variant_new_uint32(3) : g_variant_new_string("normal");
  }
  const TrayOptions& options = tray->options_;
  if (property == "Category") return g_variant_new_string("ApplicationStatus");
  if (property == "Id") return g_variant_new_string("nightcap");
  if (property == "Title") return g_variant_new_string(options.title.c_str());
  if (property == "Status") return g_variant_new_string("Active");
  if (property == "WindowId") return g_variant_new_int32(0);
  if (property == "IconName") return g_variant_new_string(options.icon_name.c_str());
  if (property == "IconPixmap") return g_variant_ref(tray->pixmap_);
  if (property == "ToolTip") {
    return g_variant_new("(sa(iiay)ss)", "", nullptr, options.title.c_str(), "");
  }
  if (property == "ItemIsMenu") return g_variant_new_boolean(FALSE);
  if (property == "Menu") return g_variant_new_object_path(kMenuPath);
  g_set_error(error, G_DBUS_ERROR, G_DBUS_ERROR_UNKNOWN_PROPERTY, "%s", property_name);
  return nullptr;
}

// A restarted tray has forgotten every icon.
void TrayIcon::OnTrayBack(GDBusConnection*, const char*, const char*, gpointer user_data) {
  auto* tray = static_cast<TrayIcon*>(user_data);
  if (!tray->registered_) tray->Register(nullptr);
}

void TrayIcon::OnTrayGone(GDBusConnection*, const char*, gpointer user_data) {
  auto* tray = static_cast<TrayIcon*>(user_data);
  tray->registered_ = false;
  const std::function<void()> gone = tray->options_.tray_gone;
  gone();
}

bool RaiseFromTray(const std::string& bus_name, const std::string& activation_token,
                   bool settings) {
  GDBusConnection* bus = g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, nullptr);
  if (bus == nullptr) return false;
  const auto call = [&](const char* method, GVariant* parameters) {
    GVariant* reply = g_dbus_connection_call_sync(
        bus, bus_name.c_str(), kItemPath, kItem, method, parameters, nullptr,
        G_DBUS_CALL_FLAGS_NO_AUTO_START, kCallTimeoutMs, nullptr, nullptr);
    if (reply == nullptr) return false;
    g_variant_unref(reply);
    return true;
  };
  const bool raised =
      call("ProvideXdgActivationToken", g_variant_new("(s)", activation_token.c_str())) &&
      (settings ? call("ShowSettings", nullptr)
                : call("Activate", g_variant_new("(ii)", 0, 0)));
  g_object_unref(bus);
  return raised;
}

}  // namespace nightcap::ui
