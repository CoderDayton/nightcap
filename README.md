<!-- Modified by vii from komaruworld/mocktail. See "About this fork" below. -->
<div align="center">
  <img src="https://raw.githubusercontent.com/CoderDayton/nightcap/main/packaging/io.github.CoderDayton.nightcap.svg" alt="Nightcap logo" width="128">
  <h1 style="margin-top: 5px;">
    Nightcap
    <br>
    <a href="https://github.com/CoderDayton/nightcap/actions/workflows/ci.yml"><img src="https://github.com/CoderDayton/nightcap/actions/workflows/ci.yml/badge.svg" alt="CI"></a>
    <a href="https://github.com/CoderDayton/nightcap/stargazers"><img src="https://img.shields.io/github/stars/CoderDayton/nightcap?style=flat&logo=github" alt="Stars"></a>
    <a href="LICENSE"><img src="https://img.shields.io/badge/license-Apache--2.0-blue.svg" alt="License"></a>
    <a href="https://discord.gg/DbAUG9hBFU"><img alt="Discord" src="https://img.shields.io/badge/dynamic/json?url=https%3A%2F%2Fdiscord.com%2Fapi%2Fv10%2Finvites%2FDbAUG9hBFU%3Fwith_counts%3Dtrue&query=%24.approximate_member_count&label=Discord&logo=discord&logoColor=white&color=5865F2&suffix=%20members"></a>
  </h1>
</div>

Nightcap is Roblox on Linux, tuned for desktop play. It is a Mocktail fork
that keeps up with Roblox updates, with extra bug fixes, custom assets and
more. It runs the Android `x86_64` Roblox client on Linux, including a Linux
userspace hosted by FreeBSD's Linuxulator. It provides the Android ABI and JNI
pieces the client expects, then connects them to SDL3 and Vulkan or OpenGL on
the Linux side.

