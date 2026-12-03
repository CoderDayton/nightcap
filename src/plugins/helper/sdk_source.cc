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
    const set = handlers.get(data.event);
    if (!set) return;
    for (const handler of [...set]) {
      try {
        const result = handler(data.payload, info);
        if (result && typeof result.catch === "function") {
          result.catch((error) => console.error(error));
        }
      } catch (error) {
        if (fatal(error)) throw error;
        console.error(error);
      }
    }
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
  on: subscriber("session", ["stop"]),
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
