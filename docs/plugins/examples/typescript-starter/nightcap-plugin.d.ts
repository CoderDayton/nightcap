// Types for Nightcap plugins. See docs/plugins/reference.md.
//
// Put this file next to your main.ts. Every call that needs a permission
// throws a PermissionError without it.

type Json = null | boolean | number | string | Json[] | { [key: string]: Json };
type Unsubscribe = () => void;

declare module "nightcap:plugin" {
  export class PermissionError extends Error {
    readonly capability: string;
    readonly method: string;
  }
  export class RequestError extends Error {}

  export const session: {
    readonly edition: "nightcap";
    readonly version: string;
    on(event: "stop", handler: () => void): Unsubscribe;
    /** Once Nightcap knows the Roblox build, and again to plugins that start later. */
    on(event: "roblox", handler: (roblox: RobloxBuild) => void): Unsubscribe;
    /** Once Roblox has drawn its first frame, and again to plugins that start later. */
    on(event: "ready", handler: () => void): Unsubscribe;
  };
  export interface RobloxBuild {
    /** Such as "2.748.1013". */
    version: string;
    versionCode: number;
  }

  export type GamePhase = "browsing" | "joining" | "playing";
  export interface GameState {
    phase: GamePhase;
    placeId?: number;
    universeId?: number;
    /** The server. */
    jobId?: string;
  }
  /** Needs "game.read". */
  export const game: {
    state(): Promise<GameState>;
    on(event: "phase", handler: (state: GameState) => void): Unsubscribe;
  };

  /** Needs "account.read". */
  export const account: {
    /** null when nobody is signed in. */
    get(): Promise<{ userId: number } | null>;
  };

  export interface Track {
    player: string;
    title: string;
    artist: string;
    album: string;
    playing: boolean;
    /** Where the song was when Nightcap last looked; add the time since yourself. */
    positionMs: number;
    lengthMs: number;
  }
  /** Needs "media.read". */
  export const media: {
    now(): Promise<Track | null>;
    /** Sent when the song or play state changes, not as it plays. */
    on(event: "track", handler: (track: Track | null) => void): Unsubscribe;
  };

  export interface ServerInfo {
    address: string | null;
    port: number;
    /** null for the first few seconds in a game. */
    ping: number | null;
    fps: number;
    /** Such as "Frankfurt, Hesse, DE"; null until known. */
    location: string | null;
  }
  /** Needs "server.read". */
  export const server: {
    /** About once a second in a game; null when you leave. */
    on(event: "info", handler: (info: ServerInfo | null) => void): Unsubscribe;
  };

  export type ConfigValue = string | number | boolean;
  /** Settings that apply while Roblox runs, by their config.yaml key. */
  export const config: {
    /** Needs "config.read". */
    get(key: string): Promise<ConfigValue>;
    /** Needs "config.read". */
    all(): Promise<Record<string, ConfigValue>>;
    /** Needs "config.write". Saved to config.yaml; null restores the default. */
    set(key: string, value: ConfigValue | null): Promise<void>;
  };

  /** Needs "notify.send". */
  export const notify: {
    /** A burst of 3, then one every 5 seconds. */
    send(message: { title: string; body?: string }): Promise<void>;
  };

  export interface Activity {
    details?: string;
    state?: string;
    /** A Discord asset key, or an https link to *.rbxcdn.com. */
    image?: string;
    /** Milliseconds, such as Date.now(). */
    startedAt?: number;
  }
  /** Needs "presence.set". Works only while Nightcap's own Discord status is off. */
  export const presence: {
    set(activity: Activity): Promise<void>;
    clear(): Promise<void>;
  };

  /** Needs "data". 1 MiB in all. */
  export const data: {
    get<T extends Json = Json>(key: string): Promise<T | null>;
    set(key: string, value: Json): Promise<void>;
    delete(key: string): Promise<void>;
    all(): Promise<Record<string, Json>>;
  };

  interface Readers {
    /** null when the file is missing. */
    read(path: string): Promise<string | null>;
    json<T = Json>(path: string): Promise<T | null>;
    bytes(path: string): Promise<Uint8Array | null>;
  }
  /** Files shipped in your plugin's folder, up to 4 MiB each. */
  export const files: Readers;
  export interface StorageEntry {
    name: string;
    directory: boolean;
    size: number;
  }
  /** Needs "storage". Up to 50 MiB and 10,000 files. */
  export const storage: Readers & {
    write(path: string, contents: string | Uint8Array): Promise<void>;
    delete(path: string): Promise<void>;
    list(path?: string): Promise<StorageEntry[]>;
  };

  export interface FetchInit {
    method?: string;
    headers?: Record<string, string>;
    body?: string | Uint8Array | null;
  }
  export interface FetchResponse {
    readonly status: number;
    readonly ok: boolean;
    readonly headers: Readonly<Record<string, string>>;
    text(): Promise<string>;
    json<T = Json>(): Promise<T>;
    bytes(): Promise<Uint8Array>;
  }
  /** Needs "net.fetch". Reaches Roblox's public APIs, *.rbxcdn.com and discord.com. */
  export const net: {
    fetch(url: string, init?: FetchInit): Promise<FetchResponse>;
  };

  export type FlagValue = string | boolean | number;
  export interface Flag {
    value: FlagValue;
    source: string;
  }
  /** list and get need "flags.read"; set needs "flags.write". */
  export const flags: {
    list(): Promise<Record<string, Flag>>;
    get(name: string): Promise<Flag | null>;
    /** Applies at the next launch. null removes this plugin's value. */
    set(name: string, value: FlagValue | null): Promise<void>;
  };

