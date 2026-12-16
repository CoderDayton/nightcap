# TypeScript starter

A small plugin written in TypeScript, to copy and make your own. It shows a
panel near the top-left corner with a greeting and whether you're browsing,
joining or playing a game.

| File | What it is |
| --- | --- |
| `plugin.json` | The plugin's name, permissions and settings. |
| `main.ts` | The code you edit. |
| `main.js` | What Nightcap runs: `main.ts` compiled. It's included, so the starter works before you build anything. |
| `tsconfig.json` | Settings for the TypeScript compiler. |
| `nightcap-plugin.d.ts` | Types for everything a plugin can use. Don't edit it. |

## Make it yours

1. If you made this plugin with **New plugin** in Settings, its `id` and
   `name` are already set. Otherwise, copy this folder into
   `~/.config/mocktail/plugins/` and rename it, for example to `my-plugin`;
   the folder's name must match `id` in `plugin.json`.
2. In `plugin.json`, change `author` and `description`, and `id` and `name`
   if you copied it by hand.
3. In Settings, open it under **Plugins** and switch on **Use this plugin**.
   If you copied it by hand, then pick **Review…** and **Allow**.
4. Start Nightcap. The panel shows in the top-left corner.

## Change the code

1. Edit `main.ts`.
2. In this folder, compile it. You need [Node.js](https://nodejs.org):

   ```sh
   npx -p typescript tsc
   ```

   This checks your code, then writes `main.js`. If it reports an error,
   `main.js` may still be written, so fix the error before you restart.
3. Restart Nightcap.

When you use a new part of the SDK, add its permission to `capabilities` in
`plugin.json`, then allow it on the plugin's page in Settings. Hover over a
call in your editor to see which permission it needs.

See [the reference](../../reference.md) for everything you can use, and
[panels.md](../../panels.md) for panels.
