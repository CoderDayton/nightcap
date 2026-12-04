# Plugins

Plugins add small features to Nightcap: a panel that shows the song you're
listening to, your Discord status for the game you're in, a notification
when a friend comes online, and so on.

Plugins are an early feature. There's no plugin store or Settings page for
them yet, so you install and turn them on by hand, as this page shows.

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
- It can only do what you allowed in its [permissions](#permissions).
- It gets a fixed slice of memory and CPU, so a broken plugin can't slow your
  game down. If it misbehaves, Nightcap stops that plugin and keeps the
  others running.

## Install a plugin

A plugin is a folder with a `plugin.json` file in it. Here's how to install
one:

1. Open Nightcap's config folder: `~/.config/mocktail/`.
2. Make a folder named `plugins` there, if it doesn't exist yet.
3. Copy the plugin's folder into `plugins`. The folder's name must match the
   plugin's `id` in its `plugin.json`.
4. Turn it on in `plugins/state.json`. Create the file if it doesn't exist:

   ```json
   {
     "version": 1,
     "plugins": {
       "now-playing": {
         "enabled": true,
         "granted": ["media.read", "panels"]
       }
     }
   }
   ```

   - `enabled` turns the plugin on.
   - `granted` lists the permissions you allow. Pick them from the plugin's
     `capabilities` in its `plugin.json`, and read [Permissions](#permissions)
     first.
5. Start Nightcap. The plugin starts with it.

Your folder now looks like this:

```text
~/.config/mocktail/
├── config.yaml
└── plugins/
    ├── state.json
    └── now-playing/
        ├── plugin.json
        └── main.js
```

> [!TIP]
> To check that a plugin started, look in Nightcap's log for lines that
> start with `[plugins]`. Logs are in `~/.local/state/mocktail/logs/sessions/`.

## Permissions

A plugin lists what it wants under `capabilities` in its `plugin.json`. It
gets only the ones you also put under `granted` in `state.json`. Anything you
leave out, it can't use.

| Permission | What it allows |
| --- | --- |
| `game.read` | Knows when you browse, join or play, and which place and server. Not your account or what you type. |
| `account.read` | Knows which Roblox account you're on, by its user ID. |
| `media.read` | Sees the title, artist and album of what's playing on your computer, in Spotify, a browser tab or any other player. |
| `server.read` | Sees the game server's address and location, your ping and your frame rate. |
| `panels` | Shows panels over the game, styled by the plugin, so they may not show its name. |
| `notify.send` | Shows desktop notifications. |
| `presence.set` | Sets your Discord status. Other people can see it. Works only while Nightcap's own Discord status is off. |
| `data` | Keeps its own small data file. |
| `storage` | Keeps its own files, up to 50 MiB. It can't see yours. |
| `net.fetch` | Reads from Roblox's public APIs and Discord's. Nothing else, and never signed in as you. |
| `flags.read` | Sees which FastFlags are set and where each came from. |
| `flags.write` | Changes FastFlags at the next launch. Your own flags always win. |
| `events.publish` | Announces events under its own name, for other plugins. |
| `events.subscribe` | Hears other plugins' events. |

> [!WARNING]
> Only install plugins from people you trust, and grant only what a plugin
> needs. A plugin that asks for more than its job needs deserves a second look.

## Turn a plugin off or remove it

- **Turn it off:** set `"enabled": false` for it in `plugins/state.json`, then
  restart Nightcap.
- **Hide its panels but keep it running:** set `"hud_hidden": true` for it.
- **Remove it:** delete its folder from `plugins/` and its entry from
  `state.json`. Its saved data is in `plugins/data/<id>.json`; delete that too
  if you want it gone.

## Write your own

You need a text editor and a little JavaScript. Make a folder in `plugins/`,
named after your plugin, with two files.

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

Grant it `panels` in `state.json`, start Nightcap, and a small panel shows in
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

1. Copy the `typescript-starter` folder into `plugins/`, and rename it to your
   plugin's id. Change `id` and `name` in its `plugin.json` to match.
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