  export interface RobloxUserName {
    id: number;
    name: string;
    displayName: string;
    requestedUsername: string;
  }
  export type PresenceStatus =
      "offline" | "online" | "in-game" | "in-studio" | "invisible" | "unknown";
  export interface RobloxPresence {
    userId: number;
    status: PresenceStatus;
    placeId: number | null;
    universeId: number | null;
    lastLocation: string;
  }
  export interface PublicServer {
    /** Compare with game.state().jobId. */
    id: string;
    playing: number;
    maxPlayers: number;
    fps: number;
    /** The players' average, not yours. */
    averagePing: number;
  }
  export interface Thumbnail {
    id: number;
    state: string;
    url: string;
  }
  /**
   * Each needs "net.fetch". Leaving out a user ID
   * means the signed-in account, which needs "account.read". Lists take 1 to 100 IDs.
   */
  export const roblox: {
    users: {
      /** Roblox's own user object. */
      get(id?: number): Promise<Record<string, Json>>;
      find(names: string[]): Promise<RobloxUserName[]>;
    };
    friends: { count(id?: number): Promise<number> };
    presence: { get(userIds: number[]): Promise<RobloxPresence[]> };
    games: {
      get(universeIds: number[]): Promise<Record<string, Json>[]>;
      /** Up to 100 public servers a page; pass next as cursor for more. */
      servers(placeId: number, options?: { cursor?: string | null }):
          Promise<{ servers: PublicServer[]; next: string | null }>;
    };
    thumbnails: {
      headshots(userIds: number[], size?: string): Promise<Thumbnail[]>;
      placeIcons(placeIds: number[], size?: string): Promise<Thumbnail[]>;
    };
    groups: {
      ofUser(id?: number): Promise<Record<string, Json>[]>;
      get(groupId: number): Promise<Record<string, Json>>;
    };
  };

  /** publish needs "events.publish"; on needs "events.subscribe". */
  export const events: {
    /** Others hear it as "<your id>/<name>". */
    publish(name: string, payload?: Json): Promise<void>;
    /** event is "<plugin id>/<name>". */
    on(event: `${string}/${string}`, handler: (payload: Json) => void): Unsubscribe;
  };

  // Panels: see docs/plugins/panels.md.
  export type Color = `#${string}` | "transparent";
  export type Anchor =
      | "top-left" | "top" | "top-right"
      | "left" | "center" | "right"
      | "bottom-left" | "bottom" | "bottom-right";
  /** Pixels (-4096 to 4096), or a share of the screen such as "25%". */
  export type Offset = number | `${number}%`;
  export interface Style {
    color?: Color;
    labelColor?: Color;
    background?: Color;
    borderColor?: Color;
    track?: Color;
    font?: "default" | "mono";
    weight?: "regular" | "medium" | "bold";
    /** 6 to 64. */
    size?: number;
    align?: "start" | "center" | "end";
    padding?: number;
    radius?: number;
    border?: number;
    height?: number;
  }
  interface NodeBase {
    id?: string;
    style?: Style;
  }
  export type Gap = number | "s" | "m" | "l";
  export type PanelNode =
      | (NodeBase & { type: "text"; text: string })
      | (NodeBase & { type: "value"; label?: string; value: string })
      | (NodeBase & { type: "progress"; value: number; label?: string })
      | (NodeBase & { type: "divider" })
      | (NodeBase & { type: "image"; file: string })
      | (NodeBase & {
          type: "grid";
          width: number;
          height: number;
          cells: string;
          cell?: number;
          palette?: Record<string, Color>;
        })
      | (NodeBase & { type: "row" | "column"; children: PanelNode[]; gap?: Gap });
  interface PanelLook {
    anchor?: Anchor;
    x?: Offset;
    y?: Offset;
    /** 0 to 1. */
    opacity?: number;
    titleBar?: boolean;
    style?: Style;
  }
  export interface PanelSpec extends PanelLook {
    id?: string;
    body: PanelNode;
  }
  type NodeChange = { [key: string]: string | number | boolean | null | Style };
  export interface PanelPatch extends PanelLook {
    body?: PanelNode;
    /** Change nodes by id; null erases a key. */
    nodes?: Record<string, NodeChange>;
  }
  export interface Panel {
    readonly id: string;
    /** A node replaces the body; anything else is a patch. */
    update(change: PanelNode | PanelPatch): Promise<void>;
    close(): Promise<void>;
  }
  /** Needs "panels". Up to 2 at once. */
  export const panel: {
    hud(spec: PanelSpec): Promise<Panel>;
  };

  export type PrefValue = string | number | boolean;
  /** Your plugin.json "preferences". */
  export const prefs: {
    /** Synchronous. Throws for a key plugin.json doesn't declare. */
    get<T extends PrefValue = PrefValue>(key: string): T;
    all(): Record<string, PrefValue>;
    on(event: "change", handler: (change: { key: string; value: PrefValue }) => void):
        Unsubscribe;
  };
}

// Globals the plugin helper provides. There is no DOM.
declare var console: {
  log(...values: unknown[]): void;
  info(...values: unknown[]): void;
  warn(...values: unknown[]): void;
  error(...values: unknown[]): void;
  debug(...values: unknown[]): void;
};
declare function setTimeout<A extends unknown[]>(
    handler: (...args: A) => void, ms?: number, ...args: A): number;
declare function setInterval<A extends unknown[]>(
    handler: (...args: A) => void, ms?: number, ...args: A): number;
declare function clearTimeout(id?: number): void;
declare function clearInterval(id?: number): void;
declare class TextEncoder {
  readonly encoding: "utf-8";
  encode(text?: string): Uint8Array;
}
declare class TextDecoder {
  constructor(label?: "utf-8" | "utf8");
  readonly encoding: "utf-8";
  decode(bytes?: Uint8Array): string;
}
