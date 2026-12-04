#include "plugins/helper/sdk_source.h"

namespace nightcap::plugins::helper {

const char kInternalModule[] = R"js(
import * as native from "nightcap:native";

export class PermissionError extends Error {
  constructor(capability, method) {
    super(`${method} needs the "${capability}" capability. Add it to ` +
          `"capabilities" in plugin.json, and approve it in Settings.`);
    this.name = "PermissionError";
    this.capability = capability;
    this.method = method;
  }
}

export class RequestError extends Error {
  constructor(message) {
    super(message);
    this.name = "RequestError";
  }
}

const pending = new Map();
const handlers = new Map();
const timers = new Map();
let nextTimer = 1;
let lastSeq = 0;
let warnedInterval = false;

export function call(method, params = {}) {
  if (params === null || typeof params !== "object" || Array.isArray(params)) {
    return Promise.reject(new TypeError("params must be an object"));
  }
  const id = native.send(method, JSON.stringify(params));
  return new Promise((resolve, reject) =>
    pending.set(id, { resolve, reject, method }));
}

// `area.on(name, handler)` for the events listed in `names`.
export function subscriber(area, names) {
  return (name, handler) => {
    if (!names.includes(name)) {
      throw new TypeError(`${area}.on: no event named "${name}". ` +
                          `The events are: ${names.join(", ")}`);
    }
    return on(`${area}.${name}`, handler);
  };
}

// Sent once per run; a handler added later, such as after an await, still gets them.
const facts = new Map([["session.ready", null], ["session.roblox", null]]);

function deliver(handler, payload, info) {
  try {
    const result = handler(payload, info);
    if (result && typeof result.catch === "function") {
      result.catch((error) => console.error(error));
    }
  } catch (error) {
    if (fatal(error)) throw error;
    console.error(error);
  }
}

export function on(event, handler) {
  if (typeof handler !== "function") {
    throw new TypeError("the handler must be a function");
  }
  let set = handlers.get(event);
  if (!set) {
    set = new Set();
    handlers.set(event, set);
  }
  set.add(handler);
  const fact = facts.get(event);
  if (fact) {
    Promise.resolve().then(() => {
      if (set.has(handler)) deliver(handler, fact.payload, fact.info);
    });
  }
  return () => set.delete(handler);
}

function show(value) {
  if (typeof value === "string") return value;
  if (value instanceof Error) {
    return value.stack ? `${value.name}: ${value.message}\n${value.stack}`
                       : `${value.name}: ${value.message}`;
  }
  try {
    return JSON.stringify(value) ?? String(value);
  } catch {
    return String(value);
  }
}

export const info = Object.freeze(native.info());

const print = (level) => (...args) => native.console(level, args.map(show).join(" "));
globalThis.console = Object.freeze({
  log: print(0), info: print(0), warn: print(1), error: print(2),
  // Only dev mode shows debug output.
  debug: info.dev ? print(0) : () => {},
});

globalThis.TextEncoder = class TextEncoder {
  get encoding() { return "utf-8"; }
  encode(text = "") { return native.utf8Encode(String(text)); }
};
globalThis.TextDecoder = class TextDecoder {
  constructor(label = "utf-8") {
    if (!/^utf-?8$/i.test(String(label))) {
      throw new RangeError('TextDecoder: only "utf-8" is supported');
    }
  }
  get encoding() { return "utf-8"; }
  decode(bytes) {
    if (bytes === undefined) return "";
    if (ArrayBuffer.isView(bytes) && !(bytes instanceof Uint8Array)) {
      bytes = new Uint8Array(bytes.buffer, bytes.byteOffset, bytes.byteLength);
    }
    return native.utf8Decode(bytes);
  }
};

export const fromBase64 = (text) => Uint8Array.fromBase64(text);
export const decodeText = (bytes) => native.utf8Decode(bytes);

// A body for the host: text as is, bytes as base64.
export function bodyOf(data, where) {
  if (typeof data === "string") return { text: data };
  if (data instanceof ArrayBuffer) data = new Uint8Array(data);
  else if (ArrayBuffer.isView(data) && !(data instanceof Uint8Array)) {
    data = new Uint8Array(data.buffer, data.byteOffset, data.byteLength);
  }
  if (data instanceof Uint8Array) return { base64: data.toBase64() };
  throw new TypeError(`${where}: give text (a string) or bytes (a Uint8Array). ` +
                      "For an object, use JSON.stringify");
}

function addTimer(handler, ms, repeat, args) {
  if (typeof handler !== "function") {
    throw new TypeError("timer handler must be a function");
  }
  const id = nextTimer++;
  timers.set(id, { handler, args, repeat });
  const wanted = Number(ms) || 0;
  if (repeat && wanted < 50 && !warnedInterval) {
    warnedInterval = true;
    console.warn(`setInterval: ${wanted} ms is below the 50 ms minimum, ` +
                 "so it runs every 50 ms");
  }
  native.setTimer(id, Math.max(repeat ? 50 : 0, wanted), repeat);
  return id;
}
globalThis.setTimeout = (handler, ms, ...args) => addTimer(handler, ms, false, args);
globalThis.setInterval = (handler, ms, ...args) => addTimer(handler, ms, true, args);
globalThis.clearTimeout = globalThis.clearInterval = (id) => {
  if (timers.delete(id)) native.clearTimer(id);
};

// Out of memory must reach the host, which stops the plugin.
const fatal = (error) =>
  error instanceof InternalError && error.message === "out of memory";

native.setDispatcher((kind, data) => {
  if (kind === "response") {
    const waiting = pending.get(data.id);
    if (!waiting) return;
    pending.delete(data.id);
    if (data.status === "ok") waiting.resolve(data.result);
    else if (data.status === "denied") {
      waiting.reject(new PermissionError(data.capability, waiting.method));
    }
    else waiting.reject(new RequestError(data.message || "the request failed"));
  } else if (kind === "event") {
    // Sequence numbers count every event meant for this plugin, so a gap is
    // the number it lost.
    const info = Object.freeze({
      seq: data.seq, missed: Math.max(0, data.seq - lastSeq - 1),
    });
    lastSeq = Math.max(lastSeq, data.seq);
    if (facts.has(data.event)) facts.set(data.event, { payload: data.payload, info });
    const set = handlers.get(data.event);
    if (!set) return;
    for (const handler of [...set]) deliver(handler, data.payload, info);
  } else if (kind === "timer") {
    const timer = timers.get(data);
    if (!timer) return;
    if (!timer.repeat) timers.delete(data);
    try {
      timer.handler(...timer.args);
    } catch (error) {
      if (fatal(error)) throw error;
      console.error(error);
    }
  }
});
)js";

