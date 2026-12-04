# Panels

A panel is a small card a plugin draws over the game: a clock, a score, the
song that's playing. Panels need the `panels` permission.

You describe what the panel shows, and Nightcap draws it. You don't draw
pixels yourself.

- [A first panel](#a-first-panel)
- [Where it goes](#where-it-goes)
- [How it looks](#how-it-looks)
- [What goes inside](#what-goes-inside)
- [Changing a panel](#changing-a-panel)
- [Limits and cost](#limits-and-cost)

## A first panel

```js
import { panel } from "nightcap:plugin";

const clock = await panel.hud({
  anchor: "top-right",
  body: { type: "value", id: "time", label: "Time", value: "--:--" },
});

const two = (n) => String(n).padStart(2, "0");

setInterval(() => {
  const now = new Date();
  clock.update({ nodes: { time: { value: `${two(now.getHours())}:${two(now.getMinutes())}` } } });
}, 1000);
```

This shows a small card in the top-right corner, titled with your plugin's
name, with the time. It checks every second.

A panel shows information only: clicks and keys go to the game, never to the
panel. A plugin can show up to 2 panels at once.

## Where it goes

A panel's position has two parts:

1. **`anchor`**: which part of the screen it sticks to.
2. **`x` and `y`**: how far to move it from there.

```text
 top-left ──────── top ──────── top-right
    │                                │
  left            center           right
    │                                │
 bottom-left ──── bottom ──── bottom-right
```

`x` moves right (negative moves left), and `y` moves down (negative moves up).
Give them in pixels, or as a share of the screen with `%`:

```js
// 40 pixels right of the top-left corner, and 20 down:
{ anchor: "top-left", x: 40, y: 20 }

// A quarter of the way across the screen, and a tenth of the way down:
{ anchor: "top-left", x: "25%", y: "10%" }

// Centred top to bottom, 5% in from the right edge:
{ anchor: "right", x: "-5%" }
```

| Use | When |
| --- | --- |
| Pixels | Small nudges, which look the same on every screen. |
| Percent | Larger moves that should land in the same spot on any screen size. |

- Pixels go from -4096 to 4096. Percent goes from `-100%` to `100%`.
- The anchor always leaves a small margin from the edge of the screen.
- The panel is always kept fully on screen, however far you move it.
- The default is `top-right` with no offset.

> [!TIP]
> Let people choose. The [Now Playing](examples/now-playing/) example has a
> corner setting plus "Move right" and "Move down" settings in percent.

## How it looks

Everything about the look can be set. Anything you leave out uses Nightcap's
own style.

```js
await panel.hud({
  anchor: "bottom-left",
  titleBar: false,
  opacity: 0.9,
  style: { background: "#101014d9", radius: 14, padding: 16,
           border: 2, borderColor: "#1db954" },
  body: { type: "text", text: "Hello", style: { size: 20, weight: "bold" } },
});
```

**Panel options**

| Key | What it does | Default |
| --- | --- | --- |
| `titleBar` | Shows your plugin's name at the top. | `true` |
| `opacity` | How see-through the whole panel is, from 0 to 1. | `1` |
| `style` | The panel's look, from the table below. | Nightcap's |
| `id` | A name for the panel: up to 32 lowercase letters, digits and `-`. | `hud-1`, `hud-2` |

**Style keys.** These work on the panel and on any node. A node's style only
changes that node.

| Key | What it sets | Values |
| --- | --- | --- |
| `color` | Text, bar or line colour | a colour |
| `labelColor` | Labels and the title | a colour |
| `background` | The background | a colour |
| `border`, `borderColor` | The border's width and colour | 0 to 8, a colour |
| `radius` | How round the corners are | 0 to 64 |
| `padding` | Space inside the edges | 0 to 64 |
| `size` | Text size | 6 to 64 |
| `weight` | Text weight | `"regular"`, `"medium"`, `"bold"` |
| `font` | Font | `"default"` or `"mono"` |
| `align` | Text alignment | `"start"`, `"center"`, `"end"` |
| `track` | The empty part of a progress bar | a colour |
| `height` | A progress bar's height | 1 to 64 |

Colours are written `#rrggbb`, `#rrggbbaa` (the last two digits set how
see-through it is), `#rgb`, or `"transparent"`.

The default font is Roblox's, or the font you picked in Nightcap's Settings.
`"mono"` is a fixed-width font, useful for numbers that should line up.

## What goes inside

The `body` is one node. Use `row` and `column` to put several together.

| Node | Shows | Keys |
| --- | --- | --- |
| `text` | A line of text | `text` |
| `value` | A label on the left, a value on the right | `label`, `value` |
| `progress` | A bar from 0 to 1 | `value`, `label` |
| `divider` | A thin line | |
| `image` | A PNG from your plugin's folder, up to 256x256 | `file` |
| `grid` | Coloured squares, for small pictures and charts | `width`, `height`, `cells`, `cell`, `palette` |
| `row` | Nodes side by side | `children`, `gap` |
| `column` | Nodes stacked | `children`, `gap` |

Every node can also have an `id`, to change it later, and a `style`.

`gap` is the space between children: a number of pixels, or `"s"`, `"m"` or
`"l"`.

**Grids** draw a picture from text, one character per square, row by row.
`.` is empty, and each other character takes its colour from `palette`:

```js
{
  type: "grid", width: 5, height: 3, cell: 6,
  cells: ".a.a." +
         "aaaaa" +
         ".aaa.",
  palette: { a: "#ff5a5f" },
}
```

`width` and `height` go up to 32 squares, and `cell` sets each square's size
in pixels, from 1 to 32 (8 by default). Without a `palette`, `a` to `e` are
green, yellow, red, blue and white.

A full example:

```js
body: {
  type: "column", gap: "m", children: [
    { type: "text", text: "Server", style: { weight: "bold" } },
    { type: "value", id: "region", label: "Region", value: "Frankfurt" },
    { type: "value", id: "ping", label: "Ping", value: "42 ms" },
    { type: "divider" },
    { type: "progress", id: "full", label: "Players", value: 0.6 },
  ],
}
```

## Changing a panel

`update` changes a panel that's already showing.

**Change one node** by its `id`. Only the keys you give change:

```js
await hud.update({ nodes: { ping: { value: "38 ms" }, full: { value: 0.7 } } });
```

**Replace everything inside** by giving a node:

```js
await hud.update({ type: "text", text: "Disconnected" });
```

**Move it or change its look** with the panel keys: `anchor`, `x`, `y`,
`opacity`, `titleBar` and `style`:

```js
await hud.update({ anchor: "bottom-right", x: "-2%" });
```

Inside `nodes`, setting a key to `null` removes it, so it goes back to its
default.

**Close it** with `hud.close()`. Panels also close when the plugin stops.

## Limits and cost

| Limit | Value |
| --- | --- |
| Panels per plugin | 2 |
| Panel size | 360 x 200 pixels; anything bigger is cut off |
| Nodes per panel | 256, nested up to 8 deep |
| Text per panel | 8 KiB |

Nightcap redraws a panel at most 10 times a second, so updating faster than
that just merges the changes. Drawing happens on its own thread, not during
the game's frames; the game only shows the finished picture.

If a panel takes more than 2 ms to draw, Nightcap redraws it less often and
says so in the log, so a heavy panel stays cheap on slow computers. Keep
panels small and update only what changed, and this never comes up.

People can hide every panel of a plugin with **Hide its HUD panels** on its
page in Settings. The plugin keeps running.
