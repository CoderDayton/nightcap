#include "plugins/nightcap/media_watcher.h"

#include <gio/gio.h>
#include <gtest/gtest.h>

namespace nightcap::plugins {
namespace {

GVariant* Properties(const char* status, const char* title,
                     std::initializer_list<const char*> artists, gint64 length_us,
                     gint64 position_us) {
  GVariantBuilder metadata;
  g_variant_builder_init(&metadata, G_VARIANT_TYPE("a{sv}"));
  g_variant_builder_add(&metadata, "{sv}", "xesam:title", g_variant_new_string(title));
  GVariantBuilder names;
  g_variant_builder_init(&names, G_VARIANT_TYPE("as"));
  for (const char* artist : artists) g_variant_builder_add(&names, "s", artist);
  g_variant_builder_add(&metadata, "{sv}", "xesam:artist", g_variant_builder_end(&names));
  g_variant_builder_add(&metadata, "{sv}", "xesam:album", g_variant_new_string("Album"));
  g_variant_builder_add(&metadata, "{sv}", "mpris:length", g_variant_new_int64(length_us));
  g_variant_builder_add(&metadata, "{sv}", "mpris:artUrl",
                        g_variant_new_string("file:///home/someone/cover.png"));
  GVariantBuilder props;
  g_variant_builder_init(&props, G_VARIANT_TYPE("a{sv}"));
  g_variant_builder_add(&props, "{sv}", "PlaybackStatus", g_variant_new_string(status));
  g_variant_builder_add(&props, "{sv}", "Metadata", g_variant_builder_end(&metadata));
  g_variant_builder_add(&props, "{sv}", "Position", g_variant_new_int64(position_us));
  return g_variant_ref_sink(g_variant_builder_end(&props));
}

TEST(MediaWatcherTest, ReadsAnMprisPlayer) {
  GVariant* props = Properties("Playing", "Lullaby", {"Low", "Guest"}, 245000000, 61500000);
  const std::optional<MediaTrack> track =
      ParseMprisPlayer("org.mpris.MediaPlayer2.spotify", props);
  g_variant_unref(props);
  ASSERT_TRUE(track.has_value());
  EXPECT_EQ(track->player, "spotify");
  EXPECT_EQ(track->title, "Lullaby");
  EXPECT_EQ(track->artist, "Low, Guest");
  EXPECT_EQ(track->album, "Album");
  EXPECT_TRUE(track->playing);
  EXPECT_EQ(track->length_ms, 245000);
  EXPECT_EQ(track->position_ms, 61500);
  const nlohmann::json json = MediaJson(track);
  EXPECT_EQ(json["artist"], "Low, Guest");
  EXPECT_FALSE(json.contains("artUrl")) << "local paths stay out";
}

TEST(MediaWatcherTest, StoppedOrUntitledPlayersShowNothing) {
  GVariant* stopped = Properties("Stopped", "Lullaby", {"Low"}, 1, 0);
  EXPECT_FALSE(ParseMprisPlayer("org.mpris.MediaPlayer2.spotify", stopped));
  g_variant_unref(stopped);
  GVariant* untitled = Properties("Playing", "", {}, 1, 0);
  EXPECT_FALSE(ParseMprisPlayer("org.mpris.MediaPlayer2.vlc", untitled));
  g_variant_unref(untitled);
  EXPECT_TRUE(MediaJson(std::nullopt).is_null());
}

TEST(MediaWatcherTest, NamesTheInstanceFreePlayer) {
  GVariant* props = Properties("Paused", "Video", {}, 1, 0);
  const auto track =
      ParseMprisPlayer("org.mpris.MediaPlayer2.chromium.instance4193427", props);
  g_variant_unref(props);
  ASSERT_TRUE(track.has_value());
  EXPECT_EQ(track->player, "chromium");
  EXPECT_FALSE(track->playing);
}

TEST(MediaWatcherTest, PrefersSpotifyThenWhateverIsPlaying) {
  MediaTrack paused_spotify{"spotify", "A", "", "", false};
  MediaTrack playing_browser{"chromium", "B", "", "", true};
  MediaTrack paused_vlc{"vlc", "C", "", "", false};
  EXPECT_EQ(PickTrack({playing_browser, paused_spotify})->player, "spotify");
  EXPECT_EQ(PickTrack({paused_vlc, playing_browser})->player, "chromium");
  EXPECT_EQ(PickTrack({paused_vlc})->player, "vlc");
  EXPECT_FALSE(PickTrack({}).has_value());
}

TEST(MediaWatcherTest, OnlyATrackOrStateChangeIsNews) {
  MediaTrack a{"spotify", "A", "X", "", true};
  a.position_ms = 1000;
  MediaTrack later = a;
  later.position_ms = 3000;
  EXPECT_FALSE(TrackChanged(a, later));
  MediaTrack paused = a;
  paused.playing = false;
  EXPECT_TRUE(TrackChanged(a, paused));
  EXPECT_TRUE(TrackChanged(a, std::nullopt));
}

}
}