const char kPluginModule[] = R"js(
import { call, info, on, subscriber, bodyOf, fromBase64, decodeText,
         PermissionError, RequestError } from "nightcap:internal";

export { PermissionError, RequestError };

export const session = Object.freeze({
  edition: info.edition,
  version: info.version,
  on: subscriber("session", ["stop", "roblox", "ready"]),
});

export const game = Object.freeze({
  state: () => call("game.state"),
  on: subscriber("game", ["phase"]),
});

export const account = Object.freeze({
  get: () => call("account.get"),
});

export const presence = Object.freeze({
  set: (activity = {}) => call("presence.set", activity),
  clear: () => call("presence.clear"),
});

export const config = Object.freeze({
  get: (key) => call("config.get", { key }),
  all: () => call("config.all"),
  set: (key, value) => call("config.set", { key, value: value ?? null }),
});

const mediaEvents = subscriber("media", ["track"]);

export const media = Object.freeze({
  now: () => call("media.now"),
  // Nightcap watches players only once someone asks.
  on(name, handler) {
    const off = mediaEvents(name, handler);
    call("media.now").catch(() => {});
    return off;
  },
});

export const server = Object.freeze({
  on: subscriber("server", ["info"]),
});

export const notify = Object.freeze({
  send: (message = {}) => call("notify.send", message),
});

export const data = Object.freeze({
  get: (key) => call("data.get", { key }),
  set: (key, value) => {
    if (value === undefined) {
      throw new TypeError("data.set: the value is undefined; use data.delete");
    }
    return call("data.set", { key, value });
  },
  delete: (key) => call("data.delete", { key }),
  all: () => call("data.all"),
});

// read, json and bytes over one method that answers base64.
function readers(method, missing) {
  const raw = async (path) => {
    const answer = await call(method, { path });
    return answer.missing ? missing : fromBase64(answer.base64);
  };
  return {
    read: async (path) => {
      const bytes = await raw(path);
      return bytes === missing ? missing : decodeText(bytes);
    },
    json: async (path) => {
      const bytes = await raw(path);
      return bytes === missing ? missing : JSON.parse(decodeText(bytes));
    },
    bytes: raw,
  };
}

export const files = Object.freeze(readers("files.read", null));

