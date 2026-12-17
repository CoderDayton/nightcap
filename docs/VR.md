# VR

Experimental OpenXR VR is opt-in: launch with `--vr`, or set `vr.mode` in
`config.yaml`:

- `off` (default) always starts on the desktop.
- `on` always starts in VR.
- `auto` starts in VR when SteamVR is already running with a connected
  headset, ALVR included, and on the desktop otherwise. It never starts
  SteamVR, so start SteamVR and connect the headset first.

To pick per launch instead, turn on **Play VR button** on the VR tab of the
settings window (`vr.play_button`): the launcher then shows **Play VR** next
to **Play**, which starts the game with `--vr`.

`--vr` and `--no-vr` override `vr.mode` for one launch. The older
`vr.enabled: true`/`false` still works as `on`/`off`. Everything here only
applies while VR is active. The [README](../README.md#experimental-vr) covers
building and running.

## Menus and typing

The home menu uses Roblox's `More` button. The desktop side panel is turned
off in VR, because the VR pointer cannot click it.

In games, VR uses the same floating toolbar as the Quest app, and you can
drag it. Roblox only turns that toolbar on for Quest, so Nightcap sets
`FFlagLuaAppIECVREnabled8`, `FFlagEnableUIManagerPackgify8` and
`FFlagSpatialUIEnableDrag` to `True` in VR. A value you set for one of them in
`fflags.json` is used instead. To get the older bottom bar back, turn off
**Floating toolbar** on the VR tab of the settings window, or set
`vr.spatial_toolbar: false` in `config.yaml`.

When a text box takes focus (chat, search), a keyboard opens in front of you,
below eye level. Point at a key and pull the trigger; a letter types when you
let go, and each key gives a short buzz. While you point at the keyboard, the
trigger types and does not click the game behind it.

- **Layout.** A full US layout without the function row or Ctrl/Alt. Shift
  applies to the next key and selects its upper symbol; Caps Lock stays on
  until you tap it again.
- **Accents.** Hold a letter such as `e`, `a` or `n` for a moment, slide onto
  the accent you want and let go. Letting go on the key types the first one.
  `.`, `-`, `$`, `!`, `?` and quotes have alternates too.
- **Editing.** `Left` and `Right` move the cursor, and so does the thumbstick
  while you point at the keyboard. **Select all** and **Paste** work like
  Ctrl+A and Ctrl+V. Hold Backspace or an arrow to repeat it.
- **Emoji.** The smiley key opens every emoji Roblox can show, read from the
  emoji font in the installed Roblox build. Tabs along the bottom jump
  between faces, people, nature, travel, symbols and flags; scroll with the
  thumbstick or by dragging the grid. Hold an emoji to pick a skin tone.
  `ABC` goes back to the letters.
- **Moving it.** Grab the bar under the keyboard with the trigger and move
  it; it turns to face you. It opens in that spot, relative to where you
  are facing, from then on, also after a restart. The spot is kept in
  `vr_keyboard.json` in Nightcap's state folder; delete it to go back to the
  default spot.

The keyboard icon closes the keyboard and leaves the text box. Set
`MOCKTAIL_VR_KEYBOARD=0` to turn the keyboard off.

## Environment variables

The VR page in Settings (`mocktail --settings`) sets the `vr.*` keys in
`config.yaml` named below. A variable overrides its key for one launch.

## Runtime and display

| Variable | Default | Effect |
| --- | --- | --- |
| `MOCKTAIL_VR_ENABLED` | `0` | Same as `--vr` (`1`) or `--no-vr` (`0`). |
| `MOCKTAIL_VR_RUNTIME` | `auto` | OpenXR runtime: `auto`, `system`, `wivrn`, `monado`, `steamvr` or `alvr`. `wivrn` also finds the Flathub WiVRn, and `steamvr` the Flatpak Steam's SteamVR. `XR_RUNTIME_JSON` overrides it. Key: `vr.runtime`. The settings window marks runtimes that are not installed. |
| `XR_RUNTIME_JSON` | unset | A runtime's manifest, used instead of `MOCKTAIL_VR_RUNTIME`. Key: `vr.runtime_manifest` (absolute path). |
| `MOCKTAIL_VR_SRGB` | `auto` | Eye swapchain format. `auto` uses sRGB, except on SteamVR, which expects UNORM. `1` forces sRGB, `0` forces UNORM. Key: `vr.srgb` (`auto`, `true`, `false`). |
| `MOCKTAIL_VR_BACKEND` | `xr` | `native` keeps Roblox's stereo rendering without an OpenXR runtime, for debugging. |
| `MOCKTAIL_VR_FRAME_RATE_LIMIT` | `unlimited` | Frame-rate cap in VR, same values as `graphics.frame_rate_limit` (also `vr.frame_rate_limit`). With `unlimited` the headset's refresh rate paces frames. |
| `MOCKTAIL_VR_ANTI_ALIASING` | `fxaa` | Same as `vr.anti_aliasing`. Roblox draws the VR eyes without anti-aliasing, so each eye is filtered on its way to the headset (Vulkan only). `fxaa` is the cheapest; `smaa` finds edges more precisely and keeps text sharper; `off` sends them as rendered. |
| `MOCKTAIL_VR_RENDER_SCALE` | `1.0` | Scales each axis of the runtime's recommended eye size, `0.25` to `2.0`. Key: `vr.render_scale`. |
| `MOCKTAIL_VR_UNPACED` | `1` | Roblox renders without waiting for the headset; each headset refresh shows the newest frame. `0` makes every Roblox frame wait for the headset's next frame slot. |
| `MOCKTAIL_VR_DESKTOP_MIRROR` | `1` | `0` stops copying the left eye to the desktop window. Key: `vr.desktop_mirror`. |
| `MOCKTAIL_VR_MIRROR_SHM` | unset | A shared-memory name such as `/nightcap-mirror` publishes both eyes for an external viewer. The segment is private to your user. |
| `MOCKTAIL_VR_KEYBOARD` | `1` | `0` turns off the in-headset keyboard. Key: `vr.keyboard`. |
| `MOCKTAIL_VR_SPATIAL_TOOLBAR` | `on` | Same as `vr.spatial_toolbar`. `off` keeps the older bottom bar in games. |

## Hands and scale

| Variable | Default | Effect |
| --- | --- | --- |
| `MOCKTAIL_VR_HAND_POSE_SOURCE` | `aim` | `grip` orients hands from the controller grip pose instead of the aim pose. Key: `vr.hand_pose_source`. |
| `MOCKTAIL_VR_HAND_PITCH_OFFSET` | `-20` | Degrees added to Roblox's own hand pitch. Key: `vr.hand_pitch_offset` (`-90` to `90`). |
| `MOCKTAIL_VR_HAND_PITCH` | unset | Replaces the total hand pitch, in degrees. |
| `MOCKTAIL_VR_WORLD_SCALE` | `1.0` | Scales head, hand and eye offsets. `MOCKTAIL_VR_EYE_OFFSET_SCALE` is an older name for it. Key: `vr.world_scale` (`0.1` to `10`). |

## Performance tracing

| Variable | Default | Effect |
| --- | --- | --- |
| `MOCKTAIL_VR_PERF` | unset | `1` logs per-stage frame timings and counters once a second. `present_interval` is the frame time; `desktop_mirror`, `copy_record` and `copy_fence_wait` show time the CPU spent on VR copies. |
| `MOCKTAIL_VR_MEASURE_START_NS`, `MOCKTAIL_VR_MEASURE_END_NS` | unset | Limit `MOCKTAIL_VR_PERF` to a `CLOCK_MONOTONIC` window. |
| `MOCKTAIL_VR_POSE_LOG_INTERVAL` | `240` | Frames between head-pose log lines. |

## Diagnostics builds

These only work in builds configured with `-DMOCKTAIL_VR_DIAGNOSTICS=ON`.
Release builds ignore them.

| Variable | Default | Effect |
| --- | --- | --- |
| `MOCKTAIL_VR_POSE_SOURCE` | `runtime` | `script` drives the head from a scripted motion instead of the headset, for testing without wearing it. |
| `MOCKTAIL_VR_POSE_AMPLITUDE_POSITION`, `_YAW`, `_PITCH` | `0.25`, `0.5`, `0.17` | Scripted motion size, in metres and radians. |
| `MOCKTAIL_VR_POSE_PERIOD_POSITION`, `_ROTATION` | `240`, `360` | Scripted motion period, in frames. |
| `MOCKTAIL_VR_XR_EVIDENCE_DIR` | unset | Writes submitted eye images to this directory. |
| `MOCKTAIL_VR_XR_EVIDENCE_INTERVAL` | `20` | Frames between evidence images. |

## Roblox build addresses

VR hooks addresses that change with every Roblox build. Before Roblox loads,
Nightcap finds them in `libroblox.so` from RTTI, anchor strings, fast-flag
entries and code shape, and checks each one against Roblox's code. This reads
the library into a scratch copy of about 130 MiB that is freed right after.
It finds them again in the loaded library before it hooks anything. The log
shows the cost:

```text
[vr-device] checked VR addresses in .../libroblox.so (39.2 ms, 129 MiB scratch): ok
[vr-device] resolved VR addresses in 22.5 ms: vtable=+0x... ...
```

If a step fails, `--vr` stops at start-up with the reason, and `vr.mode: auto`
starts on the desktop:

```text
[vr-device] checked VR addresses in .../libroblox.so (38.0 ms, 129 MiB scratch): could not resolve ...
```

That means Roblox changed the code VR depends on. Report it with the session
log.

To check real libraries, set `MOCKTAIL_TEST_VR_PAYLOADS` to a folder of
`<build>-<build id>/libroblox.so` payloads and run
`ctest -R VrAddressResolver -V`. It prints the addresses and the resolve time
for each one.

## Testing without a headset

[Monado](https://monado.freedesktop.org) can stand in for a headset. Its
`qwerty` driver gives a head and two controllers that you move with the
keyboard and mouse:

```bash
QWERTY_ENABLE=1 XRT_DEBUG_GUI=1 monado-service
```

Then, in another terminal:

```bash
XR_RUNTIME_JSON=/usr/share/openxr/1/openxr_monado.json ./build/mocktail --vr
```

The keys work while Monado's debug window has focus. The simulated display is
small, so text in the headset view looks coarse.

Two tests need an OpenXR runtime and skip without one. To run them, start
Monado with no window and opt in:

```bash
XRT_COMPOSITOR_NULL=1 monado-service &
XR_RUNTIME_JSON=/usr/share/openxr/1/openxr_monado.json MOCKTAIL_TEST_XR_GLES=1 \
  ctest --test-dir build -R GlesVrTransportTest.OpenXr
```
