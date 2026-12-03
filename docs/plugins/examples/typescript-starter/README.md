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

1. Copy this folder into `~/.config/mocktail/plugins/` and rename it, for
   example to `my-plugin`. The folder's name must match `id` in
   `plugin.json`.
2. In `plugin.json`, change `id`, `name`, `author` and `description`.
3. Turn it on in `~/.config/mocktail/plugins/state.json`:

   ```json
   {
     "version": 1,
     "plugins": {
       "my-plugin": { "enabled": true, "granted": ["game.read", "panels"] }
     }
   }
   ```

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
`plugin.json` and to `granted` in `state.json`. Hover over a call in your
editor to see which permission it needs.

See [the reference](../../reference.md) for everything you can use, and
[panels.md](../../panels.md) for panels.