export const storage = Object.freeze({
  ...readers("storage.read", null),
  write: (path, contents) =>
    call("storage.write", { path, ...bodyOf(contents, "storage.write") }),
  delete: (path) => call("storage.delete", { path }),
  list: (path = "") => call("storage.list", { path }),
});

export const net = Object.freeze({
  async fetch(link, init = {}) {
    if (typeof link !== "string") {
      throw new TypeError("net.fetch: the url must be a string");
    }
    const params = { url: link };
    if (init.method !== undefined) params.method = init.method;
    if (init.headers !== undefined) params.headers = init.headers;
    if (init.body !== undefined && init.body !== null) {
      params.body = bodyOf(init.body, "net.fetch");
    }
    const answer = await call("net.fetch", params);
    const body = fromBase64(answer.base64);
    return Object.freeze({
      status: answer.status,
      ok: answer.status >= 200 && answer.status < 300,
      headers: Object.freeze(answer.headers),
      text: async () => decodeText(body),
      json: async () => JSON.parse(decodeText(body)),
      bytes: async () => body.slice(),
    });
  },
});

export const flags = Object.freeze({
  list: () => call("flags.list"),
  get: (name) => call("flags.get", { name }),
  // Applies at the next launch; null removes the plugin's value.
  set: (name, value) => call("flags.set", { name, value: value ?? null }),
});

// Roblox's public APIs, the ones that answer without signing in. Each needs
// net.fetch; leaving out the user ID means the signed-in account, which needs
// account.read.
function robloxId(id, where) {
  if (!Number.isSafeInteger(id) || id <= 0) {
    throw new TypeError(`roblox.${where}: ${JSON.stringify(id)} is not a Roblox ID`);
  }
  return id;
}

function robloxIds(ids, where) {
  if (!Array.isArray(ids) || ids.length < 1 || ids.length > 100) {
    throw new TypeError(`roblox.${where}: give 1 to 100 IDs`);
  }
  for (const id of ids) robloxId(id, where);
  return ids;
}

async function robloxUser(id, where) {
  if (id !== undefined) return robloxId(id, where);
  const me = await account.get();
  if (!me) throw new RequestError(`roblox.${where}: no Roblox account is signed in`);
  return me.userId;
}

async function robloxJson(where, link, body) {
  const init = body === undefined ? {} : {
    method: "POST",
    headers: { "Content-Type": "application/json" },
    body: JSON.stringify(body),
  };
  const response = await net.fetch(link, init);
  if (!response.ok) {
    throw new RequestError(`roblox.${where}: Roblox answered ${response.status}`);
  }
  return response.json();
}

const presenceStatus = ["offline", "online", "in-game", "in-studio", "invisible"];
const thumbnail = ({ targetId, state, imageUrl }) =>
  ({ id: targetId, state, url: imageUrl });

