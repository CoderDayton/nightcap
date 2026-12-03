# Now Playing

Shows the song playing in Spotify over the game: the title, the artist, a
progress bar with the time, and a small equalizer that moves while the music
plays.

It works with any media player that Linux desktops can see, such as a browser
tab playing YouTube. Spotify always comes first.

## Install it

1. Copy this `now-playing` folder into `~/.config/mocktail/plugins/`.
2. Turn it on in `~/.config/mocktail/plugins/state.json`:

   ```json
   {
     "version": 1,
     "plugins": {
       "now-playing": { "enabled": true, "granted": ["media.read", "panels"] }
     }
   }
   ```

   Add `"presence.set"` to `granted` too if you want the song in your Discord
   status.
3. Start Nightcap and play a song.

## Settings

Change these in `~/.config/mocktail/plugins/prefs/now-playing.json`, for
example `{ "corner": "top-right", "move-down": 10 }`. Changes show right
away, without restarting Nightcap.

| Setting | What it does | Default |
| --- | --- | --- |
| `corner` | Which corner it sits in. | `bottom-left` |
| `move-right` | Moves it right by a percent of the screen's width. Negative moves left. | `0` |
| `move-down` | Moves it down by a percent of the screen's height. Negative moves up. | `0` |
| `hide-when-idle` | Hides it when nothing is playing. | `true` |
| `discord` | Shows the song in your Discord status while it plays. Needs `presence.set`. | `false` |

## How it works

[main.js](main.js) is about 140 lines. It's a good start for your own plugin:

- It asks for the current song once with `media.now()`, then listens with
  `media.on("track", ...)` for changes.
- It draws one panel with `panel.hud()`: a `grid` for the equalizer, two
  `text` nodes, a `progress` bar and a `mono` clock.
- Twice a second while playing, it updates only the equalizer, the bar and the
  clock, by their ids. Nightcap sends the position only when the song changes,
  so the plugin moves the clock forward itself.
- It reads its settings with `prefs.get()`, and moves the panel when one
  changes.

See [the reference](../../reference.md) and [panels.md](../../panels.md) for
everything used here.
