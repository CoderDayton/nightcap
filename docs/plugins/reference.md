# Plugin reference

Everything a plugin can use. New to plugins? Start with the
[README](README.md), which installs one and writes a first plugin.

- [plugin.json](#pluginjson)
- [Preferences](#preferences)
- [The SDK](#the-sdk)
- [Events](#events)
- [FastFlags](#fastflags)
- [Limits](#limits)
- [Files on disk](#files-on-disk)

## plugin.json

Every plugin folder has a `plugin.json`. `id` and `name` are required, and so
is `version` when the plugin has code (an `entry`).

```json
{
  "id": "server-region",
  "name": "Server Region",
  "version": "1.2.0",
  "author": "you",
  "description": "Shows which region your server is in.",
  "entry": "main.js",
  "capabilities": ["game.read", "net.fetch", "panels"],
  "requires": [],
  "preferences": []
}
```

| Key | What it is | Rules |
| --- | --- | --- |
| `id` | The plugin's name in code. The folder must have the same name. | 2 to 48 lowercase letters, digits and `-`. Can't start or end with `-`, can't start with `nightcap`, and can't be `data`, `flags` or `prefs`. |
| `name` | The name people see. | Up to 64 characters. |
| `version` | Your version number. | Like `1.2.0`. Required with an `entry`. |
| `author`, `description` | Shown to people. | Up to 64 and 300 characters. |
| `entry` | The JavaScript file to run. | A `.js` file inside the folder. Leave it out for a plugin that only ships [FastFlags](#fastflags). |
| `capabilities` | The permissions it asks for. | See [Permissions](README.md#permissions). |
| `requires` | Other plugins' ids that start first. | |
| `preferences` | Settings people can change. | See [Preferences](#preferences). |

## Preferences

Preferences are settings for people using your plugin. You declare them, and
read them with [`prefs`](#prefs).

```json
"preferences": [
  { "key": "corner", "type": "choice", "title": "Corner", "default": "top-right",
    "options": [ { "value": "top-right", "label": "Top right" },
                 { "value": "bottom-left", "label": "Bottom left" } ] },
  { "key": "speed", "type": "int", "title": "Speed", "default": 5,
    "minimum": 1, "maximum": 10, "step": 1 },
  { "key": "sound", "type": "bool", "title": "Play a sound", "default": true },
  { "key": "nickname", "type": "text", "title": "Nickname", "default": "",
    "maxLength": 32 }
]
```

| Type | Value | Extra keys |
| --- | --- | --- |
| `bool` | `true` or `false` | |
| `int` | a whole number | `minimum`, `maximum`, `step` |
| `choice` | one of the `options` values | `options`: 1 to 64 `{ value, label }` |
| `text` | text | `maxLength`, up to 4096 |

Every preference needs `key`, `type`, `title` and a `default`. It can also have
a `description` (up to 300 characters) and a `group`. Keys are lowercase
letters, digits, `_`, `-` and `.`. A plugin can have up to 64.

The values people pick are saved in `plugins/prefs/<id>.json`, as
`{ "key": value }`. People change them on the plugin's page in Settings, or by
editing that file. Changes reach a running plugin within a moment, through
`prefs.on("change")`. A value that doesn't fit its preference falls back to the
default, and the log says so.

## The SDK

Plugins import what they need from `nightcap:plugin`:

```js
import { game, panel, data } from "nightcap:plugin";
```

Every call that needs a permission throws a `PermissionError` without it.
Bad arguments throw a `TypeError` or a `RequestError` that says what's wrong.
Most calls return a promise, so use `await`.

`console.log`, `console.warn` and `console.error` write to Nightcap's log as
`[plugins] <id>: <text>`. `setTimeout` and `setInterval` work as usual.

### session

No permission needed.

| Name | What it does |
| --- | --- |
| `session.edition` | `"nightcap"` |
| `session.version` | Nightcap's version. |
| `session.on("stop", fn)` | Runs `fn` when Nightcap is closing. Save anything you need here. |
| `session.on("roblox", fn)` | Runs `fn({ version, versionCode })` with the Roblox build, such as `"2.748.1013"`. |
| `session.on("ready", fn)` | Runs `fn()` once Roblox has drawn its first frame. Wait for this before showing a panel over the game. |

Plugins start before Nightcap has checked which Roblox build it's running, and
before Roblox draws anything, so both come as events. Each happens once per
launch, and a handler added after it happened, even after an `await`, is
still called with it.

### game

Needs `game.read`.

| Call | Returns |
| --- | --- |
| `game.state()` | `{ phase, placeId?, universeId?, jobId? }` |
| `game.on("phase", fn)` | Runs `fn(state)` each time the phase changes. |

`phase` is `"browsing"`, `"joining"` or `"playing"`. `jobId` is the server.

### account

Needs `account.read`.

| Call | Returns |
| --- | --- |
| `account.get()` | `{ userId }`, or `null` when nobody is signed in. |

### config

The Nightcap settings that apply while Roblox runs, named by their
`config.yaml` keys, such as `"overlay.fps"`. Restart-only settings are refused.

| Call | Needs | What it does |
| --- | --- | --- |
| `config.get(key)` | `config.read` | The value saved in `config.yaml`, or the default. |
| `config.all()` | `config.read` | Every such key and its value. |
| `config.set(key, value)` | `config.write` | Saves the value, which applies within a second. `null` restores the default. |

A value must be one the Settings window takes. The saved change stays after
your plugin is removed. An environment variable that sets the same thing still
wins for that run.

Three can be read but not set:
`integrations.discord_rpc.join.public_servers_only`,
`integrations.discord_rpc.application_id` and `performance.memory_limit_mb`.
`join.enabled` can't be turned on while private servers can be joined, and the
Discord `images.large` and `images.small` take only what `presence.set` takes,
`{place_icon}` or `""`.

### media

Needs `media.read`. Reads the song or video playing on the computer, from
Spotify first, then any other player that's playing.

| Call | Returns |
| --- | --- |
| `media.now()` | `{ player, title, artist, album, playing, positionMs, lengthMs }`, or `null` |
| `media.on("track", fn)` | Runs `fn(track)` when the song or play state changes. |

Nightcap checks every 2 seconds, and only sends `track` when something besides
the position changed. To show a moving clock, add the time since the last
update to `positionMs` yourself, as the [Now Playing](examples/now-playing/)
example does.

### panel

Needs `panels`. See [panels.md](panels.md) for placement, styles and every
node type.

| Call | Returns |
| --- | --- |
| `panel.hud(spec)` | A handle `{ id, update(change), close() }` |
| `handle.update(change)` | Changes the panel. A node replaces the body; anything else is a patch. |
| `handle.close()` | Removes the panel. |

### server

Needs `server.read`.

| Call | What it does |
| --- | --- |
| `server.on("info", fn)` | Runs `fn(info)` about once a second while you're in a game, and `fn(null)` when you leave. |

`info` is `{ address, port, ping, fps, location }`:

- `ping` is your ping to the server in milliseconds, the same as the server-info
  HUD shows. It's `null` for the first few seconds in a game.
- `location` is where the server is, such as `"Frankfurt, Hesse, DE"`, or
  `null` until it's known. Nightcap looks it up in the community server list,
  or asks ipinfo.io about a server not on it, only while a plugin with
  `server.read` is running or the location popup is on.

For how many people are on the server, use
[`roblox.games.servers`](#roblox) and find yours by `game.state().jobId`.

### notify

Needs `notify.send`.

```js
await notify.send({ title: "Friend online", body: "Builderman joined a game" });
```

`title` is required (up to 128 characters) and `body` is optional (up to 1024).
The notification starts with your plugin's name. You can send 3 at once, then
one every 5 seconds.

### presence

Needs `presence.set`. Sets the Discord status that Nightcap shows. Works only
while Nightcap's own Discord status is off.

```js
await presence.set({ details: "Building a castle", state: "Day 3",
                     startedAt: Date.now() });
await presence.clear();
```

| Key | What it is |
| --- | --- |
| `details`, `state` | Two lines of text, up to 128 characters each. Give at least one. |
| `image` | A Discord asset key, or an `https` link to `*.rbxcdn.com`, such as a URL from `roblox.thumbnails`. Discord fetches links itself, so other hosts are refused. |
| `startedAt` | A time in milliseconds, such as `Date.now()`. Discord counts up from it. |

### data

Needs `data`. A small key-value store for your plugin, kept between sessions.
Values are anything JSON can hold.

| Call | What it does |
| --- | --- |
| `data.get(key)` | Returns the value, or `null`. |
| `data.set(key, value)` | Saves a value. |
| `data.delete(key)` | Removes it. |
| `data.all()` | Returns every key and value. |

Everything together must fit in 1 MiB.

### storage

Needs `storage`. Your plugin's own folder for bigger things, up to 50 MiB and
10,000 files.

| Call | What it does |
| --- | --- |
| `storage.write(path, contents)` | Saves text or bytes (`Uint8Array`). |
| `storage.read(path)`, `.json(path)`, `.bytes(path)` | Reads a file, or `null` if it's missing. |
| `storage.list(path)` | Lists a folder. |
| `storage.delete(path)` | Removes a file. |

### files

No permission needed. Reads files shipped inside your plugin's folder, such as
a `config.json`, up to 4 MiB each.

| Call | Returns |
| --- | --- |
| `files.read(path)` | The text, or `null` if it's missing. |
| `files.json(path)` | The parsed JSON. |
| `files.bytes(path)` | A `Uint8Array`. |

### net

Needs `net.fetch`.

```js
const response = await net.fetch("https://games.roblox.com/v1/games?universeIds=1");
if (response.ok) console.log(await response.json());
```

- `net.fetch(url, { method, headers, body })` works like the browser's
  `fetch`. The response has `status`, `ok`, `headers`, `text()`, `json()` and
  `bytes()`.
- Only `https` on port 443, to Roblox's public APIs (`users`, `friends`,
  `presence`, `games`, `thumbnails`, `groups`, `badges`, `avatar` and
  `catalog.roblox.com`), `*.rbxcdn.com` and `discord.com`. Redirects are
  checked the same way.
- `discord.com` can only be read: GET and HEAD.
- Up to 4 requests at once, a 1 MiB request body, a 4 MiB response, and 15
  seconds each.

### roblox

Shortcuts for Roblox's public APIs. Each needs `net.fetch`. Leaving out a
user ID means the signed-in account, which also needs `account.read`.

| Call | Host |
| --- | --- |
| `roblox.users.get(id?)` | `users.roblox.com` |
| `roblox.users.find(["name", ...])` | `users.roblox.com` |
| `roblox.friends.count(id?)` | `friends.roblox.com` |
| `roblox.presence.get([userId, ...])` | `presence.roblox.com` |
| `roblox.games.get([universeId, ...])` | `games.roblox.com` |
| `roblox.games.servers(placeId, { cursor }?)` | `games.roblox.com` |
| `roblox.thumbnails.headshots([userId, ...])` | `thumbnails.roblox.com` |
| `roblox.thumbnails.placeIcons([placeId, ...])` | `thumbnails.roblox.com` |
| `roblox.groups.ofUser(id?)`, `roblox.groups.get(groupId)` | `groups.roblox.com` |

Lists take 1 to 100 IDs.

`roblox.games.servers` gives one page of up to 100 public servers as
`{ servers, next }`. Each server is `{ id, playing, maxPlayers, fps,
averagePing }`, where `averagePing` is the players' average, not yours. Pass
`next` as `cursor` for the next page; it's `null` on the last one.

```js
const { jobId, placeId } = await game.state();
let page = await roblox.games.servers(placeId);
let mine = page.servers.find((s) => s.id === jobId);
while (!mine && page.next) {
  page = await roblox.games.servers(placeId, { cursor: page.next });
  mine = page.servers.find((s) => s.id === jobId);
}
if (mine) console.log(`${mine.playing} / ${mine.maxPlayers} players`);
```

### flags

`flags.list()` and `flags.get(name)` need `flags.read`. `flags.set` needs
`flags.write`. See [FastFlags](#fastflags).

| Call | Returns |
| --- | --- |
| `flags.list()` | Every set flag: `{ name: { value, source } }` |
| `flags.get(name)` | `{ value, source }`, or `null` |
| `flags.set(name, value)` | Sets a flag for the next launch. `null` removes yours. |

### events

Plugins can talk to each other. Publishing needs `events.publish`, listening
needs `events.subscribe`.

```js
// In the plugin "scores":
await events.publish("high-score", { points: 1200 });

// In another plugin:
events.on("scores/high-score", (payload) => console.log(payload.points));
```

Event names are lowercase letters, digits, `.`, `_` and `-`. Others hear them
as `<your id>/<name>`. A payload is up to 16 KiB, and a plugin can listen to
up to 64 events.

### prefs

No permission needed. Reads your [preferences](#preferences).

| Call | Returns |
| --- | --- |
| `prefs.get(key)` | The current value. |
| `prefs.all()` | Every key and value. |
| `prefs.on("change", fn)` | Runs `fn({ key, value })` when someone changes one. |

## Events

Besides `events.on`, these arrive through the matching `.on`:

| Event | Listen with | Needs |
| --- | --- | --- |
| Nightcap is closing | `session.on("stop", fn)` | |
| Nightcap knows the Roblox version | `session.on("roblox", fn)` | |
| Roblox has drawn its first frame | `session.on("ready", fn)` | |
| The game phase changed | `game.on("phase", fn)` | `game.read` |
| The song changed | `media.on("track", fn)` | `media.read` |
| Server info, once a second in a game | `server.on("info", fn)` | `server.read` |
| A preference changed | `prefs.on("change", fn)` | |

## FastFlags

A plugin can ship FastFlags in a `flags.json` beside its `plugin.json`, in the
same format as your own `fflags.json`. They apply at the next launch while the
plugin is enabled. With `flags.write`, it can also change flags while running.

Your own `fflags.json` always wins over every plugin.

## Limits

Each plugin gets its own share, so one plugin can't starve another.

| Limit | Value |
| --- | --- |
| Memory | 64 MiB |
| One run of code without a pause | 1 second |
| CPU | a quarter of one core, with short bursts |
| Code | 1 MiB |
| Timers | 1000 |
| Calls | 20 per second, bursts of 100 |
| Log lines | 20 per second, bursts of 100, up to 4 KiB each |
| Events waiting | 256 |
| HUD panels | 2 |

A plugin that goes over memory or run time is stopped. The others keep going.
If the whole plugin helper crashes, Nightcap restarts it after 2 seconds, and
waits longer each time, up to a minute.

## Files on disk

Everything lives in `~/.config/mocktail/plugins/`:

| Path | What it holds |
| --- | --- |
| `<id>/` | The plugin itself. |
| `state.json` | Which plugins are on, and what each may do. Settings writes it. |
| `status.json` | What the game last saw of each plugin: its state, why it stopped, and its last 20 lines of console output. The game writes it. |
| `prefs/<id>.json` | The preferences people picked. |
| `data/<id>.json` | The plugin's `data`. |
| `flags/<id>.json` | Flags set with `flags.set`. |

`storage` files live in `~/.local/share/mocktail/plugins/storage/<id>/`.