export const roblox = Object.freeze({
  users: Object.freeze({
    async get(id) {
      const user = await robloxUser(id, "users.get");
      return robloxJson("users.get", `https://users.roblox.com/v1/users/${user}`);
    },
    async find(names) {
      if (!Array.isArray(names) || names.length < 1 || names.length > 100 ||
          !names.every((name) => typeof name === "string")) {
        throw new TypeError("roblox.users.find: give 1 to 100 usernames");
      }
      const answer = await robloxJson("users.find",
          "https://users.roblox.com/v1/usernames/users",
          { usernames: names, excludeBannedUsers: false });
      return answer.data.map(({ id, name, displayName, requestedUsername }) =>
          ({ id, name, displayName, requestedUsername }));
    },
  }),
  friends: Object.freeze({
    async count(id) {
      const user = await robloxUser(id, "friends.count");
      const answer = await robloxJson("friends.count",
          `https://friends.roblox.com/v1/users/${user}/friends/count`);
      return answer.count;
    },
  }),
  presence: Object.freeze({
    // Without signing in, Roblox may leave out where someone is.
    async get(ids) {
      const answer = await robloxJson("presence.get",
          "https://presence.roblox.com/v1/presence/users",
          { userIds: robloxIds(ids, "presence.get") });
      return answer.userPresences.map((p) => ({
        userId: p.userId,
        status: presenceStatus[p.userPresenceType] ?? "unknown",
        placeId: p.placeId ?? null,
        universeId: p.universeId ?? null,
        lastLocation: p.lastLocation,
      }));
    },
  }),
  games: Object.freeze({
    async get(universeIds) {
      const list = robloxIds(universeIds, "games.get").join(",");
      const answer = await robloxJson("games.get",
          `https://games.roblox.com/v1/games?universeIds=${list}`);
      return answer.data;
    },
    // Public servers, 100 a page. averagePing is the players' average, not yours.
    async servers(placeId, { cursor } = {}) {
      const place = robloxId(placeId, "games.servers");
      const page = cursor ? `&cursor=${encodeURIComponent(cursor)}` : "";
      const answer = await robloxJson("games.servers",
          `https://games.roblox.com/v1/games/${place}/servers/Public?limit=100${page}`);
      return {
        servers: answer.data.map((s) => ({
          id: s.id, playing: s.playing, maxPlayers: s.maxPlayers,
          fps: Math.round(s.fps), averagePing: s.ping,
        })),
        next: answer.nextPageCursor ?? null,
      };
    },
  }),
  thumbnails: Object.freeze({
    async headshots(userIds, size = "150x150") {
      const list = robloxIds(userIds, "thumbnails.headshots").join(",");
      const answer = await robloxJson("thumbnails.headshots",
          "https://thumbnails.roblox.com/v1/users/avatar-headshot?userIds=" +
          `${list}&size=${encodeURIComponent(size)}&format=Png`);
      return answer.data.map(thumbnail);
    },
    async placeIcons(placeIds, size = "150x150") {
      const list = robloxIds(placeIds, "thumbnails.placeIcons").join(",");
      const answer = await robloxJson("thumbnails.placeIcons",
          "https://thumbnails.roblox.com/v1/places/gameicons?placeIds=" +
          `${list}&size=${encodeURIComponent(size)}&format=Png`);
      return answer.data.map(thumbnail);
    },
  }),
  groups: Object.freeze({
    async ofUser(id) {
      const user = await robloxUser(id, "groups.ofUser");
      const answer = await robloxJson("groups.ofUser",
          `https://groups.roblox.com/v2/users/${user}/groups/roles`);
      return answer.data;
    },
    async get(groupId) {
      const group = robloxId(groupId, "groups.get");
      return robloxJson("groups.get", `https://groups.roblox.com/v1/groups/${group}`);
    },
  }),
});

const eventName = /^[a-z0-9][a-z0-9._-]{0,63}$/;
const pluginEvent = /^[a-z0-9]+(-[a-z0-9]+)*\/[a-z0-9][a-z0-9._-]{0,63}$/;
const subscribed = new Set();

export const events = Object.freeze({
  publish(name, payload) {
    if (typeof name !== "string" || !eventName.test(name)) {
      throw new TypeError(`events.publish: "${name}" is not an event name; ` +
                          'use lowercase letters, digits, ".", "_" or "-"');
    }
    return call("events.publish", { name, payload });
  },
  on(event, handler) {
    if (typeof event !== "string" || !pluginEvent.test(event)) {
      throw new TypeError(`events.on: "${event}" is not an event; name one ` +
                          'as "<plugin id>/<name>", such as "snake/score"');
    }
    const off = on(event, handler);
    if (!subscribed.has(event)) {
      subscribed.add(event);
      call("events.subscribe", { event }).catch((error) => {
        subscribed.delete(event);
        console.error(error);
      });
    }
    return off;
  },
});

function panelSpec(spec, method) {
  if (spec === null || typeof spec !== "object" || Array.isArray(spec)) {
    throw new TypeError(`${method}: give an object`);
  }
  return spec;
}

export const panel = Object.freeze({
  async hud(spec) {
    const { id } = await call("panel.hud", panelSpec(spec, "panel.hud"));
    return Object.freeze({
      id,
      // A node (it has a type) replaces the body; anything else is a patch.
      update(change) {
        panelSpec(change, "panel.update");
        const params = "type" in change ? { body: change } : { ...change };
        return call("panel.update", { ...params, id });
      },
      close: () => call("panel.close", { id }),
    });
  },
});

const answers = { ...info.prefs };
on("prefs.change", ({ key, value }) => { answers[key] = value; });

export const prefs = Object.freeze({
  get(key) {
    if (!Object.hasOwn(answers, key)) {
      const keys = Object.keys(answers);
      throw new TypeError(`prefs.get: no preference named "${key}". ` +
                          (keys.length ? `The preferences are: ${keys.join(", ")}`
                                       : 'plugin.json declares no "preferences"'));
    }
    return answers[key];
  },
  all: () => ({ ...answers }),
  on: subscriber("prefs", ["change"]),
});
)js";

}
