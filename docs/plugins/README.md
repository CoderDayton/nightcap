# Plugins

Plugins add small features to Nightcap: a panel that shows the song you're
listening to, your Discord status for the game you're in, a notification
when a friend comes online, and so on.

Plugins are an early feature. There's no plugin store: you get a plugin as a
folder or a `.zip` from someone you trust, and manage it on the **Plugins**
page in Settings (`mocktail --settings`).

- [What a plugin can and can't do](#what-a-plugin-can-and-cant-do)
- [Install a plugin](#install-a-plugin)
- [Permissions](#permissions)
- [Turn a plugin off or remove it](#turn-a-plugin-off-or-remove-it)
- [Write your own](#write-your-own)
- [Writing in TypeScript](#writing-in-typescript)
- [Examples](#examples)

## What a plugin can and can't do

A plugin is a small JavaScript program. Nightcap runs every plugin in a
locked sandbox:

- It can't read your files, run programs or reach the internet on its own.
- It can only do what you agreed to when you installed it. See
  [Permissions](#permissions).
- It gets a fixed slice of memory and CPU, so a broken plugin can't slow your
  game down. If it misbehaves, Nightcap stops that plugin and keeps the
  others running.

## Install a plugin

A plugin is a folder with a `plugin.json` file in it. To share one, zip the
folder. Here's how to install one:

1. Open Settings and go to **Plugins**.
2. Under **Add plugins**, pick **Import a plugin**, then **Folder…** for a
   plugin folder or **Zip…** for a `.zip`. In the zip, `plugin.json` can be at
   the top or inside one folder.
3. Nightcap checks it and shows what it can do. Pick **Install** to add it,
   switched on with those permissions, or **Cancel** to leave nothing behind.
4. Start Nightcap. The plugin starts with it.

Import refuses a plugin that Nightcap couldn't start: a missing or invalid
`plugin.json`, a missing entry script, or more than 1 MiB of code. It also
refuses a plugin whose id is already installed, and a zip with links, paths
that leave its folder, more than 4096 files or more than 64 MiB. If a plugin
removed earlier left data, preferences or files under the same id, the dialog
says so, and installing clears them.

Import also looks through the code for things a plugin shouldn't need, such
as Node or QuickJS system modules, Roblox's sign-in cookie, Discord webhooks,
`eval` or long encoded blobs. When it finds any, the dialog lists each one by
file and line, and **Cancel** becomes the default. The check catches careless
or copied payloads, not a determined author; the sandbox is what holds either
way.

To install by hand instead, copy the folder into `~/.config/mocktail/plugins/`
(its name must match `id` in its `plugin.json`). It starts **Off**. Switch on
**Use this plugin** on its page in Settings, and it shows **Needs approval**:
it runs without its permissions until you pick **Review…** and allow them.
Your folder looks like this:

```text
~/.config/mocktail/
├── config.yaml
└── plugins/
    ├── state.json
    └── now-playing/
        ├── plugin.json
        └── main.js
```

Settings keeps which plugins are on, and what each may do, in
`plugins/state.json`.

> [!TIP]
> Each plugin's row on the Plugins page shows whether it's running, and its
> page shows its last lines of output. The full log has lines that start with
> `[plugins]`, in `~/.local/state/mocktail/logs/sessions/`.

## Permissions

A plugin lists what it wants under `capabilities` in its `plugin.json`.
Installing it allows all of them; if you don't want it to have one, don't
install it. Its page in Settings lists them under **What it can do**. Calls
for anything it didn't ask for fail with an error the plugin can handle.

When an update asks for more, the plugin shows **Needs approval**. It keeps
running with what it had until you pick **Review…** on its page and
**Allow**.

| Permission | What it allows |
| --- | --- |
| `game.read` | Knows when you browse, join or play, and which place and server. Not your account or what you type. |
| `account.read` | Knows which Roblox account you're on, by its user ID. |
| `media.read` | Sees the title, artist and album of what's playing on your computer, in Spotify, a browser tab or any other player. |
| `server.read` | Sees the game server's address and location, your ping and your frame rate. |
| `panels` | Shows panels over the game, styled by the plugin, so they may not show its name. |
| `notify.send` | Shows desktop notifications. |
| `presence.set` | Sets your Discord status. Other people can see it. Works only while Nightcap's own Discord status is off. |
| `config.read` | Sees the Nightcap settings that apply while Roblox runs. |
| `config.write` | Changes and saves those settings, including what your Discord status shows. |
| `data` | Keeps its own small data file. |
| `storage` | Keeps its own files, up to 50 MiB. It can't see yours. |
| `net.fetch` | Reads from Roblox's public APIs and Discord's. Nothing else, and never signed in as you. |
| `flags.read` | Sees which FastFlags are set and where each came from. |
| `flags.write` | Changes FastFlags at the next launch. Your own flags always win. |
| `events.publish` | Announces events under its own name, for other plugins. |
| `events.subscribe` | Hears other plugins' events. |

> [!WARNING]
> Only install plugins from people you trust. A plugin that asks for more
> than its job needs deserves a second look.

## Turn a plugin off or remove it

Open the plugin's page under **Plugins** in Settings:

- **Turn it off:** switch off **Use this plugin**, then restart Nightcap.
- **Hide its panels but keep it running:** switch on **Hide its HUD panels**.
- **Remove it:** pick **Remove…**. This deletes its folder, preferences,
  saved data, files and the FastFlags it set.

## Write your own

You need a text editor and a little JavaScript. The quickest start is
**New plugin → Create…** on the Plugins page: it writes the
[TypeScript starter](#writing-in-typescript) into a new folder and opens it.
To start from nothing, make a folder in `plugins/`, named after your plugin,
with two files.

**`plugins/hello-world/plugin.json`** describes the plugin:

```json
{
  "id": "hello-world",
  "name": "Hello World",
  "version": "1.0.0",
  "entry": "main.js",
  "capabilities": ["panels"]
}
```

**`plugins/hello-world/main.js`** is the code:

```js
import { panel } from "nightcap:plugin";

await panel.hud({
  anchor: "top-right",
  body: { type: "text", text: "Hello from my first plugin!" },
});
console.log("hello-world is running");
```

Switch it on and allow `panels` on its page in Settings, start Nightcap, and a
small panel shows in
the top-right corner. The `console.log` line shows in Nightcap's log as
`[plugins] hello-world: hello-world is running`.

Where to go next:

- [reference.md](reference.md): everything a plugin can use, with the rules
  for `plugin.json` and the limits.
- [panels.md](panels.md): how to place and style panels.

## Writing in TypeScript

TypeScript gives you autocomplete for every call and catches mistakes, such as
a misspelled anchor, before Nightcap runs anything. Nightcap runs JavaScript,
so you write `main.ts` and compile it to `main.js`.

The [TypeScript starter](examples/typescript-starter/) has everything set up:

1. In Settings, go to **Plugins → New plugin → Create…**, give it a name, and
   Nightcap writes the starter into its own folder and opens it. Or copy the
   `typescript-starter` folder into `plugins/` by hand, rename it to your
   plugin's id, and change `id` and `name` in its `plugin.json` to match.
2. Edit `main.ts`.
3. Compile it. You need [Node.js](https://nodejs.org):

   ```sh
   npx -p typescript tsc
   ```

   Run this inside the plugin's folder. It writes `main.js`.
4. Restart Nightcap.

The types are in
[`nightcap-plugin.d.ts`](examples/typescript-starter/nightcap-plugin.d.ts).
With that file next to your code, editors such as VS Code show what each call
takes and which permission it needs.

It works for plain JavaScript too. Put `nightcap-plugin.d.ts` next to
`main.js`, and start `main.js` with these two lines:

```js
// @ts-check
/// <reference path="nightcap-plugin.d.ts" />
```

## Examples

| Example | What it shows |
| --- | --- |
| [Now Playing](examples/now-playing/) | The song playing in Spotify, with a live progress bar and a small equalizer. Uses `media.read`, `panels`, preferences and Discord status. |
| [TypeScript starter](examples/typescript-starter/) | A small plugin in TypeScript to start your own from: a panel that shows the game's phase and a greeting you can change. |
