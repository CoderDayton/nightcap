# Melon

A simple **CLI-only** Roblox launcher for Linux. One job: open Roblox.

Melon is a front-end fork built on
[Nightcap](https://github.com/CoderDayton/nightcap) (the Mocktail core,
`/usr/bin/mocktail` from a Nightcap package). It does not bundle the
Roblox client and is not affiliated with Roblox Corporation, VinegarHQ,
or the Nightcap project. The core binary downloads and verifies the
Roblox Android x86_64 payload itself, exactly like Nightcap/Sober.

## No UI — one config file

Everything is edited in a single JSON file with your favourite editor:

```
${XDG_CONFIG_HOME:-~/.config}/melon/config.json
```

(Under Flatpak that is automatically `~/.var/app/<your-flatpak-id>/config/melon/config.json`,
the same place Sober keeps its `config.json`.)

```sh
melon init            # create the file with defaults (delete + init resets it)
melon config          # print its path
melon config --edit   # open it in $EDITOR
```

Invalid JSON stops the launch with the file edited — nothing is silently
ignored, and your backend config is never touched unless it parses.

On launch Melon syncs the relevant keys into the backend's own files
(preserving comments and unrelated settings):

- backend `config.yaml` in `${XDG_CONFIG_HOME:-~/.config}/mocktail/`
- backend `fflags.json` next to it, from the config's `fflags` object

Edit the Melon file, not the backend YAML. Run `melon sync` to apply
by hand; normal launches sync automatically (`"sync_on_launch": false`
turns that off, launches then use CLI flags + FFlags only).

## Install

Needs the Nightcap/Mocktail core first (AppImage, Flatpak, AUR, DEB/RPM/pacman —
see Nightcap's README), then:

```sh
./install.sh          # installs ~/.local/bin/melon, the icon, config, URL handler
melon doctor          # check backend + config
melon                 # open Roblox
```

No dependencies beyond Python 3 (standard library only).

## Usage

```sh
melon                                  # open Roblox (no launcher window)
melon play <placeId|roblox-player:…>   # join a game/link directly
melon play <URI> --profile low         # launch preset from the config
melon play --dry-run                   # show the backend command, launch nothing
melon --version
```

`melon play` is the default, so `melon roblox-player://…` works too.
Everything after `--` is passed to the backend unchanged.

Other commands: `init`, `config [--edit]`, `sync`, `doctor`,
`history [--limit N]`, `rejoin`, `search <text>`,
`fflags [list|search TEXT|import FILE]`, `assets [--create]`,
`install-handler`, `uninstall-handler`.

## Features (Nightcap + Elixir parity, Sober-style config)

| Feature | Where |
| --- | --- |
| Open Roblox / join links (`roblox:`, `roblox-player:`) | `melon`, `melon play URI` (`--launch-uri` to the backend) |
| Install/upgrade Roblox payload | automatic in the backend on launch; `roblox_library`, `allow_unverified_build`, `force_run_latest` keys select a build |
| Graphics renderer | `graphics_backend` (`direct-vulkan`, `opengl`, `system`, `angle-vulkan`); Sober alias `use_opengl: true` forces OpenGL |
| Frame-rate cap / VSync / GameMode / MangoHud / memory cap | `frame_rate_limit`, `vsync`, `enable_gamemode`, `mangohud`, `memory_limit_mb` |
| Window size, HiDPI, close-on-leave | `window_width/height/title`, `enable_hidpi`, `close_on_leave` |
| Device presets (PC/mobile/console), touch, mouse, gamepad deadzone | `device_preset`, `touch_mode`, `use_console_experience`, `enable_mobile_home_screen`, `raw_mouse`, `controller_deadzone` |
| Discord Rich Presence + Join button | `discord_rpc_enabled`, `discord_rpc_show_join_button`, `discord_show_place_name`, `discord_show_elapsed_time` |
| FPS/ping/server-location overlays | `overlay_fps`, `overlay_ping`, `server_location_indicator_enabled`, `overlay_position` |
| Launch presets (“profiles”) | `profiles` object + `active_profile` / `--profile`; partial overrides of any key. These are presets, not accounts — sign-in/switching stays inside the Roblox client |
| Recent games + playtime + rejoin | Melon records launches (time, URI, profile, duration, exit code) in `~/.local/state/melon/history.jsonl`; `melon history`, `melon rejoin` |
| Search (Elixir Ctrl+K) | `melon search <text>` over history, profiles and FFlag presets |
| Fast Flags + presets + JSON import | `fflags` object, named `fflag_presets` + `active_fflag_presets`, `melon fflags import file.json`. Values are written to the backend as strings (`true` → `"True"`); `null` removes a flag |
| Mods / custom assets | `mods_enabled`, `texture_overrides`, `asset_overlay_dir`; `melon assets --create` |
| libsecret session storage | `use_libsecret` |
| Browser links open Melon | `melon install-handler` (`.desktop` URL handler) |
| VR | `vr: off\|on\|auto` → `--no-vr` / `--vr` / backend `vr.mode` |

Sober keys with no backend equivalent (`graphics_optimization_mode`,
`allow_gamepad_permission`) are intentionally not in the schema —
Melon only exposes settings the Nightcap core actually reads.

See `config.example.json` for every key with its default.

## Fork note

This repo’s `main` is a fork of Nightcap (Apache-2.0, see the upstream
LICENSE); the Melon CLI lives in this directory and in the `melon-cli`
branch. Renaming the C++ core is deliberately **not** done: Nightcap
keeps upstream `mocktail` paths so upstream fixes apply cleanly, and
Melon syncs into those same backend files.

## License

Melon (this CLI) is distributed under the Apache License 2.0 terms of
the Nightcap/Mocktail core it builds on. Third-party components keep
their own licenses.
