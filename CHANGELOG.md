# Changelog

All notable changes to Nightcap. The format follows [Keep a Changelog](https://keepachangelog.com/en/1.1.0/).
Release notes on GitHub are taken from the matching section here.

## [Unreleased]

- The tray icon now shows for as long as the launcher is running, open or hidden, and comes back after the
  tray restarts. Opening Nightcap again, while you play too, brings up that launcher instead of starting
  another one with its own icon or saying Nightcap is already running.
- With Minimize to tray on, closing the launcher while you play puts it back in the tray.
- The tray's Close Launcher now closes a launcher that started in the tray, instead of opening it.
- With a proxy on your own PC, a tool behind it that needs to read the game now can, however you opened
  the game.
- A proxy tool that closes the game and opens it again no longer leaves a "Roblox closed unexpectedly"
  message behind.
- Crosshairs, cursors and other small images are sharp instead of blurry.
- Cursors in Settings has a Shift Lock picture to pick too. It works with System cursor on as well.

## [0.7.4] - 2026-12-31

### Overlays

- A new keys and mouse overlay shows what you press, in three styles and three sets of keys. Nothing lights
  up while you type in the chat.
- It turns into an Xbox or PlayStation controller when you use one, and back when you use the keyboard or
  mouse. Device and Controller picture in Settings let you pick instead.
- Press F8 in game to edit the overlays: drag them, resize them by scrolling or pulling a corner, set their
  opacity, and switch each one on or off. They stay where you put them at any window size.
- They snap to the screen and to each other. Hold Shift to snap to a grid.
- Settings has an Overlays page, where you can also pick another edit key by pressing it.
- An open Settings window shows what you change in game right away.
- `overlay.update_interval_ms` sets how often the FPS and ping change, from 250 ms to 4 seconds.

### Performance

- Textures load about 45% faster on NVIDIA and other graphics cards without ETC2, and solid textures look
  closer to the originals.

### Launcher

- A redesigned sidebar; its header shows the version and opens updates when clicked.
- The FFlags page shows your flags and presets right away, with no window to open first.
- Settings pages are grouped under Roblox, Online and Nightcap, with fewer pages to look through.
- Each server on the Servers page has a menu: add the game to your desktop or app menu, copy the server link,
  or remove it from the list.
- The tray menu can show the server location, and its items are regrouped and renamed.
- With Minimize to tray, the tray icon also shows when you join from a browser or start the game directly.

### Input

- New Anti-AFK switch under Settings → Game, so Roblox doesn't kick you after 20 idle minutes.

### Roblox

- Runs Roblox 2.751.1608 on x86_64 and ARM64, and new installs start on it.
- Testing a new Roblox version no longer opens a game window on your screen.

### Install

- One command installs or updates Nightcap the way that fits your Linux:
  `curl -fsSL https://coderdayton.github.io/nightcap/install.sh | bash`.

### Fixed

- The game no longer freezes for about 1.7 seconds, 45 seconds after launch, in some sessions.
- A stuck download of Roblox's settings is dropped after 25 seconds, and the game starts with the last saved
  copy.
- With a proxy on your own PC, the game now starts with the proxy already set, which stops a false
  "Roblox closed unexpectedly" message at launch.
- The FPS and ping overlay stays on screen when your connection drops. A ping it can't measure reads
  `-- ms`, and the real one comes back with the connection.
- A controller plugged in while the game is open is now picked up on setups where it was only found at launch.

## [0.7.3] - 2026-12-24

### Performance

- Roblox starts sooner: its flags are now downloaded only when Roblox has changed them.

### Launcher

- The launcher now stays open while you play. `launcher.after_play` (After Play in Settings) can minimize it
  to the tray or close it instead, and `launcher.reopen_after_game` brings it back when the game closes.
- It shows when Roblox is starting, and says so when the game crashes or doesn't start.
- Clicking anywhere on a Jump back in card rejoins that server.
- About has a button that opens the log folder.
- Servers has a button that copies a link to a server, for friends to join it with. The tray menu can copy
  the last server's.
- The tray menu can close the launcher.
- Server links and Discord's Join button open Nightcap's own page.
- Join a game opens private server share links (`roblox.com/share?code=…&type=Server`).
- The launcher and error windows no longer crash on systems where GTK's OpenGL fails
  (`No provider of eglGetCurrentContext`). They now draw without the GPU. Setting `GSK_RENDERER` still
  picks another renderer.

### Overlay

- The server location can show the country's flag instead of its code. Turn on Country flag in Settings, or
  set `overlay.location_flag`.

### Fixed

- An arrow key held while opening chat or a text box no longer stays stuck down.
- A crash in a Roblox web page no longer closes the game.
- Closing the game no longer waits for every queued plugin request.
- A power cut while Roblox updates no longer leaves damaged game files.
- Leftovers of an interrupted Roblox download are removed on the next start.
- An interrupted Roblox update no longer blocks later updates while the installed version is intact.

## [0.7.2] - 2026-12-22

### Roblox

- Runs Roblox 2.750.2046 on x86_64 and ARM64, and new installs start on it. Older builds are no longer
  listed.

### Updates

- With automatic Roblox updates on, the launcher now installs a newer Roblox when it opens, and after the game
  closes, without waiting for Update. Each release is tried once, and the first install still waits for you.

### Launcher

- Rejoin now asks Roblox whether a public server is still running, and joins another one of the game if it is
  gone. Check servers on Rejoin, in Settings, turns it off.

### VR

- The left VR menu button no longer toggles Roblox's VR bar twice per press, which made it flicker on and off.

### Sign-in

- Signing in no longer freezes the window while your account is looked up on a slow connection.
- Signing in after starting signed out no longer fails with "BrowserTrackerID is missing or invalid".

### Window

- Roblox's title bar no longer drops down at the top of the screen in fullscreen. Its buttons did nothing.

### Input

- The cursor is centered again when a game locks it on niri, even when frames are slow to render.

### Performance

- With `vsync: off` or `present_mode: immediate`, frame pacing is more even. This uses more CPU than 0.7.0
  and 0.7.1 did, but only while the window is drawing. On AMD processors without the `performance` governor,
  the engine's message pump waits with MWAITX instead of spinning a core flat out.
  `MOCKTAIL_ENGINE_PUMP_REST=spin` brings the spin back.
- Overlays that change often, such as plugin panels, take less time to draw.
- The `[perf] present_sample` log line now has `worst_ms`, the longest frame since the previous line.
- On the first launch after an install or driver update, the texture encoder compiles over twice as fast.
  Until it is ready, textures decode on the graphics card instead of the CPU.
- Compressing textures takes 10 to 40% less GPU time, measured on an RTX 4090.
- Texture setup and loading hold up fewer frames. Up to 32 MiB of upload memory is now reserved at startup.
- Changing the microphone in Roblox's menu reopens it once instead of twice.

## [0.7.1] - 2026-12-20

### Overlays

- **Show Server Location** in Nightcap's taskbar and app menu, or `mocktail --show-location`, shows the
  location popup again during a game.

### Performance

- Roblox now gets its desktop tuning instead of the phone one: stepped frame-time targets, desktop texture,
  physics and mesh-detail values. The old preset, mostly flags Roblox ignores, is gone.
- Numeric address lookups no longer turn into reverse DNS queries that could stall networking.
- Vulkan calls no longer lose their cached dispatch every time a command buffer is freed.
- Session logging and allocator stats no longer block game threads. Frame samples are logged every 5 s.

### Fixes

- Calls on a destroyed audio player are rejected instead of reading freed memory.
- Empty Java string regions are terminated the way Android does it.
- The log warns when the JNI handle table passes 50, 75 and 90 percent.
- The launcher draws with GTK's GL renderer, so it no longer crashes on some Intel and labwc setups.
  Setting `GSK_RENDERER` still picks another one.

### Security

- Other programs can no longer read or change the game while it runs.
- Outside code can no longer be loaded into the game.
- The game closes if its Roblox files have been modified.
- The game doesn't run beside software known to be incompatible with it.

## [0.7.0] - 2026-12-18

### VR

- Every release package now includes VR. The Flatpak can use the Flathub WiVRn.
- VR finds Roblox's VR addresses at start-up instead of using a list per build, so it works on
  2.749.1427 and follows later updates.
- The VR settings page now also sets the OpenXR runtime, render scale, colour format, desktop mirror,
  in-headset keyboard, hand direction, hand tilt and world scale, which were environment variables.
  Its Play VR button switch adds Play VR next to Play in the launcher.
- The OpenXR runtime list adds Monado and a custom manifest, marks runtimes that are not installed,
  and finds SteamVR in the Flatpak Steam. Play VR's tooltip says whether VR is ready, and when no
  runtime is found or Monado or WiVRn is not running, Play VR says so instead of launching.
- Roblox no longer waits for the headset between frames, so a frame that runs just over one refresh
  no longer halves the frame rate. Closing the window after VR no longer hangs.

### Roblox

- **One build for everyone:** updates install the newest Roblox. A failed test launch is logged, not undone.
- **No waiting on updates at start:** Home shows a newer Roblox or Nightcap with an Update button. Updates
  install at startup only once the installed build can no longer join.
- **Overlay is back:** server notice, ping and FPS show again. Ping is blank when unmeasured, and a
  server with no STUN server in its block is timed through one in the same city. Server
  locations come from Nightcap's own measured list, then a community list, and a server nobody has
  placed no longer shows as San Mateo. Session logs record each server, its datacenter and where its
  location came from.
- **Fleasion and skies are gone:** Fleasion support, the Sky settings and the sky library are removed.

### Install

- **Self-update checks:** when the launcher opens and when a game closes.
- **Download size:** Home shows it while Roblox isn't installed.

### Launcher

- **New launcher:** Home has a banner, four quick settings (Edit picks which) and your last three servers.
- **Skip launcher:** in the launcher or Settings > Advanced. Restarts, links and `--play` skip it.
- **Servers:** history by day; join by place ID, game page or server link, even mid-game.
- **Server history:** kept in `servers.json`, private server codes included. `launcher.server_history` sets
  how many: 20 by default, up to 100, 0 for none.
- **Roblox links:** "Open Roblox links" in Settings > Advanced opens roblox.com Play and server links in
  Nightcap. Private server share links work; a link that can't open says why.
- **Appearance:** banner background (night scene, Off or your own picture) and window opacity, 50–100%.
- **Own icons:** the Mac edition's icon set, the same on every desktop.
- **Close on leave:** a new setting closes Nightcap when you leave a game. Switching games does not count.
- **Game settings page:** the window, Roblox menus and overlay settings move there from Graphics.

### Input

- **Camera drags:** the mouse stays captured 50 ms after right-click lets go, so the cursor no longer jumps.
- **Input trace:** `NIGHTCAP_INPUT_TRACE=1` logs each input event and what Nightcap did with it.
- **Text boxes:** Ctrl+Backspace and Ctrl+Delete remove whole words, and Ctrl+arrows move by words.

### Audio

- The mic picked in Roblox's menu is saved to your settings.
- The mic no longer sounds garbled in voice chat, including through filter sources such as DeepFilter.
- Game sound stays at 48 kHz on outputs that prefer 44.1 kHz, instead of being resampled twice.
- A chosen output or mic that is unplugged or renamed no longer stops Nightcap from starting; it uses the
  default device instead.
- Flatpak: SDL 3.4.22, so game sound or voice no longer cuts out after the default output changes.

### Graphics

- **lsfg-vk:** enabling its frame generation no longer leaves Roblox with no window.
- **Fewer texture stutters:** streamed textures no longer stall frames on the CPU decode, and
  texture bursts no longer stall frames making or freeing upload memory. Making textures and
  reusing command buffers no longer wait for earlier texture decodes, such as on a level restart.

## [0.6.1] - 2026-12-08

### Changed

- The settings window's sidebar says "Android edition" under the name, to tell it apart from the Mac app.
- Runs Roblox 2.749.1427, and new installs start on it, from the download mirror. If it can't be downloaded
  or fails its test launch, the updater installs 2.748.1527 instead, and tries 2.749 again at startup after
  6 hours rather than on every launch. ARM64 stays on 2.748.1527.
- Roblox 2.736, 2.742 and 2.746 are no longer supported.

### Removed

- `scripts/auto_update_roblox.sh`. `make update-auto` and the smoke tests use `mocktail_updater update`.
  The `updates.launch_after_update` setting it read is ignored, with a warning.

### Fixed

- When no Roblox version can be installed, the error and session log name why each version was turned down,
  not only the last one tried.
- The AppImage finds the libraries a system Vulkan driver needs outside `/usr/lib`, such as Gentoo's LLVM
  folder, instead of closing with "could not open the game window". If the driver still can't load, it
  falls back to OpenGL.
- A Roblox link Nightcap can't read, passed without `--launch-uri`, says why instead of "unknown argument".
- Vulkan on Ivy Bridge, Haswell, Bay Trail and Cherry View Intel graphics no longer crashes at startup.
  Textures there stay decoded instead of being compressed to BC7 on the GPU, which hung it.

## [0.6.0] - 2026-12-04

### Added

- Settings > Discord can show your activity as Roblox's own Discord app instead of Nightcap's. Changing
  the app or application ID applies while Roblox runs.

#### Plugins

- Early plugin support. JavaScript plugins live in a `plugins` folder next to `config.yaml`. Each runs
  in its own sandbox with memory and CPU limits, only when you switch it on, and only with the
  permissions you give it.
- A Plugins page in Settings shows each plugin's status and recent output, switches it on or off, edits
  its settings, and removes it.
- Import a plugin from a folder or `.zip`. Nightcap checks it runs, shows what it can do and any risky
  code, and installs it only if you agree. New plugins can start from a TypeScript starter.
- Plugins can set FastFlags for your next launch. Your own `fflags.json` still wins.
- Plugins can show up to two HUD panels over the game.
- Plugins can read and change settings that apply while Roblox runs, if you allow it.
- Plugins can see the Roblox version, your server's location, ping and FPS, and the song playing in
  Spotify or another media player, if you allow it.
- [docs/plugins](docs/plugins/README.md) covers writing a plugin, with a Now Playing example.

### Fixed

- Crash reports are complete more often. When two threads crash at once, the second waits for the first
  report instead of cutting it off, and a stack overflow on one of Roblox's threads now leaves a report.
- A closed pipe or socket, such as the session-log writer exiting, no longer closes Nightcap with no
  crash report; the write fails and Nightcap carries on.
- Nightcap no longer quits when it can't start a helper thread, such as under a Flatpak or systemd
  thread limit. It logs the failure and carries on.
- Voice chat connects again on Roblox 2.749, which moved it into a library Nightcap did not load. An
  already downloaded 2.749 gets the library from its own APKs, with no new download.
- The updater no longer moves to a Roblox build that loses a feature. A build fails its trial if it ships
  a library Nightcap can't load, if Roblox fails to open one, or if it would lose the audio device menu.
- Roblox 2.749 keeps the audio device menu; its device list moved within FMOD's object.
- Icons no longer stay blank after moving quickly through the app. Thumbnail requests are paced to stay
  under Roblox's rate limit; your own values for the two thumbnail flags still win.
- Nix builds of Nightcap can now move to Roblox builds newer than the pinned one. The runtime always
  carries an ELF build ID, and the updater reads it from the real binary instead of a package's wrapper.
- Server-info overlay settings saved while Roblox is updating or loading now apply, instead of being
  ignored until you change them again.
- More settings apply while Roblox runs: audio devices, raw mouse input, stick deadzone, window title,
  memory limit, and what Discord presence shows. Turning the microphone or presence on or off still
  takes a restart.

### Changed

- The window shown while Nightcap downloads or tests Roblox now matches the settings window.

## [0.5.7] - 2026-12-02

### Added

- Nightcap updates itself. It checks GitHub at most every 6 hours, and the AppImage installs a new
  release in the background; the deb and Fedora rpm install it through pkexec. Settings has a new About
  page with the version, Roblox build, Check/Update and links, and a version pill beside the name that
  turns into Update when a release is out. `updates.nightcap` (`auto`, `notify` or `off`) picks how much
  it does. Flatpak, Arch and Nix installs show their own update command to copy instead; on Arch it
  names the AUR helper you have, or the `makepkg` steps without one.
- Settings is always dark, in neutral greys with one muted violet accent.
- When Roblox stops letting the installed version join and the newest one fails its test launch with
  this Nightcap, Nightcap asks to update itself before starting. The AppImage then restarts on the new
  release; a deb or rpm asks to be started again. Releases are checked against a signed `SHA256SUMS`
  before anything is installed.

### Fixed

- With Vulkan on NVIDIA under Wayland, joining a game no longer crashes when the window changes size
  during the join. Since 0.5.6, the join left two Vulkan surfaces on the window; Nightcap now keeps one
  surface for the window and gives it back to Roblox each time.
- Resizing the window while a game loads no longer sends you back to the home screen. The new size now
  goes to the game once it has started.

## [0.5.6] - 2026-12-01

### Changed

- On ARM64, Nightcap runs Roblox 2.748.1527, the same version as x86-64, and new installs start on it.
  Before, ARM64 stayed on 2.742.
- Session logs show the error text of failed Roblox web requests (4xx and 5xx) under Roblox's own
  `HttpTraceError` line, so a refused action such as blocking a player says why. Each text is logged once.
- `scripts/auto_update_roblox.sh` downloads its fallback Roblox version from APKPure like every other
  download, instead of a pinned Uptodown copy.
- The Nix package is named `nightcap`, builds on aarch64, uses current nixpkgs and lists only Linux
  platforms. Vulkan-Headers moved to 1.4.369.

### Fixed

- Text typed into Roblox's search bar and other TextBoxes is no longer invisible when Roblox enables
  `UseUIPaddingInNativeInputs4` (the 19-argument `NativeTextBoxInfo` constructor with UI padding).
- Blocking and unblocking players works when Nightcap has no saved `RBXEventTrackerV2` cookie. Roblox refused
  those requests with "BrowserTrackerID is missing or invalid"; Nightcap now sends its browser tracker.
- Games that size their UI by screen size, such as Racket Rivals, no longer show a tiny phone layout. Nightcap
  reported a 9-inch screen; it now reports the monitor's size at 96 dpi.
- With Vulkan on NVIDIA, resizing the window no longer freezes for about 22 seconds each time on setups
  where the driver is slow to destroy the old swapchain. Nightcap now waits at most 100 ms for a destroy
  and finishes slow ones in the background, so the first resize no longer freezes either. Quick resizes
  and window rebuilds no longer wait for those background destroys.
- With Vulkan, joining a game no longer freezes for about 44 seconds on laptops where NVIDIA's driver is
  slow to replace a swapchain (seen with PRIME on X11). Nightcap now gives Roblox its existing swapchain
  back when it rebuilds one that has not changed, so the driver never replaces it.
- With Vulkan, Nightcap no longer lands on the slow software renderer (lavapipe) when it cannot pin a GPU
  driver. If no hardware Vulkan device exists at all, it starts with the OpenGL backend instead of
  showing a blank window; `VK_DRIVER_FILES` forces Vulkan.
- Older Intel GPUs (Haswell, Broadwell) get a Vulkan device when both ANV and hasvk are installed.
  Nightcap also finds GPU drivers on NixOS and in Flatpak, accepts AMDVLK, and skips a GPU passed
  through to a VM.
- On AMD and Intel, `DRI_PRIME` and Mesa's GPU choice on laptops with two GPUs work again, and
  Intel-only Mesa settings are no longer applied to AMD.
- Pasting into a Roblox TextBox no longer stalls the game while the program that owns the clipboard is
  slow to answer.
- On a busy Wayland compositor, or with a Sway or Hyprland window rule, Nightcap no longer quits when the
  window takes longer than usual to appear.
- On FreeBSD, Roblox downloads no longer fail with "error adding trust anchors" in a Fedora userspace.
- On FreeBSD, sound plays through `/dev/dsp` without an `asound.conf`, once `alsa-plugins-oss` is installed
  in the Linux userspace. An existing `~/.asoundrc` or `/etc/asound.conf` is still used.
- On FreeBSD, Nightcap warns when `/compat/linux/home/USER` is a separate folder, which splits its data and
  breaks shader loading, and shows the `nullfs` mount that fixes it.
- On FreeBSD, KDE on X11 keeps compositing while Nightcap runs. Nightcap no longer asks X11 to bypass the
  compositor there; `SDL_VIDEO_X11_NET_WM_BYPASS_COMPOSITOR=1` turns the request back on.
- Nightcap builds on musl systems such as Chimera Linux again.

## [0.5.5] - 2026-11-27

### Added

- `MOCKTAIL_LAUNCH_PROGRAM` starts a program with the game and closes it when Nightcap closes, like
  `MOCKTAIL_LAUNCH_PROGRAM="/path/to/app --flag"`.

### Changed

- The app icon has a bigger center hole, and the main window uses the same icon as Settings.
- The error dialog now shows what went wrong, like the crash location or the fatal error from the log,
  instead of only saying there was an internal error. The text can be selected and copied.

### Fixed

- The game no longer hangs with no picture or sound when the terminal it was started from stops reading its
  output. Terminal output that falls behind is left out there; the session log still has all of it.
- Leaving a game or joining another no longer freezes the screen for about 12 seconds on NVIDIA.
  Nightcap keeps the game's Vulkan device and hands it back to the next game instead of destroying it.
  The texture encoder is kept with it, so textures stay compressed right after a rejoin.
- Moving, resizing or fullscreening the window no longer stutters the game on slow disks. Saving the
  window position no longer waits for the disk.
- Your mic no longer sounds choppy in voice chat. It sent audio in 20 to 40 ms bursts instead of every 10 ms.
- The game no longer freezes when the sound device stops taking audio, for example after a PipeWire restart.
  Sound is dropped until the device recovers.
- A speaker opened at the same moment as the mic no longer gets the mic's 5 ms buffer, which crackled.
- Switching the sound output device no longer stalls game audio while the new device opens.
- A slow voice chat call in the game no longer drops mic audio or can hang closing the mic. Mic audio is
  handed to the game from its own thread instead of SDL's audio thread.
- With vsync or a frame cap, the main loop no longer busy-waits between input polls.
- Startup no longer hangs when another Nightcap holds the lock on Roblox's app storage.
- Quitting during a game join no longer waits up to 10 seconds for the Discord status lookups.
- Slow disks no longer make Nightcap quit at startup. Roblox's library gets 30 seconds to load instead of 3.
  The log shows how long it took. If it still runs out of time, the error dialog says how to allow more.
- If the game window can't open or can't rebuild its surface, Nightcap stops with an error saying why.
  Before, the window could close without any message.
- Multithreaded rendering no longer turns on Roblox's terrain compression, which used about 20% more GPU
  per frame in terrain-heavy games. Terrain textures also keep their full detail.

## [0.5.4] - 2026-11-22

### Added

- Settings has a Present mode choice (FIFO, Mailbox or Immediate), which was only in the config file before.
- Releases carry an RPM for Fedora 45 as well as Fedora 44.
- Settings > Appearance has a Cursors row: click Arrow, Pointer or Text to pick any PNG for it, and
  right-click one to go back to Roblox's. Before, cursors had to be copied into the asset folder.
- Settings has a Sounds page: pick an OGG, MP3 or WAV for the death, jump, landing, footsteps,
  falling, swimming, getting up and splash sounds, play your pick, or go back to Roblox's.
- Settings > Input has a Stick deadzone row, from 0 (off) to 50%, for controllers that drift or need
  finer aim. The config key is `input.controller_deadzone`.

### Fixed

- Runs Roblox 2.748.1527, and new installs start on it. Before, the updater stayed on 2.746. The cursor
  settings work on it too.
- On X11 and XWayland, the pointer no longer leaves the window during a right-click camera drag, and it
  returns to where the drag started.
- The game world is no longer slightly blurry from Roblox drawing it a pixel smaller than the window.
  Nightcap turns off Roblox's dynamic resolution with `FFlagDebugDisableDRS`; your own value still wins.
- The sign-in captcha puzzle no longer gets covered by a load error when one of its answers is rejected.
- Joining a game right after launch no longer freezes for seconds while the BC7 encoder is compiling.
- Session logs no longer include the join ticket from Roblox's teleport log line.
- VR turns Roblox's own VR setting back on, so its VR menus and laser pointer load after a desktop session.
- VR colours with Vulkan are no longer washed out on WiVRn and other runtimes besides SteamVR.
- `MOCKTAIL_VR_RUNTIME=wivrn` now finds WiVRn installed from Flathub.
- The left VR menu button toggles Roblox's VR bar, and the right one opens the in-game menu. Before,
  neither reached Roblox, so on Quest controllers the bar could not be opened.
- Closing the window stops the game's sound right away, and quitting no longer stalls for 12 seconds.
- Nintendo Switch Pro Controllers and Joy-Con pairs send A, B, X and Y as printed on the buttons.
- Controller sticks respond from 5% of their travel instead of 20%, so small aim corrections register.
- The numpad `/` key opens chat like the main `/` key.
- The FFlag editor no longer offers texture quality, GPU light culling or `AnimatorThrottle` flags,
  which Roblox 2.748 removed, and marks them as removed in your setup.
- The cursor no longer jumps after leaving shift lock.
- On Wayland, Nightcap picks a swapchain setup that avoids the screen freezes and frame rate drops some
  people had.
- Startup and texture loading do less work: the message pump no longer runs flat out, assets are read
  only when needed, texture overrides stay off without PNGs, and ETC2 uploads are faster.
- Roblox now trusts the CA bundle set in Settings, so a proxy like mitmproxy works without Fleasion
  instead of showing a Connection Error.
- On Wayland with NVIDIA, the sign-in screen no longer stays on a blank box until the window is resized.

## [0.5.3] - 2026-11-17

### Added

- VR works on Roblox 2.746.1266 (build 20836). It no longer supports 2.736.1408 or 2.738.1397, which
  Roblox no longer lets join games.
- The AppImage offers to add Nightcap to the app menu the first time it runs, with Settings and Roblox
  links. The entry hides once the AppImage is deleted and is removed on the next Nightcap start.
- When Nightcap or Roblox crashes, the session log now shows where: the signal, the thread and a
  backtrace of library offsets, so a crash report no longer needs a core dump.

### Fixed

- The cursor is no longer lost in games that keep Roblox's mouse lock on without a camera drag. Nightcap
  captures the pointer once the lock has held steady for a moment.
- Startup no longer hangs when another Nightcap holds the Roblox update or download lock. It waits,
  says so in the log, and gives up with a reason.
- Captcha frames that load `about:srcdoc` or `about:blank#…` are no longer blocked in the sign-in window.
- `nightcap-bin` requires the libplacebo version it was built with, and Vulkan stops with a message
  naming the missing library instead of crashing with status 139 during the update check.
- A custom sun or moon in the asset overlay folder (`content/sky/sun.jpg`, `moon.jpg`) shows in games,
  also in place of a game's own. Before, Roblox failed to load either one and drew a plain glow instead.
- Text in Roblox's stats menus (Shift+F5 and the others) shows again with a custom font.
- With Vulkan, Roblox no longer sits on a black window for up to 15 s on first launch or after a driver
  update. The texture encoder's shaders now compile in the background, and textures load uncompressed
  until they are ready.
- When Roblox stops with an error, Nightcap no longer crashes while exiting, so desktops stop
  showing a crash report on top of Nightcap's own error dialog.

## [0.5.2] - 2026-11-12

### Added

- New FFlag editor in Settings → Advanced. Each known flag says what it does, like more FPS.
  Flags can be turned off without deleting them, and sets of flags can be saved as presets.
  Edit as Text still edits fflags.json by hand.

### Changed

- The window closes as soon as Roblox stops, instead of after audio and display shutdown.
- Small textures load with less GPU time. Upscaling them takes about a third less, and small textures and
  mip levels now share GPU work instead of each running alone, so a batch of new 32 px textures finishes
  in about half the time. They look the same as before.
- Settings works with screen readers: sidebar pages, sky tiles, number fields and icon buttons
  now read their names.

### Fixed

- With Compress Textures off, big games no longer crash small GPUs by running out of video memory.
  New textures are compressed while it's low, and stay uncompressed otherwise.
- Fleasion works again on Roblox 2.746. With `integrations.fleasion.enabled`, Nightcap also sets
  `DFFlagHttpUseEmbeddedCaCerts` to `False`, so Roblox trusts Fleasion's certificate instead of
  failing every asset request with a TLS error.
- When Fleasion's Env Proxy isn't running and Sober isn't installed, Nightcap's log and the Fleasion
  badge in Settings say so. On Linux, Fleasion only starts that proxy when Sober is installed.
- On KDE Wayland, the cursor no longer jumps to where the previous right-click camera drag started
  when you let go of the right mouse button.
- On Roblox 2.746, holding right click over a button or menu no longer freezes the cursor.
  Nightcap couldn't tell when the camera turns, so it held the cursor on every right click.
- The sky picked in Settings → Appearance shows in games again, in place of the game's own sky.
  Since 0.5.1, picking a sky made every game draw a plain gray one instead.
- Emoji in the chat box show up instead of blank spaces.
- Starting a whisper or team chat with `/w name` or `/t` no longer puts the command back in the chat box.
- Clipboard managers and emoji pickers no longer close the chat box when they take focus for a moment.

## [0.5.1] - 2026-11-06

### Added

- Copy Log button in Settings → About, for bug reports.
- Session logs show Roblox's saved graphics quality.
- Custom font for Roblox's menus and games, in Settings → Appearance. Sky moved there too.
- Nightly Flatpak from `nightcap-nightly.flatpakref` on the Pages site. It installs next to the regular one.

### Changed

- Unknown settings in `config.yaml` are skipped instead of stopping Nightcap from starting.
- With automatic updates off, a Roblox version this build can't run falls back to the one before it.
- Your picked sky now shows in every game and on the start screen. You'll need to pick it again once.
- Roblox downloads from GitHub first, with APKPure as a backup.
- The default "throughput" physics workers no longer lower shadow detail or texture sharpness. Nightcap
  also stops setting Roblox flags that don't exist or that it named wrong, so Roblox ignored them.
- Startup no longer waits on an update check. It runs in the background two minutes after launch,
  at low priority so it doesn't slow the game. If Roblox says your version needs an update, it
  starts right away.
- Runs Roblox 2.746.1266, and new installs start on it. Before, the updater rejected it and stayed on
  2.742.1059. The audio output-device menu also works on it.
- Drops the profiles for Roblox 2.736.1408 and older on x86_64. Roblox no longer lets those versions join
  games. arm64 keeps 2.736.1408 for now.

### Fixed

- Decimal settings like camera sensitivity keep their value after a restart on comma-decimal systems.
- Alt-tabbing during a right-click drag no longer pulls the mouse back into the game.
- After a fast right-click drag, the mouse goes back to where you clicked.

## [0.5.0] - 2026-11-05

### Added

- A Customization page in Settings. Sky shows a grid of previews: Roblox's own and every sky in the library
  (`~/.local/share/mocktail/skies`). Import adds sky packs from a folder or a .zip, including a zip of
  pack zips: six images up to 2048 px named like `sky_bk` … `sky_up`, as PNG, JPEG, WebP, DDS or Roblox
  .tex files. An import can be cancelled. A sky already in the asset folder is kept in the library as
  "Custom sky" before another replaces it. Switches turn the asset folder
  (`assets.overlay`) and texture overrides (`assets.texture_overrides`) off without deleting files,
  and rows open the sky library, asset folder and textures folder.
- From upstream: the Roblox sign-in can be kept in the desktop keyring through libsecret, such as
  GNOME Keyring or KWallet, instead of a private file. Turn on "Keep the sign-in in the keyring" under
  Settings > Advanced > Sign-in (`auth.use_libsecret`). It is off by default. Signing out from Roblox
  also clears the keyring copy, and the hardware cursor reads its sign-in from the keyring too.
- `mocktail --version` prints the build, and Settings > Advanced > About shows it with a copy button,
  as the version, the revision since the last release and the commit, like `0.4.0 r54 (8bb1521)`.
- The Fleasion page in Settings shows a badge for its proxy: Running, Not running, or Not checked for
  hosts routing. It updates while the window is open, and hovering it shows the full message.
- In-game video plays, such as livestream screens in events. It used to stay black because Android's
  video decoder was missing; Nightcap now decodes H.264, HEVC, VP8 and VP9 video and AAC audio with
  FFmpeg, which is a new dependency. Videos with a sound track no longer fail to load. The log shows
  `[media]` lines for each video.
- An optional popup shows the game server's location for a few seconds after each join
  (`overlay.location`), and `overlay.location_offset` moves it down. A separate performance
  overlay keeps your frame rate (`overlay.fps`) and ping (`overlay.ping`) on screen, and
  `overlay.position` moves it to a corner or edge. All are in the settings window under Graphics,
  and changes apply while you play, without a restart.
- Advanced settings can clear Roblox's downloaded game assets, and show how much space they use.
  Settings and sign-in are kept. With Fleasion, `integrations.fleasion.clear_cache_on_launch`
  clears them at every launch so new replacements load. A join from the website closes an open
  Nightcap first, so the clear still runs.
- Roblox's own account switcher is on for every account 13 or older. Roblox's servers turn it on
  for some accounts only, and Nightcap's app policy had it off for all. After a switch, Nightcap
  saves the new sign-in and restarts as that account, as the Android app does. The restart waits
  up to 5 seconds for Roblox to save its signed-in account list first. Nightcap also keeps the
  other roblox.com cookies Roblox sets, in `auth/roblox.cookies.json`, and hands them back at
  start-up like the Android app, so the account switcher gets back the cookies it set. Signing out from
  Roblox also restarts Nightcap at the sign-in screen, so adding an account that Roblox can only
  add after signing everyone out finishes instead of loading forever.
- A MangoHud setting under Performance (`performance.mangohud`) launches Nightcap with `MANGOHUD=1`.
- Buying Robux opens roblox.com/upgrades/robux in your browser, since Nightcap has no Google
  Play. This works from a package on the Robux page and from a game's purchase prompt. The game is
  told nothing was bought, so its prompt closes instead of waiting. A desktop notification says
  where the purchase went. Sign in to the same account in the browser, buy there, then try the
  purchase in the game again.

### Fixed

- A custom sky in the asset overlay folder now shows on Vulkan. Put Android-format `sky512_*.tex` files in
  `content/android/textures/sky/`. Nightcap converts the stock sky so Vulkan can draw it, but skipped
  overlay files. The session log now names each overlay file the game uses, and logs every time the game
  opens a sky file, with its source, format and time.
- With texture compression off, small textures such as crosshairs no longer turn blurry when the game
  copies them in while it streams textures. With it on, such a texture no longer shows an old picture
  after the game moves it between textures, or turns black on slower GPUs.
- The camera no longer flicks when you let go of the right mouse button after turning it.
- Nightcap no longer crashes at startup when the desktop or launcher sets `MIMALLOC_*` variables such
  as `MIMALLOC_ARENA_RESERVE=0`. Set `MOCKTAIL_KEEP_MIMALLOC_ENV=1` to keep them.
- Roblox verification windows, such as the press-and-hold check when signing up or joining a game, no longer
  reload themselves right after they appear. Nightcap reloaded the page when Roblox changed the window,
  which cut off the check while it loaded and could leave the window blank. Roblox's Android app ignores
  the address in that change, and Nightcap now does too.
- The Settings window no longer shows a second Nightcap icon or missing page icons on KDE with the
  Breeze icon theme.
- Launching with Fleasion in env mode no longer fails at sign-in when nothing is listening on its proxy
  port, for example when Fleasion runs in hosts mode. Nightcap now warns and starts without Fleasion.
- The security check after Sign In no longer shows a black window on X11 desktops such as Cinnamon. Roblox
  web pages now use software rendering there too, as on Wayland.
- Roblox web pages such as a game's server list no longer close right after opening on some NVIDIA
  setups on Wayland. GTK's OpenGL setup crashed those windows, so Nightcap now turns it off for them.
- Roblox's in-game Switch Server button joins a different server instead of returning you to the
  home screen. Roblox sends that launch as the game closes, and Nightcap now picks it up.
- Fleasion replacements load again. With `integrations.fleasion.enabled`, Nightcap sets
  `FFlagAssetProviderUseAssetDeliveryV3` to `False`, so Roblox requests assets through the endpoint
  Fleasion rewrites. A value in `~/.config/mocktail/fflags.json` still wins.
- A frame-rate limit of `unlimited` or above 240 now goes past 240 FPS. Nightcap writes it to
  Roblox's own frame-rate cap, since Roblox stops `DFIntTaskSchedulerTargetFps` at 240.
- A new install now gets Roblox's current menus and in-game UI on its first launch instead of its third.
  Roblox downloads them signed out but does not record them, so Nightcap records them and restarts once,
  a few seconds in.
- Each install now sends Roblox its own random Android device ID instead of `0000000000000000`.
- The Flatpak no longer fails to install Roblox on NVIDIA under Wayland with "graphics canary exited with
  status 139". NVIDIA's Vulkan driver crashed when Roblox closed its graphics, so every Roblox version
  failed its startup test.
- Holding right click over a button, the leaderboard, or the Roblox menu no longer freezes the cursor.
  The cursor now only holds still while the camera turns, as on Windows. Once the camera starts turning,
  it keeps turning until you let go, even when a button in the game world passes under the cursor.
- Shift lock no longer lets the cursor wander onto buttons when a game turns its lock off and on quickly.
  Nightcap keeps the pointer captured until the lock has stayed off for a few frames. Leaving shift lock
  or first person leaves the cursor at the center of the window, as on Windows.
- Going into first person while holding right click now centers the crosshair in games that draw their own,
  such as BedWars. Roblox kept the spot where right click was pressed as the mouse position.
- The app menu entry opens Nightcap again on NixOS. The Nix package wrote the install path twice into
  the `.desktop` file, so the menu entry pointed at a file that does not exist.
- When the Roblox updater crashes or quits without saying why, the session log and error dialog now
  give its exit status or signal instead of only "Roblox update preflight failed". When DNS cannot find
  a download server, the error points to a new FAQ entry with the commands to switch DNS servers.
  When the server cannot be reached or the connection is cut, the error says your network may be
  blocking it and points to a FAQ entry on using a VPN or another network. The dialog also shows the
  updater's reason when the download progress window was open, instead of "without reporting a reason".
  Error dialogs are titled "Nightcap" instead of "Crash", and an update failure leads with what to do,
  with the network error below it.
- A Roblox update is no longer rejected when the NVIDIA driver crashes as the test launch shuts down,
  after the update has already drawn frames.
- PCs with 4 GB of RAM now get a larger texture budget instead of Roblox's 64 MB mobile default.
  The budget now applies to any PC with at least 2 GB, at an eighth of its memory.
- Large `fflags.json` files load, and the settings window opens them. Both used to refuse a file over
  64 KiB.
- From upstream: a changed `window.width` or `window.height` now applies instead of the size Nightcap
  remembered from the last session. Thanks to @justacalico.
- From upstream: typed text with spaces at the end of a wrapped line no longer puts the text cursor in
  the wrong place, such as in the chat box.
- From upstream: a crash when Roblox passed an invalid Java string is fixed. Thanks to @justacalico.

### Changed

- From upstream: Roblox 2.742.1059 runs with a profile tested for that exact build instead of as an
  experimental build, and new installs start on it.
- In Settings > Input, System cursor theme is now called System cursor, and Hardware cursor is now
  Desktop-drawn game cursor, under More, with a description of what it is for.
- Roblox updates now download in the background while Nightcap runs and install on the next launch.
  An interrupted download resumes where it stopped. It runs at low CPU and disk priority, and stops
  if Nightcap closes or crashes.
- ETC2 textures now decode on the graphics card instead of the CPU, so loading them no longer takes CPU
  time from the game. Only textures the size of an override still decode on the CPU. Override files
  must now be named `<hash>_<width>x<height>.png` with the original size, as the dump names them;
  a bare `<hash>.png` is skipped and logged. A self-test at startup falls back to
  the CPU if the card's output differs, and `MOCKTAIL_ETC2_GPU_DECODE=0` turns it off. Cards with BC
  texture support keep these textures compressed as BC7, BC4 or BC5, in a quarter of the video memory,
  and small upscaled textures too. The Compress textures setting (`graphics.texture_compression`) or
  `MOCKTAIL_ETC2_BC_TRANSCODE=0` keeps them decoded.
- Textures of 64 px or less, such as crosshairs, cursors and icons, are upscaled 4×, since a desktop
  screen draws them larger than a phone does. Larger textures are left at the size Roblox sends. An
  override for a texture of 64 px or less is drawn at least at its PNG's size, up to 8×. Upscaled
  textures take at most an eighth of video memory and leave a tenth (at least 96 MiB) free; past that,
  new ones are upscaled 2×, then left at their own size, with crosshair-sized ones kept at 4× longest.
  The Small texture upscale setting is gone; an old `graphics.small_texture_upscale` is ignored.
  Upscaling runs on the graphics card with a smoothing filter that keeps hard two-colour edges sharp,
  instead of nearest-neighbour on the CPU. Nightcap times the card's BC7 encoder at startup, and while
  textures load it switches new ones to a fast encoder at 40% less GPU cost once encoding would take
  more than a tenth of the GPU's time, so slower cards stutter less with Compress textures on. Every
  texture stays compressed, so video memory no longer climbs during long sessions. The log shows the
  measured speed and how many used the fast encoder. The Smooth Texture Loading setting
  (`graphics.smooth_texture_loading`) turns this off, so every texture gets the full encoder right away;
  try it if textures turn black on a low-memory GPU. Upscaling adds sharper levels above a texture's
  own and leaves Roblox's smaller levels as they are, so streamed textures keep their detail at a distance.

## [0.4.0] - 2026-10-18

### Added

- Added a settings window. Open it from the app menu (right-click Nightcap, then Settings) or with
  `mocktail --settings`. It changes `config.yaml` and `fflags.json` for you, keeps your comments, and does
  not save a value Nightcap could not start with. Changes apply the next time Nightcap starts. If Nightcap
  is open when you change something, the window offers to restart it for you, with the same options and
  environment it was started with. It opens on the main menu. Every `config.yaml` setting has a row,
  including the device, the window size, the proxy, Fleasion, VR and the update source. A setting you
  changed from its default gets a button that resets it.
- An asset overlay folder, `~/.local/share/mocktail/asset_overlay`. A file there replaces the file Roblox
  ships at the same path, such as a cursor, a font or a sky texture, and it stays in place when Roblox
  updates. The layout matches Sober's `asset_overlay` folder. `MOCKTAIL_ASSET_OVERLAY_DIR` moves it. Thanks to
  @dim-ghub.
- The asset overlay folder now also replaces files Roblox downloads and no longer ships, such as the shift
  lock and text cursors. Put the file under `content/`, at the path Roblox uses. Thanks to @dim-ghub for the
  idea.
- `input.system_cursor` in `config.yaml`, or System cursor theme in the settings window, shows your
  desktop theme's arrow, hand and text cursors instead of Roblox's.
- `input.hardware_cursor`, or Hardware cursor in the settings window, has the desktop draw the cursor
  instead of Roblox drawing it into the game, so cursor tools such as Hypr Dynamic Cursors work with it.
  It keeps Roblox's pictures, a game's own cursor included. With both on, the theme covers the stock
  cursors and a game's own cursor is still drawn by the desktop. The shift lock cursor stays Roblox's. If a
  Roblox update changes the code these rely on, Nightcap logs that and Roblox keeps drawing its cursors.
  `MOCKTAIL_CURSOR_TRACE=1` prints each cursor Roblox draws. On Wayland, a desktop-drawn cursor also stays
  at the press point while you hold the right mouse button to turn the camera, and sits at the center of the
  window in first person and shift lock, where Roblox draws its cursor.
- `MOCKTAIL_ASSET_TRACE=1` now also prints the files Roblox asks for and does not get, as `[asset] miss`.
- Arch Linux: `nightcap-git` is on the AUR and builds the current `main` branch. Thanks to @dim-ghub, who
  maintains it.
- `vr.mode` in `config.yaml`: `off` starts on the desktop, `on` starts in VR, and `auto` starts in VR only
  when SteamVR is already running with a connected headset. `auto` never starts SteamVR. `vr.enabled` still
  works.
- Anti-aliasing in VR. Roblox draws the VR eyes without it, so edges were jagged in the headset. Each eye is
  now filtered on its way to the headset. `vr.anti_aliasing` picks `fxaa` (the default), `smaa`, which finds
  edges more precisely and keeps text sharper for a little more GPU time, or `off`.
- The nightly `continuous` prerelease now has a `.deb`, `.rpm` and pacman package next to the AppImage,
  each with a `.sha256`. They are versioned after the last release, such as `0.3.4+r29.g112f5ab`, so they
  upgrade over it and over each other. The notes list the commits since the last nightly.
- The log now names each Roblox Java call that Nightcap has no handler for, once per call, as
  `[JNI] no handler for <class>.<method><signature>`. This shows what a new Roblox version needs.
- `--profile` traces now show how much GPU memory decoded ETC2 textures take, as the `emulated texture (MB)`
  and `compressed texture (MB)` counters. `scripts/summarize_profile_trace.py` prints the peak of each.
- A fixed proxy can be SOCKS5 and can have a login: `network.proxy_scheme`, `network.proxy_username` and
  `network.proxy_password` in `config.yaml`, or the Proxy rows in the settings window, where the password
  is hidden as you type. It is saved as plain text in `config.yaml`. From upstream mocktail.

### Fixed

- Joining a game from a website link while already in a game no longer freezes Nightcap. It leaves the
  current game and joins the new one, and leaving that game returns to the home screen.
- Game links opened from a browser are no longer rejected when they ask for any public server, or when
  they carry an unencoded `referralPage` address.
- The loading window no longer gets a dock icon of its own. It now shows under Nightcap's icon.
- The browser tracker ID no longer fails with HTTP 500 on almost every launch. Nightcap reuses the ID
  Roblox already saved, asks for one only when there is none, and keeps its cookie out of your sign-in file.
- After you alt-tab away, moving the mouse over the game no longer turns the camera. Click in the game or
  press a key to take control again.
- The `.deb` package now finds its sign-in, update and error helpers, which Debian installs under
  `/usr/lib/x86_64-linux-gnu`. From upstream mocktail.
- Nightcap no longer crashes at first launch when it cannot read the sign-in helper's path. Thanks to
  @justacalico.
- In the Flatpak, the sign-in window now registers on the desktop's accessibility bus. Thanks to @reqhald.

### Changed

- The home screen and avatar editor have fewer long frames. PC profiles compile the app's menu scripts to
  native code and turn this off while you are in a game, so games run as before. Set
  `FFlagDebugLuauCodegenAll` in `fflags.json` to choose it yourself.
- Nightcap answers Roblox's Java calls with less work per call, and the audio thread no longer allocates
  memory for each block of sound it plays.
- VR on Vulkan no longer makes the CPU wait for the GPU each frame. The eye copies, the desktop mirror and
  the `MOCKTAIL_VR_MIRROR_SHM` readback are ordered on the GPU, so Roblox prepares the next frame while the
  last one renders. On a simulated 120 Hz headset this removed 2 to 5 ms of waiting per frame and steadied
  the frame rate. The shared-memory mirror now shows each frame one frame later.
- `MOCKTAIL_VR_PERF` also reports `desktop_mirror`, `present_prepare` and `present_interval`.
- Less hitching while textures load in. Freeing GPU memory no longer waits for texture decodes that do not
  read it. In Blade Ball the worst `vkFreeMemory` fell from 31ms to 3ms.
- Nightcap starts about 0.2s faster. It no longer re-hashes an unchanged Roblox library twice on every
  launch, and the browser tracker no longer waits on a web request.

## [0.3.4] - 2026-10-11

### Added

- The AppImage build now makes a `.zsync` file, so tools like `appimageupdatetool` can update the AppImage.
- The desktop side panel menu now shows by default on PC profiles. Set `FIntFlyoutTestVariantRollout12` in
  `fflags.json` to change it.

### Changed

- The Flatpak build asks for the X11 socket only when there is no Wayland session, as before 0.3.3.
- Nightcap now uses Wayland on a Wayland session with NVIDIA drivers too, however it is started. It used to
  fall back to X11 there when started from a terminal.
- Building Nightcap no longer needs libexecinfo.

### Fixed

- Fixed Roblox 2.742 being rejected as an update, which left the game on the older version. Nightcap now
  accepts Roblox versions that change the order of their start-up steps.
- Fixed Nightcap reporting Mocktail's version number, 1.0.4, in session logs and support bundles. It now
  reports its own version.
- Fixed the old Roblox home screen showing instead of the new one with the Me tab and the "For you" and
  "Charts" tabs. Nightcap now runs the Roblox start-up step that loads the new interface for your account.
- Fixed anti-aliasing being forced off at every graphics quality level. Roblox now picks it, and a
  `FIntDebugForceMSAASamples` value in `fflags.json` still applies. Thanks to @qutad.
- Fixed the voice chat microphone only working on Roblox 2.738. It no longer depends on one Roblox version.
- Fixed other players not hearing you in voice chat after a Roblox update. The updater now rebuilds the
  audio device data when the previous version's profile has none.
- Fixed frame hitches while textures load on graphics cards that need ETC2 textures decoded on the CPU.
- Fixed problems on Chimera Linux and other musl systems, including error messages that differed from the
  ones Roblox expects.
- Fixed the nightly AppImage build failing when a bundled GTK 4 was older than the one libadwaita needs.
- Fixed a random crash on Wayland with NVIDIA drivers, where the game window closed after you let go of the
  camera or left mouse lock. The log showed `wp_linux_drm_syncobj_surface_v1` error 3.
- Fixed some menu actions being ignored. The Chat button on a profile now opens the Party tab with that
  player, and clicking a search suggestion now runs the search instead of closing the search menu.
- Fixed possible crashes when the game calls an Android function Nightcap did not provide, or releases the
  same reference twice.
- Fixed a possible hang on close when a web view process stayed open. Nightcap now stops waiting for the log
  writer after 2 seconds.
- Fixed a possible missing picture on graphics drivers that reject the low-latency present mode. Nightcap now
  retries with the game's own mode.
- Fixed a possible Wayland crash when the window first appears on the OpenGL graphics path.
- Fixed a missing picture on machines where the graphics card runs a different driver than the one Nightcap
  picked, such as an NVIDIA card on nouveau or a laptop with an Intel chip and an older second card. Nightcap
  now picks the Vulkan driver that matches the running kernel driver, and says so when no card can run Vulkan.

## [0.3.3] - 2026-10-04

### Added

- Joining a friend from a Roblox "follow user" link now works. Nightcap looks up which game they are in and
  joins it.
- Nix users get a desktop entry for the app.

### Changed

- Roblox textures now decode about 3 times faster, which shortens the stalls when a place loads and when new
  parts of the map stream in. Thanks to @glook9001.

### Fixed

- `make update-roblox` no longer deletes your previous Roblox install when an import fails partway through. If
  a step fails, the old files are put back, or kept in a folder whose path is printed. Thanks to @kimlherme.
- A failed Roblox update now restores your previous version's records instead of leaving them half switched. A
  damaged version file is rejected instead of being half read, and a temporary failure to start the startup
  check no longer marks a working Roblox build as broken for good. Thanks to @kimlherme.
- Fixed a possible crash when Roblox clears its audio queue while sound is still playing, and a memory leak in
  lists of objects passed to Roblox's Java code. Thanks to @kimlherme.
- Fixed a possible crash when the text overlay shuts down, a freeze when Roblox releases the mouse lock while
  another release is already in progress, and network lookups that misread Roblox's options. Thanks to
  @kimlherme.
- Fixed the sky sometimes rendering with the wrong textures in the Vulkan renderer.
- Clicking while a Roblox text box has focus no longer closes it. Only Roblox decides when a click ends
  typing.
- Going to another page in the web view, such as Friends from a profile, no longer closes the web view. It
  crashed on every page change on Wayland systems whose GL setup GTK could not use.
- Fixed a crash when Roblox's saved dark or light theme setting was missing or damaged.

## [0.3.2] - 2026-09-29

### Added

- Performance recordings made with `--profile` now show how busy the CPU was during each frame, which makes it
  easier to tell what caused a stutter.
- Experimental support for ARM64 (`aarch64`) Linux, running Roblox's Android `arm64-v8a` client.

### Fixed

- When Roblox asks for a Google Play device check during login, Nightcap now answers right away that it isn't
  supported. Before, the "Verifying you're not a bot" screen waited about a minute for an answer and then sent
  you back to the login screen.
- Solving a login challenge now closes its window. Before, Roblox's "challenge completed" signal was ignored
  and the window stayed open. Thanks to @glook9001.
- Login no longer stalls after you pass a verification check. Before, Roblox only saw the page's "challenge
  completed" signal after a one-minute timeout, so it gave up and the login failed. On a Roblox build Nightcap
  can't handle this way, the log says "WebViewProtocol getter not recognized" and web pages behave as before.
- Login check windows and other web pages get 5 seconds to start instead of 3, so a slow start no longer
  closes them. The log says how long each one took to open.
- Less stutter while joining a game and while textures load in. In Blade Ball, loading hitches dropped by
  about half, and the worst one went from 0.8 seconds to 0.55 seconds.
- Clicking Play on a private server now joins right away. Before, nothing happened until you clicked a sidebar
  tab like Home.
- Middle click now reaches Roblox as the middle mouse button.
- Scrolling follows your system's natural scrolling setting.
- Fixed a crash on some x86_64 hosts when Roblox asked about a thread other than the one making the call.
- Roblox updates no longer mix up the ARM64 and x86_64 compatibility profiles for the same version.
- A partial or out-of-range user id in `MOCKTAIL_ROBLOX_USER_ID` or `MOCKTAIL_LOCAL_STORAGE_CURRENT_USER_ID`
  is now ignored instead of being partly read.

### Changed

- `make flatpak` and `scripts/build_flatpak.sh` now build with 2 jobs by default instead of 4, so a local
  Flatpak build is less likely to run out of memory. Set `FLATPAK_JOBS` or `MOCKTAIL_FLATPAK_JOBS` to use
  more. Thanks to @glook9001.

## [0.3.1] - 2026-09-20

### Added

- Each release carries a DEB, an RPM, and a pacman package beside the AppImage, with a `.sha256` for every
  file. They install `/usr/bin/mocktail` and conflict with each other and with upstream's `mocktail` package.
  Nightcap is in no distribution repository or the AUR; the recipes under `packaging/aur/nightcap{,-bin,-git}`
  build from this repository locally.
- The AppStream metadata lists the Nightcap releases, so software centres show the release history instead of
  upstream's.

### Fixed

- ETC2 texture decoding no longer blocks the thread that submits the frame. Uploads decode on a background
  dispatcher and the submit carries a timeline semaphore wait, so the GPU waits for the texture instead of the
  render thread. Reading the application's compressed bytes moves to that dispatcher too whenever they are
  already mapped. In Blade Ball the worst `vkQueueSubmit` fell from 140ms to 1ms, its p99 from 4.9ms to
  0.05ms, and the total time spent in submits from 2534ms to 309ms. Frame interval is unchanged: the remaining
  tail is the engine's own main-thread step. A device without the `timelineSemaphore` feature decodes inline
  as before, as does a submit whose `pNext` already sizes arrays by its semaphore counts.
- The mouse pointer jumped when a right-click camera drag ended, and drifted to the viewport edge during one.
  The input router inferred pointer capture from SDL reporting zero absolute coordinates, which holds on X11
  but not on Wayland, where the reported position accumulates the relative deltas and leaves the window.
  Motion, button, and wheel events now carry the window's relative mouse mode. The right-click camera fallback
  also only captures inside an experience, so the cursor stays free over the app surface.
- Shutting the window down while an experience was starting or leaving could free the pointer capture owner
  underneath the thread using it. Callers off the SDL thread now hold a reference for the length of their
  call.
- The TextBox caret did not move when a trailing space was typed in a single-line field. The final cluster
  rect SDL_ttf reports stops at the last inked glyph, so the laid-out width is used there instead. Wrapped
  layouts keep the clamp, because their width is the widest line rather than the last.
- Every TextBox keystroke re-ran `TTF_Init`, a fontconfig sort, six `TTF_OpenFont` calls, and `TTF_Quit` on
  the render thread. The overlay holds its opened fonts and reopens them only when the Roblox font or the
  point size changes, keeping the current set when a reopen fails. Measured over 100 rasters, 1.59ms to 0.12ms
  per keystroke.
- Staged ETC2 copies now carry an explicit host-write barrier. A queue submission only makes host writes from
  before it visible to the device, and an asynchronous decode writes after the submit, so without the barrier
  those texels were not guaranteed to reach the copy that reads them.

### Changed

- `docs/PERFORMANCE.md` documents the GameMode settings to run with. A `desiredgov=powersave` in
  `~/.config/gamemode.ini` overrides the packaged `performance` default and clocks the CPU down for the whole
  session while still reporting an active performance request.

## [0.3.0] - 2026-09-18

### Added

- Custom Discord presence. `integrations.discord_rpc.text.title` replaces the name in "Playing Nightcap", and
  `integrations.discord_rpc.images` sets the large and small icons and their hover text. Text and image fields
  accept `{place_name}`, `{place_icon}`, and `{creator_name}`. A field that expands an empty placeholder is
  left out, and `text.state: ""` hides the state line.
- The default Discord card now matches Sober: the title is "Roblox", the details line is "Playing
  <experience>", the state is "by <creator>", and the Roblox badge sits inside the experience icon. The
  creator comes from the same Roblox games request that already fetches the experience name. With
  `show_place_name: false` the creator is hidden too, so the card shows only the title and timer.
- `--profile <file>` writes a Chrome-format trace of the Vulkan adapter's work: presents, GPU waits, submits,
  ETC2 texture decode, and pipeline and shader creation. Open it in ui.perfetto.dev. `docs/BENCHMARKING.md`
  describes the benchmark runs, and `scripts/summarize_profile_trace.py` turns traces into a before and after
  table.

### Fixed

- Texture uploads stalled the frame they were submitted on. ETC2 batches decoded on worker threads but were
  then resampled one upload at a time on the submitting thread, which at the default 4x upscale is sixteen
  times the decoded texels. Resampling now runs on the same worker pool, in two passes so mip level 0 still
  resolves before the mips built from it. In a 70k-part place the worst `vkQueueSubmit` fell from 167ms to
  92ms.
- Most ETC2 batches decoded on a single thread. Workers were created and joined per batch, so the parallel
  floor had to cover that cost and sat at a 1024x1024 image; batches under it ran on the caller, which was 54%
  of all decode time in a 70k-part place. Decode workers are now a persistent pool, and the floor drops to a
  128x128 image. Mean decode time in that place fell from 8.2ms to 4.7ms, and 11.8ms before both texture
  fixes.
- On CPUs with a wide core-speed spread, Feral GameMode pinned the process to the few fastest cores,
  concentrating Roblox's worker pool onto them instead of spreading it. With `performance.gamemode: auto`, a
  request that narrows the CPU affinity is now released again, which releases the pin. Set `pin_cores=no` in
  `~/.config/gamemode.ini` to keep GameMode without the pinning, or `performance.gamemode: on` to accept it.
  See `docs/PERFORMANCE.md`.
- With `show_place_name: false`, Discord no longer shows the experience thumbnail or its name on hover.
- The host main thread no longer spins on the engine's message pump, which cost about half a core and 146,000
  empty calls a second. It now rests 100 µs between polls: sleeping when the governor is `performance`,
  parking the core with TPAUSE on CPUs that have it, spinning otherwise. With GameMode setting the governor,
  process CPU in a 60k-part place fell from 216% to 107% at the same 120 fps. `MOCKTAIL_ENGINE_PUMP_REST`
  forces a mode; see `docs/PERFORMANCE.md`.
- ETC2 uploads with a `bufferRowLength` or `bufferImageHeight` larger than the image read the padded rows as
  packed data and decoded garbage.
- ETC2 resampling created and joined worker threads on every batch. It now runs on the persistent decode pool.
- A failed trace write left the profile writer thread waking every 250 ms for the rest of the session. It now
  exits.
- The `--profile` trace gains a `pump` slice for the engine's main-thread step.

## [0.2.0] - 2026-09-16

### Added

- FAQ covering Discord RPC, log locations, and VR, adapted from upstream.
- `input.raw_mouse` in `config.yaml` sends mouse look deltas in the host's own units. Turn it on when
  first-person aiming feels too slow or too fast under fractional display scaling. Off by default.
- Nightly AppImage builds, published as the `continuous` prerelease. They are untested; use a tagged release
  for normal play.

### Changed

- Values in `fflags.json` now win over the performance preset instead of stopping the launch. Startup prints
  each key it kept.
- Discord Rich Presence uses Nightcap's own Discord application, so it shows as "Playing Nightcap". Terms and
  privacy pages for it live on the project site.
- Discord Rich Presence is on by default. Set `integrations.discord_rpc.enabled: false` to turn it off.
- The AppImage build verifies its reduced dependency packages against digests taken at build time, rather than
  a digest list kept in the repository.

### Fixed

- Mouse look keeps responding after a long turn. The tracked pointer position could drift past the edge of the
  view, which swallowed every reversal until the mouse travelled all the way back.
- Nightcap no longer refuses to start with `cannot lock appStorage`. It created its own credential directory
  using the process umask, then rejected that directory for being group writable. Systems with a permissive
  umask, such as `002`, failed on first run.

## [0.1.0] - 2026-09-15

First Nightcap release, forked from komaruworld/mocktail.

### Added

- ETC2 and EAC texture emulation on Vulkan, so games that use compressed mobile textures render correctly on
  desktop GPUs. Decoding runs on worker threads to avoid stutter.
- PNG texture overrides in `~/.config/mocktail/textures`, keyed by upload hash, with a dump mode to find the
  texture you want to replace.
- Small textures are upscaled 4x by default. Set `MOCKTAIL_SMALL_TEXTURE_UPSCALE=1` to turn it off.
- AppImage and signed Flatpak builds on every release tag. The Flatpak repo is published at
  https://coderdayton.github.io/nightcap/.
- Roadmap in `docs/ROADMAP.md`.

### Changed

- Frames are presented as soon as they are ready instead of waiting in a queue, which lowers input latency.
- Roblox now sees the real host RAM and display size instead of a low-end phone profile.
- App ID is `io.github.CoderDayton.nightcap`, so Nightcap installs next to upstream Mocktail. The binary and
  config paths keep the `mocktail` name.
- New name, icon, and colors.
- The desktop entry launches on Wayland and points at the installed binary.

### Fixed

- Servers no longer kick with error 319 shortly after joining.
- The FMOD output-device bridge is optional, so the updater no longer fails without it.
- The AppImage build no longer fails on stale checksums for the slimmed Arch packages.

[Unreleased]: https://github.com/CoderDayton/nightcap/compare/v0.7.4...HEAD
[0.7.4]: https://github.com/CoderDayton/nightcap/releases/tag/v0.7.4
[0.7.3]: https://github.com/CoderDayton/nightcap/releases/tag/v0.7.3
[0.7.2]: https://github.com/CoderDayton/nightcap/releases/tag/v0.7.2
[0.7.1]: https://github.com/CoderDayton/nightcap/releases/tag/v0.7.1
[0.7.0]: https://github.com/CoderDayton/nightcap/releases/tag/v0.7.0
[0.6.1]: https://github.com/CoderDayton/nightcap/releases/tag/v0.6.1
[0.6.0]: https://github.com/CoderDayton/nightcap/releases/tag/v0.6.0
[0.5.7]: https://github.com/CoderDayton/nightcap/releases/tag/v0.5.7
[0.5.6]: https://github.com/CoderDayton/nightcap/releases/tag/v0.5.6
[0.5.5]: https://github.com/CoderDayton/nightcap/releases/tag/v0.5.5
[0.5.4]: https://github.com/CoderDayton/nightcap/releases/tag/v0.5.4
[0.5.3]: https://github.com/CoderDayton/nightcap/releases/tag/v0.5.3
[0.5.2]: https://github.com/CoderDayton/nightcap/releases/tag/v0.5.2
[0.5.1]: https://github.com/CoderDayton/nightcap/releases/tag/v0.5.1
[0.5.0]: https://github.com/CoderDayton/nightcap/releases/tag/v0.5.0
[0.4.0]: https://github.com/CoderDayton/nightcap/releases/tag/v0.4.0
[0.3.4]: https://github.com/CoderDayton/nightcap/releases/tag/v0.3.4
[0.3.3]: https://github.com/CoderDayton/nightcap/releases/tag/v0.3.3
[0.3.2]: https://github.com/CoderDayton/nightcap/releases/tag/v0.3.2
[0.3.1]: https://github.com/CoderDayton/nightcap/releases/tag/v0.3.1
[0.3.0]: https://github.com/CoderDayton/nightcap/releases/tag/v0.3.0
[0.2.0]: https://github.com/CoderDayton/nightcap/releases/tag/v0.2.0
[0.1.0]: https://github.com/CoderDayton/nightcap/releases/tag/v0.1.0
