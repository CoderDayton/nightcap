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

function on(event, handler) {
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
import { call, info, subscriber, PermissionError, RequestError }
  from "nightcap:internal";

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
)js";

}
