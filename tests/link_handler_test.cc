#include "ui/link_handler.h"

#include <gio/gio.h>
#include <gtest/gtest.h>
#include <stdlib.h>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

namespace {

namespace fs = std::filesystem;

constexpr char kNightcap[] = "io.github.CoderDayton.nightcap.desktop";
constexpr char kOther[] = "other-launcher.desktop";
constexpr const char* kTypes[] = {"x-scheme-handler/roblox",
                                  "x-scheme-handler/roblox-player"};

fs::path g_root;

void WriteEntry(const fs::path& folder, const std::string& name) {
  fs::create_directories(folder);
  std::ofstream(folder / name)
      << "[Desktop Entry]\nType=Application\nName=" << name
      << "\nExec=/bin/true %u\n"
         "MimeType=x-scheme-handler/roblox;x-scheme-handler/roblox-player;\n";
}

std::string Default(const char* scheme) {
  GAppInfo* app = g_app_info_get_default_for_uri_scheme(scheme);
  std::string id;
  if (app != nullptr) {
    if (const char* app_id = g_app_info_get_id(app)) id = app_id;
    g_object_unref(app);
  }
  return id;
}

void MakeDefault(const std::string& entry, const char* type) {
  GList* apps = g_app_info_get_all();
  bool set = false;
  std::string failure;
  for (GList* item = apps; item != nullptr; item = item->next) {
    GAppInfo* app = G_APP_INFO(item->data);
    const char* id = g_app_info_get_id(app);
    if (id != nullptr && entry == id) {
      GError* error = nullptr;
      set = g_app_info_set_as_default_for_type(app, type, &error);
      if (error != nullptr) {
        failure = error->message;
        g_error_free(error);
      }
    }
  }
  g_list_free_full(apps, g_object_unref);
  ASSERT_TRUE(set) << entry << ": " << failure;
}

std::string UserMimeApps() {
  std::ifstream file(g_root / "config" / "mimeapps.list");
  return {std::istreambuf_iterator<char>(file), {}};
}

class LinkHandlerTest : public ::testing::Test {
 protected:
  void SetUp() override {
    for (const char* type : kTypes) g_app_info_reset_type_associations(type);
    ASSERT_EQ(Default("roblox"), kOther);
    ASSERT_EQ(Default("roblox-player"), kOther);
  }
};

TEST_F(LinkHandlerTest, OnOnlyWhenNightcapOpensBothLinks) {
  EXPECT_FALSE(nightcap::ui::OpensRobloxLinks());
  MakeDefault(kNightcap, kTypes[0]);
  EXPECT_FALSE(nightcap::ui::OpensRobloxLinks());
  MakeDefault(kNightcap, kTypes[1]);
  EXPECT_TRUE(nightcap::ui::OpensRobloxLinks());
}

TEST_F(LinkHandlerTest, TurningOnMakesNightcapTheDefaultForBoth) {
  MakeDefault(kOther, kTypes[0]);
  ASSERT_TRUE(nightcap::ui::SetOpensRobloxLinks(true).ok());
  EXPECT_EQ(Default("roblox"), kNightcap);
  EXPECT_EQ(Default("roblox-player"), kNightcap);
  EXPECT_TRUE(nightcap::ui::OpensRobloxLinks());
  const std::string written = UserMimeApps();
  EXPECT_NE(written.find("x-scheme-handler/roblox=" + std::string(kNightcap)),
            std::string::npos)
      << written;
  EXPECT_NE(written.find("x-scheme-handler/roblox-player=" +
                         std::string(kNightcap)),
            std::string::npos)
      << written;
}

TEST_F(LinkHandlerTest, TurningOffGivesTheLinksBackToTheDesktopsDefault) {
  ASSERT_TRUE(nightcap::ui::SetOpensRobloxLinks(true).ok());
  ASSERT_TRUE(nightcap::ui::SetOpensRobloxLinks(false).ok());
  EXPECT_EQ(Default("roblox"), kOther);
  EXPECT_EQ(Default("roblox-player"), kOther);
  EXPECT_FALSE(nightcap::ui::OpensRobloxLinks());
}

TEST_F(LinkHandlerTest, CannotTurnOnWithoutAMenuEntry) {
  const mocktail::Status status =
      nightcap::ui::SetOpensRobloxLinks(true, "missing.desktop");
  EXPECT_FALSE(status.ok());
  EXPECT_NE(status.message().find("menu entry"), std::string::npos)
      << status.message();
  EXPECT_EQ(Default("roblox"), kOther);
}

TEST_F(LinkHandlerTest, AsksOnceWhenAnotherAppOpensTheLinks) {
  const fs::path marker =
      nightcap::ui::LinksAskedMarker(g_root / "ask-once" / "state");
  EXPECT_EQ(marker.parent_path(), g_root / "ask-once" / "state");
  EXPECT_TRUE(nightcap::ui::ShouldAskAboutLinks(marker));
  ASSERT_TRUE(nightcap::ui::RememberLinksAsked(marker));
  EXPECT_TRUE(fs::exists(marker));
  EXPECT_FALSE(nightcap::ui::ShouldAskAboutLinks(marker));
}

TEST_F(LinkHandlerTest, DoesNotAskWhenThereIsNothingToChange) {
  const fs::path marker =
      nightcap::ui::LinksAskedMarker(g_root / "nothing-to-change");
  EXPECT_FALSE(nightcap::ui::ShouldAskAboutLinks(marker, "missing.desktop"));
  setenv("FLATPAK_ID", "io.github.CoderDayton.nightcap", 1);
  EXPECT_FALSE(nightcap::ui::ShouldAskAboutLinks(marker));
  unsetenv("FLATPAK_ID");
  ASSERT_TRUE(nightcap::ui::SetOpensRobloxLinks(true).ok());
  EXPECT_FALSE(nightcap::ui::ShouldAskAboutLinks(marker));
  EXPECT_FALSE(fs::exists(marker));
}

TEST(LinkHandlerFlatpakTest, OnlyOutsideTheFlatpak) {
  if (fs::exists("/.flatpak-info")) GTEST_SKIP() << "running in a Flatpak";
  unsetenv("FLATPAK_ID");
  EXPECT_TRUE(nightcap::ui::CanChangeLinkHandler());
  setenv("FLATPAK_ID", "io.github.CoderDayton.nightcap", 1);
  EXPECT_FALSE(nightcap::ui::CanChangeLinkHandler());
  unsetenv("FLATPAK_ID");
}

}  // namespace

// GIO reads the XDG folders once, so they are set before any test runs.
int main(int argc, char** argv) {
  std::string pattern =
      (fs::temp_directory_path() / "nightcap-link-handler-XXXXXX").string();
  if (mkdtemp(pattern.data()) == nullptr) return 1;
  g_root = pattern;
  setenv("XDG_CONFIG_HOME", (g_root / "config").c_str(), 1);
  setenv("XDG_DATA_HOME", (g_root / "data").c_str(), 1);
  setenv("XDG_DATA_DIRS", (g_root / "system").c_str(), 1);
  unsetenv("XDG_CURRENT_DESKTOP");
  fs::create_directories(g_root / "config");
  WriteEntry(g_root / "data" / "applications", kNightcap);
  WriteEntry(g_root / "system" / "applications", kOther);
  std::ofstream(g_root / "system" / "applications" / "mimeapps.list")
      << "[Default Applications]\nx-scheme-handler/roblox=" << kOther
      << "\nx-scheme-handler/roblox-player=" << kOther << "\n";
  ::testing::InitGoogleTest(&argc, argv);
  const int result = RUN_ALL_TESTS();
  fs::remove_all(g_root);
  return result;
}
