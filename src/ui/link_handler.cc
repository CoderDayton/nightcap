#include "ui/link_handler.h"

#include <gio/gio.h>
#include <unistd.h>

#include <cstdlib>
#include <fstream>
#include <string>
#include <system_error>

namespace nightcap::ui {
namespace {

constexpr const char* kSchemes[] = {"roblox", "roblox-player"};
constexpr const char* kLinkTypes[] = {"x-scheme-handler/roblox",
                                      "x-scheme-handler/roblox-player"};

mocktail::Status Unavailable(std::string message) {
  return mocktail::Status::Error(mocktail::StatusCode::kUnavailable,
                                 std::move(message));
}

bool Declares(GAppInfo* app, std::string_view type) {
  const char** types = g_app_info_get_supported_types(app);
  for (; types != nullptr && *types != nullptr; ++types) {
    if (type == *types) return true;
  }
  return false;
}

// Not g_app_info_get_all_for_type: that needs a mimeinfo.cache, which a new
// AppImage entry may not have yet.
GAppInfo* FindEntry(std::string_view desktop_entry) {
  GList* apps = g_app_info_get_all();
  GAppInfo* found = nullptr;
  for (GList* item = apps; item != nullptr && found == nullptr;
       item = item->next) {
    GAppInfo* app = G_APP_INFO(item->data);
    const char* id = g_app_info_get_id(app);
    if (id != nullptr && desktop_entry == id) {
      found = G_APP_INFO(g_object_ref(app));
    }
  }
  g_list_free_full(apps, g_object_unref);
  return found;
}

}  // namespace

bool CanChangeLinkHandler() {
  const char* flatpak_id = std::getenv("FLATPAK_ID");
  return access("/.flatpak-info", F_OK) != 0 &&
         (flatpak_id == nullptr || *flatpak_id == '\0');
}

bool OpensRobloxLinks(std::string_view desktop_entry) {
  for (const char* scheme : kSchemes) {
    GAppInfo* app = g_app_info_get_default_for_uri_scheme(scheme);
    const char* id = app != nullptr ? g_app_info_get_id(app) : nullptr;
    const bool ours = id != nullptr && desktop_entry == id;
    if (app != nullptr) g_object_unref(app);
    if (!ours) return false;
  }
  return true;
}

mocktail::Status SetOpensRobloxLinks(bool open,
                                     std::string_view desktop_entry) {
  if (!open) {
    for (const char* type : kLinkTypes) {
      g_app_info_reset_type_associations(type);
    }
    return mocktail::Status::Ok();
  }
  GAppInfo* app = FindEntry(desktop_entry);
  if (app == nullptr) {
    return Unavailable("Nightcap has no menu entry to open links with.");
  }
  for (const char* type : kLinkTypes) {
    if (!Declares(app, type)) {
      g_object_unref(app);
      return Unavailable("Nightcap's menu entry doesn't list Roblox links.");
    }
  }
  std::string failure;
  for (const char* type : kLinkTypes) {
    GError* error = nullptr;
    if (!g_app_info_set_as_default_for_type(app, type, &error)) {
      failure = error != nullptr ? error->message : "unknown error";
      if (error != nullptr) g_error_free(error);
      break;
    }
  }
  g_object_unref(app);
  if (!failure.empty()) {
    return Unavailable("Couldn't make Nightcap open Roblox links: " + failure);
  }
  return mocktail::Status::Ok();
}

std::filesystem::path LinksAskedMarker(
    const std::filesystem::path& state_root) {
  return state_root / "links-asked";
}

bool ShouldAskAboutLinks(const std::filesystem::path& marker,
                         std::string_view desktop_entry) {
  std::error_code error;
  if (std::filesystem::exists(marker, error) || !CanChangeLinkHandler() ||
      OpensRobloxLinks(desktop_entry)) {
    return false;
  }
  GAppInfo* app = FindEntry(desktop_entry);
  if (app == nullptr) return false;
  bool usable = true;
  for (const char* type : kLinkTypes) usable = usable && Declares(app, type);
  g_object_unref(app);
  return usable;
}

bool RememberLinksAsked(const std::filesystem::path& marker) {
  std::error_code error;
  std::filesystem::create_directories(marker.parent_path(), error);
  return std::ofstream(marker).good();
}

}  // namespace nightcap::ui
