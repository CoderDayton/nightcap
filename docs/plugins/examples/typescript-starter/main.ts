import { game, panel, prefs, type GameState, type PanelNode } from "nightcap:plugin";

function body(state: GameState): PanelNode {
  return {
    type: "column",
    gap: "s",
    children: [
      { type: "text", text: prefs.get<string>("greeting"), style: { weight: "bold" } },
      { type: "value", id: "phase", label: "Game", value: state.phase },
    ],
  };
}

const hud = await panel.hud({ anchor: "top-left", x: "2%", y: "2%", body: body(await game.state()) });

game.on("phase", (state) => {
  hud.update({ nodes: { phase: { value: state.phase } } }).catch((error) => console.error(error));
});

prefs.on("change", async () => {
  await hud.update(body(await game.state()));
});