This is the Android edition of Nightcap. The
[Mac edition](https://github.com/CoderDayton/nightcap-mac) runs Roblox's macOS
desktop client instead.

Nightcap is an independent community project. It is not affiliated with Roblox
Corporation or VinegarHQ and does not distribute the Roblox client.

## Two editions

| Edition          | Runs                          | Repo                                                                    |
| ---------------- | ----------------------------- | ----------------------------------------------------------------------- |
| Nightcap Android | Roblox's Android app          | this repo                                                               |
| Nightcap Mac     | Roblox's macOS desktop client | [CoderDayton/nightcap-mac](https://github.com/CoderDayton/nightcap-mac) |

## About this fork

Nightcap is a fork of [komaruworld/mocktail](https://github.com/komaruworld/mocktail)
with extra fixes for playing on a PC. The program and config paths keep the
`mocktail` name so upstream fixes still apply cleanly. The app ID is
`io.github.CoderDayton.nightcap`, so Nightcap and upstream can be installed
side by side.

- **Roblox updates.** New versions work soon after release. The last working
  one is kept if an update fails.
- **More games.** Answers a server check some experiences use, so you can join
  and stay.
- **Login and voice chat.** Captchas finish, and your mic survives updates.
- **Mouse and keyboard.** The PC home screen and side menu, raw mouse input,
  and your own cursor theme.
- **Performance.** Less idle CPU use and faster texture loading.
- **Custom assets.** Cursors, fonts and sounds go in
  `~/.local/share/mocktail/asset_overlay`, same layout as Sober's. Settings >
  Mods swaps Roblox's fonts for one of yours, sets the arrow, pointer and text
  cursors from any PNG, and swaps the death, jump and other character sounds.
- **Overlays.** FPS, ping, the keys you press, and the server's location when
  you join. Press F8 in game to move, resize and switch them.
- **Discord.** Shows the game you're playing.
- **Plugins.** Small JavaScript add-ons, such as a Now Playing panel, each in
  its own sandbox with only the permissions you accept at install. Settings >
  Plugins imports a plugin folder or `.zip`, checks it first, and starts a new
  one from a TypeScript starter.
- **Settings window.** Every option in one place.

More: [custom textures](textures/README.md) ·
[performance](docs/PERFORMANCE.md) · [FFlags](docs/FFLAGS.md) · [plugins](docs/plugins/README.md) ·
[FAQ](FAQ.md) · [changelog](CHANGELOG.md)

## Quick install

```bash
curl -fsSL https://coderdayton.github.io/nightcap/install.sh | bash
```

The script offers what fits your system, best first: the AUR on Arch-based
systems (the release build, or built from the newest source), the package on
Fedora 44/45 and Ubuntu 26.04+, the Flatpak, and the AppImage. Downloads are
installed only when they match the release's signed `SHA256SUMS`. On aarch64,
which has no packages, it builds the release's tag from source into `~/.local`
instead, after offering to install the build packages. Run it again to
update. Options go after `bash -s --`, for example
`... | bash -s -- --method flatpak`; `--uninstall` removes Nightcap, and
`--purge` also deletes its settings and downloaded Roblox.

## Install with AppImage

Grab the AppImage from the
[latest release](https://github.com/CoderDayton/nightcap/releases/latest),
make it executable, and run it:

```bash
chmod +x Nightcap-x86_64.AppImage
./Nightcap-x86_64.AppImage
```

On first run it offers to add Nightcap to your app menu. If you move the
AppImage, run it once from its new place and the entry follows it.

## Install on Arch Linux from the AUR

[`nightcap-bin`](https://aur.archlinux.org/packages/nightcap-bin) installs the
prebuilt latest release, with nothing to compile.
[`nightcap-git`](https://aur.archlinux.org/packages/nightcap-git) builds the
current `main` branch. Both are maintained by
[@dim-ghub](https://github.com/dim-ghub):

```bash
paru -S nightcap-bin    # or: yay -S nightcap-bin
paru -S nightcap-git    # latest main, built from source
```

Install one or the other; they replace each other.

## Install with Flatpak

```bash
flatpak install --user https://coderdayton.github.io/nightcap/nightcap.flatpakref
flatpak run io.github.CoderDayton.nightcap
```

Updates arrive through `flatpak update`. Nightcap is not on Flathub yet.

A nightly build of `main` installs beside it and shares its settings:

```bash
flatpak install --user https://coderdayton.github.io/nightcap/nightcap-nightly.flatpakref
flatpak run --branch=nightly io.github.CoderDayton.nightcap
```

`flatpak make-current --user io.github.CoderDayton.nightcap stable` points
the app menu back at the regular build.

## Distribution packages

Each release also carries a DEB, an RPM for each supported Fedora release
(`fc44`, `fc45`), and a pacman package, with a signed `SHA256SUMS` covering
every file, on the
[releases page](https://github.com/CoderDayton/nightcap/releases/latest).
Pick the RPM whose `fc` number matches your Fedora:

```bash
sudo apt install ./nightcap_<version>_amd64.deb
sudo dnf install ./nightcap-<version>-1.fc45.x86_64.rpm
sudo pacman -U nightcap-<version>-1-x86_64.pkg.tar.zst
```

They install `/usr/bin/mocktail`, so they conflict with upstream's `mocktail`
package.

Nightcap is in no other distribution repository.

Or build and install from source using the steps under
[Building](#building).

## How it works

```
Roblox APK -> signature and ABI checks -> Bionic + JNI -> SDL3 + Vulkan/OpenGL
```

The APK is checked before any native code is loaded. It is downloaded on first
launch and is not bundled with Nightcap. The last working copy is kept in case
an update fails.

An interrupted update leaves `.previous_good-recovery.json` or
`.previous_good-recovery.absent` in the payload store. The next update cleans it
up if the installed Roblox is intact, and old versions are kept until then. If it
is not intact, updates stay blocked: check `current.json` and
`previous_good.json` against the saved recovery state, then remove the marker.

<details>
<summary>Screenshots</summary>

![Roblox home in Nightcap](assets/screenshots/flatpak-home.png)

![Roblox gameplay in Nightcap](assets/screenshots/flatpak-gameplay-tower.png)

</details>

## Plugins

Plugins are small JavaScript add-ons that run beside the game, each in its
own sandbox. They can show panels over the game, set your Discord status, or
read Roblox's public APIs, but only what you agreed to when you installed
them.

- **Install one:** Settings > Plugins > Import a plugin, then pick its folder
  or `.zip`.
- **Make your own:** Settings > Plugins > New plugin. That starts one from the
  TypeScript starter and opens its folder.

Docs:

- [Plugin guide](docs/plugins/README.md): installing, permissions, and
  writing your first plugin.
- [API reference](docs/plugins/reference.md): every call, event and
  `plugin.json` field.
- [HUD panels](docs/plugins/panels.md): drawing over the game.
- [TypeScript starter](docs/plugins/examples/typescript-starter/README.md)
  and the [Now Playing example](docs/plugins/examples/now-playing/README.md).

## FFlag overrides

Put a JSON object in `$XDG_CONFIG_HOME/mocktail/fflags.json` (usually
`~/.config/mocktail/fflags.json`). Nightcap applies it on the next launch.
[docs/FFLAGS.md](docs/FFLAGS.md) lists recommended flags, ones to avoid, and
which flags Nightcap sets itself.
The **FFlags** page in the [settings window](#settings) edits
this file: each known flag says what it does, like more FPS or less video
memory, and what it costs. Flags can be
turned off without deleting them, and sets of flags are kept as presets in
`fflags-presets.json` beside it. **Edit as Text** edits the file by hand, and
does not save text that Nightcap could not load.

PC profiles use the legacy Charts page by default to avoid the blank screen
caused by `Color3` errors in the newer SDUI page. An explicit
`FFlagLuaAppChartsAppPage` override takes precedence over this default.

PC profiles also set `FIntFlyoutTestVariantRollout12` to `2`, which shows the
desktop side panel menu. An explicit override takes precedence.

PC profiles set `FFlagDebugDisableDRS` to `true`. Roblox's dynamic resolution
otherwise draws the 3D scene a pixel smaller than the window and stretches it,
which blurs everything but the UI. Set it to `false` to let Roblox lower the
resolution when the frame rate drops.

```json
{
  "FFlagExample": "True",
  "DFIntExample": "120"
}
```

## Settings

Open the settings window from the app menu: right-click Nightcap and pick
Settings. Or run:

```sh
mocktail --settings
```

With the Flatpak, run
`flatpak run io.github.CoderDayton.nightcap --settings`. To open it with a
key, bind that command to a keyboard shortcut in your desktop's settings. If
Settings is missing from the menu right after you install, log out and back
in.

The window edits `~/.config/mocktail/config.yaml`. It keeps your comments
and layout, saves each change at once, and does not save a value Nightcap
could not start with. The overlay settings apply at once, even in game.
Other changes apply the next time Nightcap starts. If Nightcap is open, the
window offers to restart it, except in the Flatpak.

You can also edit the file by hand. Useful options:

- `graphics.frame_rate_limit: display` to unlock FPS to your monitor's rate.
- `graphics.vsync: off` for the lowest lag, at the cost of tearing.
- `vr.frame_rate_limit` sets the cap in VR. It defaults to `unlimited`, and the
  headset shows the newest frame at each refresh; use `-1` for Roblox's 60 FPS
  cap, or the headset's refresh rate to skip frames it never shows.
- `graphics.backend: opengl` if Vulkan does not work on your GPU.

## Building

Linux `x86_64` is supported. Experimental FreeBSD 15.1 Linuxulator support has
been tested with an `x86_64` Fedora 44 userspace. On FreeBSD, Nightcap runs
inside Linuxulator; it is not a native FreeBSD binary. Building requires CMake
3.20+, Git, pkg-config, LLD, binutils, a C++17 compiler, SDL 3.4+, SDL3_ttf,
Vulkan, EGL, libplacebo, fontconfig, libcurl, OpenSSL, libelf, libyaml, libpng,
minizip, Capstone 5, utf8proc, nlohmann/json, GTK4, libadwaita 1.6+, and
WebKitGTK 6.0. FFmpeg's libavcodec is optional: without it, in-game video
stays black. libsecret is optional: without it, `auth.use_libsecret` has no
effect and the sign-in stays in a private file.

See the [FreeBSD Guide](packaging/freebsd/README.md) for setup and launch instructions.

<details>
<summary>Ubuntu 26.04+</summary>

```bash
sudo apt update
sudo apt install build-essential cmake git ninja-build pkg-config lld \
  libsdl3-dev libsdl3-ttf-dev libcurl4-openssl-dev libssl-dev \
  nlohmann-json3-dev libyaml-dev libpng-dev libelf-dev libminizip-dev \
  libcapstone-dev libgtk-4-dev libadwaita-1-dev libwebkitgtk-6.0-dev \
  libsecret-1-dev \
  libutf8proc-dev libfontconfig1-dev libegl-dev libvulkan-dev \
  libplacebo-dev libavcodec-dev zlib1g-dev
```

</details>

<details>
<summary>Arch Linux</summary>

```bash
sudo pacman -S --needed base-devel cmake git ninja pkgconf lld sdl3 sdl3_ttf \
  curl openssl nlohmann-json libyaml libpng libelf minizip capstone gtk4 \
  libadwaita libsecret webkitgtk-6.0 libutf8proc fontconfig libglvnd \
  libplacebo ffmpeg vulkan-headers vulkan-icd-loader zlib
```

</details>

<details>
<summary>Fedora 44+</summary>

```bash
sudo dnf install gcc-c++ cmake git ninja-build pkgconf-pkg-config lld \
  SDL3-devel SDL3_ttf-devel libcurl-devel openssl-devel \
  nlohmann-json-devel libyaml-devel libpng-devel elfutils-libelf-devel \
  minizip-ng-compat-devel \
  capstone-devel gtk4-devel libadwaita-devel webkitgtk6.0-devel libsecret-devel \
  utf8proc-devel fontconfig-devel libglvnd-devel vulkan-headers \
  vulkan-loader-devel libplacebo-devel ffmpeg-free-devel zlib-ng-compat-devel
```

</details>

```bash
git clone --recurse-submodules https://github.com/CoderDayton/nightcap.git
cd nightcap
make build
./build/mocktail
```

To install it for your user, with an app menu entry and Roblox link handling:

```bash
make install PREFIX=~/.local
```

Use `sudo make install` instead to install system-wide under `/usr`. To make
Roblox website links open the build tree copy without installing, run
`make register-url-handler`.

To build and install the Flatpak from source, install `flatpak-builder` and run
`make flatpak`. It builds with 2 parallel jobs to keep memory use low. Pass
`FLATPAK_JOBS=N` to `make flatpak`, or set `MOCKTAIL_FLATPAK_JOBS=N` for
`scripts/build_flatpak.sh`, to change that. To build without installing, run
`make flatpak-build`; the result stays in `build-flatpak/`.

To run the same checks as CI before each commit and push, install
[lefthook](https://github.com/evilmartians/lefthook) and run once:

```bash
lefthook install
```

## VR

OpenXR VR support on Linux `x86_64` using WiVRn or SteamVR/ALVR.

VR finds the Roblox addresses it needs at start-up, so it follows Roblox
updates without a new Nightcap. If they can't be found, `--vr` stops with the
reason and `vr.mode: auto` starts on the desktop.

Every release package includes VR. The Flatpak can only use the Flathub
WiVRn (`io.github.wivrn.wivrn`).

### Run

Start WiVRn or SteamVR/ALVR and connect your headset first:

```bash
mocktail --vr
```

The VR tab of the settings window can instead start every launch in VR, or add
a **Play VR** button next to **Play**. `vr.mode: auto` starts in VR only when
SteamVR is running with a headset connected.

The OpenXR runtime is detected automatically. To pick one manually:

```bash
MOCKTAIL_VR_RUNTIME=wivrn mocktail --vr
# or
MOCKTAIL_VR_RUNTIME=alvr MOCKTAIL_GRAPHICS_BACKEND=direct-vulkan mocktail --vr
```

### Build with VR

Source builds compile VR when the `third_party/OpenXR-SDK` and
`third_party/smaa` submodules are checked out (`MOCKTAIL_ENABLE_VR` defaults
to `AUTO`). `-DMOCKTAIL_ENABLE_VR=ON` makes a missing submodule an error, `OFF`
leaves VR out, and `-DMOCKTAIL_USE_SYSTEM_OPENXR=ON` links the system OpenXR
loader instead of the submodule.

If you previously set `XR_RUNTIME_JSON`, unset it before switching runtimes.
Use `--no-vr` for desktop mode.

A keyboard opens in the headset when a text box takes focus. The rest is in
[docs/VR.md](docs/VR.md): menus and typing, every VR environment variable,
adding a Roblox build, and testing without a headset.

## License

Copyright (C) 2026-2027 CoderDayton

[Apache License 2.0](LICENSE). Third-party components keep their own licenses.

## Support

Support this fork by giving it a star or with:

<a href='https://ko-fi.com/U7U01WTJF9' target='_blank'><img height='36' style='border:0px;height:36px;' src='https://storage.ko-fi.com/cdn/kofi2.png?v=6' border='0' alt='Buy Me a Coffee at ko-fi.com' /></a>

LTC: `LdABR2ELRYrUESWZWrEk1uNx38gHHMuHUU`

Support the upstream project:

- USDT (TON): `UQCi6Yzcc9cOctoij6n_r1K90-OdVxAT0D_xo2UzGKkQaJDY`
- USDT (TRC20): `TNPMG9Vig2xiuo2r1QqnXRChPH7Vu28Jmx`
