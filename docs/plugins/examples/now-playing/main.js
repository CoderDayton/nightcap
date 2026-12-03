import { media, panel, prefs, presence } from "nightcap:plugin";

const GREEN = "#1db954";
const BARS = 5;
const ROWS = 4;
const TICK_MS = 500;

let hud = null;
let track = null;
let receivedAt = 0;
let phase = 0;
let inDiscord = false;

// Where the card sits: a corner, then a share of the screen from it.
function placement() {
  return {
    anchor: prefs.get("corner"),
    x: `${prefs.get("move-right")}%`,
    y: `${prefs.get("move-down")}%`,
  };
}

function position() {
  if (!track) return 0;
  const moved = track.playing ? Date.now() - receivedAt : 0;
  return Math.min(track.positionMs + moved, track.lengthMs || Infinity);
}

function clock(ms) {
  const seconds = Math.floor(ms / 1000);
  return `${Math.floor(seconds / 60)}:${String(seconds % 60).padStart(2, "0")}`;
}

// Bars on even columns, a gap between each. Flat and grey while paused.
function equalizer() {
  const heights = [];
  for (let bar = 0; bar < BARS; ++bar) {
    const wave = 0.5 + 0.5 * Math.sin(phase * 0.9 + bar * 1.7);
    heights.push(track?.playing ? 1 + Math.round((ROWS - 1) * wave) : 1);
  }
  let cells = "";
  for (let row = 0; row < ROWS; ++row) {
    for (let column = 0; column < BARS * 2 - 1; ++column) {
      const lit = column % 2 === 0 && ROWS - row <= heights[column / 2];
      cells += lit ? (track?.playing ? "a" : "b") : ".";
    }
  }
  return cells;
}

function live() {
  const length = track?.lengthMs ?? 0;
  return {
    eq: { cells: equalizer() },
    bar: { value: length > 0 ? position() / length : 0 },
    time: { text: length > 0 ? `${clock(position())} / ${clock(length)}` : clock(position()) },
  };
}

function body() {
  if (!track) {
    return { type: "text", text: "Nothing playing", style: { color: "#ffffff99", size: 16 } };
  }
  const now = live();
  return {
    type: "row", gap: 16, children: [
      { type: "grid", id: "eq", width: BARS * 2 - 1, height: ROWS, cell: 8,
        cells: now.eq.cells, palette: { a: GREEN, b: "#ffffff40" } },
      { type: "column", gap: 5, children: [
        { type: "text", text: track.title, style: { size: 20, weight: "bold" } },
        { type: "text", text: track.artist || track.player,
          style: { size: 16, color: "#ffffffb3" } },
        { type: "progress", id: "bar", value: now.bar.value,
          style: { color: GREEN, track: "#ffffff26", height: 5 } },
        { type: "text", id: "time", text: now.time.text,
          style: { size: 14, font: "mono", color: "#ffffff80" } },
      ] },
    ],
  };
}

async function draw() {
  if (!track && prefs.get("hide-when-idle")) {
    await hud?.close();
    hud = null;
    return;
  }
  if (hud) {
    await hud.update(body());
    return;
  }
  hud = await panel.hud({
    ...placement(),
    titleBar: false,
    style: { background: "#101014d9", radius: 14, padding: 16, border: 2,
             borderColor: "#1db95466" },
    body: body(),
  });
}

async function syncDiscord() {
  const wanted = prefs.get("discord") && track?.playing;
  if (wanted) {
    await presence.set({
      details: track.title.slice(0, 128),
      ...(track.artist ? { state: `by ${track.artist}`.slice(0, 128) } : {}),
      startedAt: Date.now() - position(),
    });
    inDiscord = true;
  } else if (inDiscord) {
    await presence.clear();
    inDiscord = false;
  }
}

// One redraw at a time, so two at once can't both open a panel.
let drawing = Promise.resolve();

function show(next) {
  track = next;
  receivedAt = Date.now();
  drawing = drawing.then(async () => {
    try {
      await draw();
      await syncDiscord();
    } catch (error) {
      console.error(error);
    }
  });
  return drawing;
}

media.on("track", show);
prefs.on("change", async ({ key }) => {
  if (["corner", "move-right", "move-down"].includes(key)) await hud?.update(placement());
  else await show(track);
});

setInterval(() => {
  if (!hud || !track?.playing) return;
  phase += 1;
  hud.update({ nodes: live() }).catch((error) => console.error(error));
}, TICK_MS);

await show(await media.now());
