#!/usr/bin/env python3
"""Melon - a simple CLI-only Roblox launcher for Linux.

Melon is a small front-end around the Nightcap/Mocktail core binary
(`mocktail`). There is no settings UI: everything is edited in one
JSON file, by hand:

    ${XDG_CONFIG_HOME:-~/.config}/melon/config.json

Run `melon` to open Roblox. `melon init` creates the config file
with defaults; delete the file and run `melon init` again to reset.
Invalid JSON stops the launch instead of being silently ignored.
"""

import json
import os
import re
import shutil
import subprocess
import sys
import time
from datetime import datetime, timezone
from pathlib import Path

VERSION = "0.1.0"

USAGE = """Melon - simple CLI Roblox launcher (Nightcap/Mocktail core, config-file only)

Usage:
  melon                         Open Roblox (same as `melon play`)
  melon play [URI]              Open Roblox, optionally joining URI
                                (roblox:, roblox-player:, place id, or URL)
  melon play URI --profile low  Use a launch preset from the config file
  melon play --dry-run          Print the backend command, launch nothing
  melon init [--force]          Create the config file with defaults
  melon config [--edit]         Print the config path (or open $EDITOR on it)
  melon sync                    Apply config.json to the backend config + FFlags
  melon doctor                  Check config and backend
  melon history [--limit N]     Show recent launches recorded by Melon
  melon rejoin                  Play the last URI from history
  melon search <text>           Search history, profiles and FFlag presets
  melon fflags [list|search TEXT|import FILE]
  melon assets [--create]       Print the asset-overlay (mods) directory
  melon install-handler         Handle roblox-player: browser links via Melon
  melon uninstall-handler
  melon --version

Config file (edit this, nothing else):
  ${XDG_CONFIG_HOME:-~/.config}/melon/config.json

Flags after `--` are passed through to the backend unchanged.
"""

DEFAULTS = {
    # Backend (Nightcap/Mocktail core). Absolute path or a name on PATH.
    "backend": "mocktail",
    "backend_args": [],
    # Directory holding the backend config.yaml/fflags.json.
    # Empty = ${XDG_CONFIG_HOME:-~/.config}/mocktail
    "backend_config_dir": "",
    # Extra environment variables for the backend process.
    "env": {},

    # Launch behaviour.
    "open_game_directly": True,      # --play: skip the backend launcher window
    "headless": False,               # --headless
    "vr": "off",                     # off | on | auto (auto = backend decides)
    "graphics_backend": "direct-vulkan",  # direct-vulkan|opengl|system|angle-vulkan
    "use_opengl": False,             # Sober-style alias: true forces OpenGL
    "frame_rate_limit": "unlimited",  # display | unlimited | -1 | integer (null = don't sync)
    "vsync": "auto",                 # auto | on | off (null = don't sync)
    "roblox_library": "",            # optional path to a specific libroblox.so
    "allow_unverified_build": False,
    "force_run_latest": False,

    # Device / input (Sober-style names, synced to the backend config).
    "device_preset": "pc-windows-11",  # pc|mobile|console|pc-windows-11|mobile-pixel-7|console-ps5
    "touch_mode": "off",               # off | on | fake-off
    "use_console_experience": False,   # true -> console device preset
    "enable_mobile_home_screen": False,  # true (with touch_mode off) -> mobile preset
    "raw_mouse": False,
    "system_cursor": False,
    "hardware_cursor": False,
    "controller_deadzone": 5,

    # Window / session.
    "window_width": 1280,
    "window_height": 720,
    "window_title": "Roblox",
    "enable_hidpi": False,
    "close_on_leave": False,
    "use_libsecret": False,

    # Performance.
    "enable_gamemode": True,          # true -> backend "auto", false -> "off"
    "mangohud": False,
    "multithreaded_rendering": False,
    "physics_worker_mode": "throughput",  # auto | latency | throughput
    "memory_limit_mb": 0,

    # Overlay (in-game).
    "overlay_fps": False,
    "overlay_ping": False,
    "server_location_indicator_enabled": False,
    "overlay_position": "bottom_left",

    # Discord Rich Presence.
    "discord_rpc_enabled": True,
    "discord_rpc_show_join_button": True,
    "discord_show_place_name": True,
    "discord_show_elapsed_time": True,

    # Mods / custom assets (backend asset overlay directory).
    "mods_enabled": True,
    "texture_overrides": True,
    "asset_overlay_dir": "",          # empty = backend default location

    # Updates / launcher state kept by the backend.
    "updates_automatic": True,
    "updates_source": "apk-pure",     # auto | apk-pure
    "server_history": 20,
    "appearance_theme": "roblox",     # roblox | dark | light | system

    "sync_on_launch": True,
    "history_enabled": True,
    "history_limit": 100,

    # Launch presets. A profile is a partial copy of the keys above;
    # it is NOT a Roblox account (accounts live inside the client).
    "active_profile": "default",
    "profiles": {"default": {}},

    # Fast flags. Values become strings in the backend fflags.json
    # ("True"/"False", numbers as text). A null value deletes the flag.
    "active_fflag_presets": [],
    "fflag_presets": {
        "low-latency": {"FFlagDebugDisableDRS": True},
    },
    "fflags": {},
}

DEVICE_ALIASES = {
    "pc": "pc-windows-11",
    "mobile": "mobile-pixel-7",
    "console": "console-ps5",
    "pc-windows-11": "pc-windows-11",
    "mobile-pixel-7": "mobile-pixel-7",
    "console-ps5": "console-ps5",
}
GRAPHICS_BACKENDS = {"direct-vulkan", "opengl", "system", "angle-vulkan"}
VR_MODES = {"off", "on", "auto"}
TOUCH_MODES = {"off", "on", "fake-off"}
OVERLAY_POSITIONS = {"top_center", "top_right", "bottom_left", "bottom_center", "bottom_right"}


def die(message, code=1):
    print(f"melon: error: {message}", file=sys.stderr)
    raise SystemExit(code)


def config_home():
    xdg = os.environ.get("XDG_CONFIG_HOME")
    return Path(xdg).expanduser() if xdg else Path.home() / ".config"


def data_home():
    xdg = os.environ.get("XDG_DATA_HOME")
    return Path(xdg).expanduser() if xdg else Path.home() / ".local" / "share"


def state_home():
    xdg = os.environ.get("XDG_STATE_HOME")
    return Path(xdg).expanduser() if xdg else Path.home() / ".local" / "state"


def config_path():
    return config_home() / "melon" / "config.json"


def history_path():
    return state_home() / "melon" / "history.jsonl"


def backend_config_dir(cfg):
    custom = str(cfg.get("backend_config_dir") or "").strip()
    if custom:
        return Path(custom).expanduser()
    return config_home() / "mocktail"


def asset_overlay_dir(cfg):
    custom = str(cfg.get("asset_overlay_dir") or "").strip()
    if custom:
        return Path(custom).expanduser()
    return data_home() / "mocktail" / "asset_overlay"


def deep_merge(base, override):
    out = dict(base)
    for key, value in (override or {}).items():
        if isinstance(value, dict) and isinstance(out.get(key), dict):
            out[key] = deep_merge(out[key], value)
        else:
            out[key] = value
    return out


def read_config_file():
    """Return the raw JSON object from the config file ({} if absent)."""
    path = config_path()
    if not path.exists():
        return {}
    try:
        data = json.loads(path.read_text(encoding="utf-8"))
    except json.JSONDecodeError as exc:
        die(f"{path} is not valid JSON ({exc}). Fix it or delete it and run `melon init`.")
    if not isinstance(data, dict):
        die(f"{path} must contain a JSON object. Fix it or delete it and run `melon init`.")
    return data


def load_config(profile=None, warn=True):
    """Defaults <- config file <- active profile (or --profile)."""
    raw = read_config_file()
    if warn:
        unknown = sorted(set(raw) - set(DEFAULTS))
        if unknown:
            print(f"melon: warning: unknown config key(s) ignored: {', '.join(unknown)}",
                  file=sys.stderr)
    cfg = deep_merge(DEFAULTS, raw)

    name = profile or cfg.get("active_profile") or "default"
    profiles = cfg.get("profiles") or {}
    if not isinstance(profiles, dict):
        die("config key 'profiles' must be an object")
    if profile is not None and name not in profiles:
        die(f"no profile named {name!r} (available: {', '.join(sorted(profiles)) or 'none'})")
    overrides = profiles.get(name) or {}
    if not isinstance(overrides, dict):
        die(f"profile {name!r} must be an object")
    cfg = deep_merge(cfg, overrides)
    cfg["_profile_name"] = name

    validate(cfg)
    return cfg


def validate(cfg):
    if cfg.get("vr") not in VR_MODES and cfg.get("vr") is not None:
        die(f"config 'vr' must be one of {sorted(VR_MODES)}, got {cfg.get('vr')!r}")
    if cfg.get("touch_mode") not in TOUCH_MODES:
        die(f"config 'touch_mode' must be one of {sorted(TOUCH_MODES)}, got {cfg.get('touch_mode')!r}")
    backend = cfg.get("graphics_backend")
    if backend is not None and backend not in GRAPHICS_BACKENDS:
        die(f"config 'graphics_backend' must be one of {sorted(GRAPHICS_BACKENDS)}, got {backend!r}")
    preset = cfg.get("device_preset")
    if preset not in DEVICE_ALIASES:
        die(f"config 'device_preset' must be one of {sorted(DEVICE_ALIASES)}, got {preset!r}")
    if cfg.get("overlay_position") not in OVERLAY_POSITIONS:
        die(f"config 'overlay_position' must be one of {sorted(OVERLAY_POSITIONS)}, "
            f"got {cfg.get('overlay_position')!r}")
    for key in ("window_width", "window_height", "controller_deadzone",
                "memory_limit_mb", "server_history", "history_limit"):
        value = cfg.get(key)
        if value is not None and (not isinstance(value, int) or isinstance(value, bool) or value < 0):
            die(f"config {key!r} must be a non-negative integer, got {value!r}")
    if not isinstance(cfg.get("backend_args") or [], list):
        die("config 'backend_args' must be a list")
    if not isinstance(cfg.get("env") or {}, dict):
        die("config 'env' must be an object")
    for name in cfg.get("active_fflag_presets") or []:
        if name not in (cfg.get("fflag_presets") or {}):
            die(f"active FFlag preset {name!r} is not defined in 'fflag_presets' "
                f"(available: {', '.join(sorted(cfg.get('fflag_presets') or {})) or 'none'})")


def resolve_device(cfg):
    """Precedence: console experience > touch/mobile-home > device_preset."""
    if cfg.get("use_console_experience"):
        return "console-ps5"
    if cfg.get("touch_mode") == "on" or (
        cfg.get("enable_mobile_home_screen") and cfg.get("touch_mode") == "off"
    ):
        return "mobile-pixel-7"
    return DEVICE_ALIASES[cfg["device_preset"]]


def resolve_graphics(cfg):
    if cfg.get("use_opengl"):
        return "opengl"
    return cfg.get("graphics_backend")


# --- Backend config.yaml sync (preserves comments and unrelated keys) ---

def yaml_scalar(value):
    if isinstance(value, bool):
        return "true" if value else "false"
    if isinstance(value, int):
        return str(value)
    if isinstance(value, float):
        return repr(value)
    text = str(value)
    if re.fullmatch(r"[A-Za-z0-9_./-]+", text) and text not in ("true", "false", "null"):
        return text
    return json.dumps(text)


def _yaml_headers(lines):
    headers = []  # (index, indent, key)
    for i, line in enumerate(lines):
        match = re.match(r"^(\s*)([A-Za-z_][\w-]*):\s*(#.*)?$", line.rstrip("\n"))
        if match:
            headers.append((i, len(match.group(1)), match.group(2)))
    return headers


def _find_section_from(headers, path):
    """(index, indent) of the header line for `path`, or None."""
    start = -1
    parent_indent = -2
    found = None
    for depth, key in enumerate(path):
        want_indent = depth * 2
        found = None
        for idx, indent, name in headers:
            if idx > start and name == key and indent == want_indent and indent > parent_indent:
                found = (idx, indent)
                break
        if found is None:
            return None
        start, parent_indent = found
    return found


def _section_insert_pos(lines, header_idx, header_indent):
    pos = header_idx + 1
    while pos < len(lines):
        line = lines[pos]
        if line.strip() == "":
            pos += 1
            continue
        indent = len(line) - len(line.lstrip(" "))
        if indent > header_indent:
            pos += 1
            continue
        break
    return pos


def yaml_set(text, path, value):
    """Set one scalar at a dotted path in YAML text, preserving the rest."""
    lines = text.splitlines(keepends=True)
    if lines and not lines[-1].endswith("\n"):
        lines[-1] += "\n"
    rendered = yaml_scalar(value)

    # Find an existing `key: value` line under the parent section.
    parent = _find_section_from(_yaml_headers(lines), path[:-1]) if len(path) > 1 else None
    key_indent = (len(path) - 1) * 2
    key = path[-1]
    start = parent[0] if parent else -1
    parent_indent = parent[1] if parent else -2
    for i in range(start + 1, len(lines)):
        line = lines[i].rstrip("\n")
        if line.strip() == "":
            continue
        indent = len(line) - len(line.lstrip(" "))
        if indent <= parent_indent and i != start:
            break
        match = re.match(rf"^({' ' * key_indent}){re.escape(key)}:\s*([^#\n]*?)(\s+#.*)?$", line)
        if match:
            comment = match.group(3) or ""
            lines[i] = f"{' ' * key_indent}{key}: {rendered}{comment}\n"
            return "".join(lines)

    # Ensure the parent section exists, then insert the key inside it.
    for depth in range(1, len(path)):
        sub = path[:depth]
        if _find_section_from(_yaml_headers(lines), sub) is None:
            parent_pos = None
            if depth > 1:
                grand = _find_section_from(_yaml_headers(lines), sub[:-1])
                parent_pos = _section_insert_pos(lines, grand[0], grand[1]) if grand else None
            indent = " " * ((depth - 1) * 2)
            new_line = f"{indent}{sub[-1]}:\n"
            if parent_pos is None:
                lines.append(new_line)
            else:
                lines.insert(parent_pos, new_line)
    parent = _find_section_from(_yaml_headers(lines), path[:-1]) if len(path) > 1 else None
    new_line = f"{' ' * key_indent}{key}: {rendered}\n"
    if parent is None:
        lines.append(new_line)
    else:
        lines.insert(_section_insert_pos(lines, parent[0], parent[1]), new_line)
    return "".join(lines)


def sync_values(cfg):
    """Ordered (yaml_path, value) pairs Melon writes to the backend config."""
    pairs = [
        (("device",), resolve_device(cfg)),
        (("auth", "use_libsecret"), bool(cfg.get("use_libsecret"))),
        (("appearance", "theme"), cfg.get("appearance_theme") or "roblox"),
        (("launcher", "server_history"), cfg.get("server_history")),
        (("performance", "gamemode"), "auto" if cfg.get("enable_gamemode") else "off"),
        (("performance", "mangohud"), bool(cfg.get("mangohud"))),
        (("performance", "multithreaded_rendering"), bool(cfg.get("multithreaded_rendering"))),
        (("performance", "physics_worker_mode"), cfg.get("physics_worker_mode") or "throughput"),
        (("performance", "memory_limit_mb"), cfg.get("memory_limit_mb")),
        (("input", "raw_mouse"), bool(cfg.get("raw_mouse"))),
        (("input", "system_cursor"), bool(cfg.get("system_cursor"))),
        (("input", "hardware_cursor"), bool(cfg.get("hardware_cursor"))),
        (("input", "controller_deadzone"), cfg.get("controller_deadzone")),
        (("overlay", "location"), bool(cfg.get("server_location_indicator_enabled"))),
        (("overlay", "fps"), bool(cfg.get("overlay_fps"))),
        (("overlay", "ping"), bool(cfg.get("overlay_ping"))),
        (("overlay", "position"), cfg.get("overlay_position")),
        (("integrations", "discord_rpc", "enabled"), bool(cfg.get("discord_rpc_enabled"))),
        (("integrations", "discord_rpc", "show_place_name"), bool(cfg.get("discord_show_place_name"))),
        (("integrations", "discord_rpc", "show_elapsed_time"), bool(cfg.get("discord_show_elapsed_time"))),
        (("integrations", "discord_rpc", "join", "enabled"), bool(cfg.get("discord_rpc_show_join_button"))),
        (("window", "width"), cfg.get("window_width")),
        (("window", "height"), cfg.get("window_height")),
        (("window", "title"), cfg.get("window_title") or "Roblox"),
        (("window", "high_dpi"), bool(cfg.get("enable_hidpi"))),
        (("window", "close_on_leave"), bool(cfg.get("close_on_leave"))),
        (("assets", "overlay"), bool(cfg.get("mods_enabled"))),
        (("assets", "texture_overrides"), bool(cfg.get("texture_overrides"))),
        (("updates", "automatic"), bool(cfg.get("updates_automatic"))),
        (("updates", "source"), cfg.get("updates_source") or "apk-pure"),
    ]
    graphics = resolve_graphics(cfg)
    if graphics:
        pairs.insert(2, (("graphics", "backend"), graphics))
    if cfg.get("frame_rate_limit") is not None:
        pairs.append((("graphics", "frame_rate_limit"), cfg["frame_rate_limit"]))
    if cfg.get("vsync") is not None:
        pairs.append((("graphics", "vsync"), cfg["vsync"]))
    # Drop pairs whose value is None (leave the backend setting untouched).
    return [(path, value) for path, value in pairs if value is not None]


def sync_backend_config(cfg):
    """Apply config.json to backend config.yaml + fflags.json. Returns paths."""
    directory = backend_config_dir(cfg)
    directory.mkdir(parents=True, exist_ok=True)

    yaml_path = directory / "config.yaml"
    if yaml_path.exists():
        text = yaml_path.read_text(encoding="utf-8")
    else:
        text = "version: 1\n"
    for path, value in sync_values(cfg):
        text = yaml_set(text, path, value)
    if not text.endswith("\n"):
        text += "\n"
    yaml_path.write_text(text, encoding="utf-8")

    fflags_path = directory / "fflags.json"
    merged = collect_fflags(cfg)
    existing = {}
    if fflags_path.exists():
        try:
            existing = json.loads(fflags_path.read_text(encoding="utf-8"))
        except json.JSONDecodeError as exc:
            die(f"{fflags_path} is not valid JSON ({exc}); refusing to overwrite it.")
        if not isinstance(existing, dict):
            die(f"{fflags_path} must contain a JSON object; refusing to overwrite it.")
    existing.update(merged)
    # A null in Melon config means "remove this flag", handled in collect.
    fflags_path.write_text(json.dumps(existing, indent=2, sort_keys=True) + "\n", encoding="utf-8")
    return yaml_path, fflags_path


def normalize_fflag(value):
    if isinstance(value, bool):
        return "True" if value else "False"
    if isinstance(value, (int, float)):
        return str(value)
    return str(value)


def collect_fflags(cfg, removals=None):
    """Active presets in order, then config 'fflags'. Null deletes a flag."""
    out = {}
    sources = []
    presets = cfg.get("fflag_presets") or {}
    for name in cfg.get("active_fflag_presets") or []:
        sources.append(presets.get(name) or {})
    sources.append(cfg.get("fflags") or {})
    for source in sources:
        for key, value in source.items():
            if value is None:
                out.pop(key, None)
                if removals is not None:
                    removals.add(key)
            else:
                out[key] = normalize_fflag(value)
    return out


# --- History ---

def read_history(limit=None):
    path = history_path()
    if not path.exists():
        return []
    entries = []
    for line in path.read_text(encoding="utf-8").splitlines():
        line = line.strip()
        if not line:
            continue
        try:
            entries.append(json.loads(line))
        except json.JSONDecodeError:
            continue
    return entries[-limit:] if limit else entries


def record_history(cfg, uri, started, duration, exit_code):
    if not cfg.get("history_enabled", True):
        return
    path = history_path()
    path.parent.mkdir(parents=True, exist_ok=True)
    entry = {
        "time": started,
        "profile": cfg.get("_profile_name", "default"),
        "uri": uri or "",
        "backend": str(cfg.get("backend")),
        "duration_s": round(duration, 1),
        "exit_code": exit_code,
    }
    with path.open("a", encoding="utf-8") as handle:
        handle.write(json.dumps(entry) + "\n")
    keep = cfg.get("history_limit") or 100
    entries = read_history()
    if len(entries) > keep:
        path.write_text(
            "".join(json.dumps(e) + "\n" for e in entries[-keep:]), encoding="utf-8"
        )


# --- Launch ---

def find_backend(cfg):
    backend = str(cfg.get("backend") or "mocktail")
    if "/" in backend:
        path = Path(backend).expanduser()
        if path.exists() and os.access(path, os.X_OK):
            return str(path)
        die(f"backend not found or not executable: {backend} "
            "(set 'backend' in the config file, e.g. to your Nightcap/Mocktail binary)")
    found = shutil.which(backend)
    if not found:
        die(f"backend {backend!r} is not on PATH. Install Nightcap/Mocktail "
            "or set 'backend' in the config file to its full path.")
    return found


def build_command(cfg, uri, extra_args):
    cmd = [find_backend(cfg)]
    cmd += [str(a) for a in (cfg.get("backend_args") or [])]

    library = str(cfg.get("roblox_library") or "").strip()
    if library:
        cmd += ["--roblox-lib", str(Path(library).expanduser())]
    if cfg.get("headless"):
        cmd.append("--headless")
    vr = cfg.get("vr")
    if vr == "on":
        cmd.append("--vr")
    elif vr == "off":
        cmd.append("--no-vr")
    graphics = resolve_graphics(cfg)
    if graphics:
        cmd += ["--graphics", graphics]
    if cfg.get("allow_unverified_build"):
        cmd.append("--allow-unverified-build")
    if cfg.get("force_run_latest"):
        cmd.append("--force-run-latest")
    if cfg.get("open_game_directly"):
        cmd.append("--play")
    if uri:
        if uri.startswith(("roblox:", "roblox-player:")):
            cmd += ["--launch-uri", uri]
        else:
            cmd.append(uri)
    cmd += [str(a) for a in extra_args]
    return cmd


def build_env(cfg):
    env = dict(os.environ)
    for key, value in (cfg.get("env") or {}).items():
        env[str(key)] = str(value)
    return env


def play(argv):
    profile = None
    dry_run = False
    no_sync = False
    uri = None
    extra = []
    i = 0
    while i < len(argv):
        arg = argv[i]
        if arg in ("-h", "--help"):
            print(USAGE)
            return 0
        elif arg == "--version":
            print(f"Melon {VERSION}")
            return 0
        elif arg == "--dry-run":
            dry_run = True
        elif arg == "--no-sync":
            no_sync = True
        elif arg == "--profile":
            i += 1
            if i >= len(argv):
                die("--profile needs a name")
            profile = argv[i]
        elif arg.startswith("--profile="):
            profile = arg.split("=", 1)[1]
        elif arg == "--":
            extra += argv[i + 1:]
            break
        elif uri is None and not arg.startswith("-"):
            uri = arg
        else:
            extra.append(arg)
        i += 1

    cfg = load_config(profile=profile)
    cmd = build_command(cfg, uri, extra)
    env = build_env(cfg)

    if dry_run:
        print(f"config:  {config_path()}")
        print(f"profile: {cfg['_profile_name']}")
        if cfg.get("sync_on_launch") and not no_sync:
            print(f"syncs:   {backend_config_dir(cfg) / 'config.yaml'}")
            print(f"         {backend_config_dir(cfg) / 'fflags.json'}")
        shown_env = {k: v for k, v in (cfg.get("env") or {}).items()}
        if shown_env:
            print(f"env:     {shown_env}")
        print("command: " + " ".join(cmd))
        return 0

    if cfg.get("sync_on_launch") and not no_sync:
        sync_backend_config(cfg)

    started = datetime.now(timezone.utc).isoformat(timespec="seconds")
    begin = time.monotonic()
    try:
        result = subprocess.run(cmd, env=env)
        exit_code = result.returncode
    except KeyboardInterrupt:
        exit_code = 130
    record_history(cfg, uri, started, time.monotonic() - begin, exit_code)
    return exit_code


# --- Other commands ---

def cmd_init(argv):
    force = "--force" in argv
    path = config_path()
    if path.exists() and not force:
        print(f"Config already exists: {path}")
        print("Edit it with your editor, or run `melon init --force` to reset it.")
        return 0
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(DEFAULTS, indent=2) + "\n", encoding="utf-8")
    print(f"Created {path}")
    print("Edit it with your editor, then run `melon` to open Roblox.")
    return 0


def cmd_config(argv):
    path = config_path()
    if "--edit" in argv:
        if not path.exists():
            cmd_init([])
        editor = os.environ.get("EDITOR") or shutil.which("editor") or shutil.which("vi")
        if not editor:
            die("no editor found ($EDITOR is unset); edit the file by hand:\n  " + str(path))
        return subprocess.run([editor, str(path)]).returncode
    print(path)
    return 0


def cmd_sync(argv):
    profile = None
    if "--profile" in argv:
        profile = argv[argv.index("--profile") + 1]
    cfg = load_config(profile=profile)
    yaml_path, fflags_path = sync_backend_config(cfg)
    print(f"Synced {yaml_path}")
    print(f"Synced {fflags_path}")
    return 0


def cmd_doctor(argv):
    ok = True

    def check(label, good, detail="", required=True):
        nonlocal ok
        mark = "ok  " if good else ("FAIL" if required else "warn")
        if not good and required:
            ok = False
        print(f"[{mark}] {label}" + (f" - {detail}" if detail else ""))

    path = config_path()
    check(f"config file {path}", path.exists(), "run `melon init`" if not path.exists() else "")
    cfg = None
    if path.exists():
        try:
            cfg = load_config()
            check("config is valid", True, f"profile {cfg['_profile_name']!r}")
        except SystemExit:
            check("config is valid", False, "see error above")
    if cfg is not None:
        try:
            backend = find_backend(cfg)
            check(f"backend {cfg.get('backend')!r}", True, backend)
            version = subprocess.run([backend, "--version"], capture_output=True,
                                     text=True, timeout=15)
            text = (version.stdout or version.stderr).strip().splitlines()
            check("backend runs", version.returncode == 0, text[0] if text else "")
        except SystemExit:
            check(f"backend {cfg.get('backend')!r}", False,
                  "install Nightcap/Mocktail or fix 'backend' in the config")
        directory = backend_config_dir(cfg)
        check(f"backend config dir {directory}", directory.exists(),
              "created on first `melon sync`/launch" if not directory.exists() else "",
              required=False)
        if (directory / "config.yaml").exists():
            check("backend config.yaml", True, str(directory / "config.yaml"))
        fflags_file = directory / "fflags.json"
        if fflags_file.exists():
            try:
                json.loads(fflags_file.read_text(encoding="utf-8"))
                check("backend fflags.json is valid", True, str(fflags_file))
            except json.JSONDecodeError:
                check("backend fflags.json is valid", False, str(fflags_file))
        overlay = asset_overlay_dir(cfg)
        check(f"asset overlay dir {overlay}", overlay.exists(),
              "optional; `melon assets --create` makes it" if not overlay.exists() else "",
              required=False)
    print("Melon is ready." if ok else "Melon has problems (see above).")
    return 0 if ok else 1


def cmd_history(argv):
    limit = 20
    if "--limit" in argv:
        try:
            limit = int(argv[argv.index("--limit") + 1])
        except (IndexError, ValueError):
            die("--limit needs an integer")
    entries = read_history(limit)
    if not entries:
        print("No launches recorded yet. Run `melon` first.")
        return 0
    for entry in entries:
        uri = entry.get("uri") or "(home)"
        print(f"{entry.get('time','?')}  profile={entry.get('profile','?')}  "
              f"{entry.get('duration_s','?')}s  exit={entry.get('exit_code','?')}  {uri}")
    return 0


def cmd_rejoin(argv):
    for entry in reversed(read_history()):
        if entry.get("uri"):
            return play([entry["uri"]] + argv)
    die("no URI in history to rejoin; play something first, e.g. `melon play <uri>`")


def cmd_search(argv):
    if not argv:
        die("usage: melon search <text>")
    needle = " ".join(argv).lower()
    cfg = load_config()
    hits = 0
    for entry in read_history():
        if needle in str(entry.get("uri", "")).lower():
            print(f"history: {entry.get('time','?')}  {entry.get('uri','')}")
            hits += 1
    for name in sorted((cfg.get("profiles") or {}).keys()):
        if needle in name.lower():
            print(f"profile: {name}")
            hits += 1
    for name in sorted((cfg.get("fflag_presets") or {}).keys()):
        if needle in name.lower():
            print(f"fflag preset: {name}")
            hits += 1
    if not hits:
        print(f"No matches for {needle!r}.")
    return 0


def cmd_fflags(argv):
    cfg = load_config()
    action = argv[0] if argv else "list"
    if action == "list":
        merged = collect_fflags(cfg)
        print("Active FFlags (presets + config):")
        if merged:
            for key in sorted(merged):
                print(f"  {key} = {merged[key]}")
        else:
            print("  (none)")
        presets = cfg.get("fflag_presets") or {}
        print(f"Presets: {', '.join(sorted(presets)) or '(none)'}")
        print(f"Active presets: {', '.join(cfg.get('active_fflag_presets') or []) or '(none)'}")
        return 0
    if action == "search":
        if len(argv) < 2:
            die("usage: melon fflags search <text>")
        needle = " ".join(argv[1:]).lower()
        for name, flags in sorted((cfg.get("fflag_presets") or {}).items()):
            if needle in name.lower() or any(needle in k.lower() for k in flags):
                print(f"{name}: {', '.join(sorted(flags))}")
        for key in sorted((cfg.get("fflags") or {}).keys()):
            if needle in key.lower():
                print(f"fflags: {key}")
        return 0
    if action == "import":
        if len(argv) < 2:
            die("usage: melon fflags import <file.json>")
        source = Path(argv[1]).expanduser()
        if not source.exists():
            die(f"no such file: {source}")
        try:
            imported = json.loads(source.read_text(encoding="utf-8"))
        except json.JSONDecodeError as exc:
            die(f"{source} is not valid JSON ({exc})")
        if not isinstance(imported, dict):
            die(f"{source} must contain a JSON object")
        raw = read_config_file()
        merged = dict(raw.get("fflags") or {})
        merged.update(imported)
        raw["fflags"] = merged
        path = config_path()
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(json.dumps(deep_merge(DEFAULTS, raw), indent=2) + "\n", encoding="utf-8")
        print(f"Imported {len(imported)} FFlag(s) into {path} under 'fflags'.")
        return 0
    die(f"unknown fflags action {action!r} (list|search|import)")


def cmd_assets(argv):
    cfg = load_config()
    directory = asset_overlay_dir(cfg)
    if "--create" in argv:
        directory.mkdir(parents=True, exist_ok=True)
        print(f"Created {directory}")
    else:
        print(directory)
        print("exists" if directory.exists() else "missing (run `melon assets --create`)")
    print("Put custom cursors/fonts/sounds in subfolders here, like Sober/Nightcap overlays.")
    return 0


def handler_desktop_path():
    return data_home() / "applications" / "melon-roblox-handler.desktop"


def cmd_install_handler(argv):
    melon_bin = shutil.which("melon") or str(Path(__file__).resolve())
    path = handler_desktop_path()
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(
        "[Desktop Entry]\n"
        "Type=Application\n"
        "Name=Melon Roblox Handler\n"
        "Comment=Open Roblox links with Melon\n"
        f"Exec={melon_bin} play %u\n"
        "Terminal=false\n"
        "Icon=melon\n"
        "MimeType=x-scheme-handler/roblox;x-scheme-handler/roblox-player;\n"
        "Categories=Game;\n",
        encoding="utf-8",
    )
    subprocess.run(["update-desktop-database", str(path.parent)],
                   capture_output=True)
    print(f"Installed {path}")
    print("roblox: and roblox-player: browser links now open through Melon.")
    return 0


def cmd_uninstall_handler(argv):
    path = handler_desktop_path()
    if path.exists():
        path.unlink()
        print(f"Removed {path}")
    else:
        print(f"Not installed: {path}")
    return 0


COMMANDS = {
    "init": cmd_init,
    "config": cmd_config,
    "sync": cmd_sync,
    "doctor": cmd_doctor,
    "history": cmd_history,
    "rejoin": cmd_rejoin,
    "search": cmd_search,
    "fflags": cmd_fflags,
    "assets": cmd_assets,
    "install-handler": cmd_install_handler,
    "uninstall-handler": cmd_uninstall_handler,
}


def main(argv=None):
    argv = list(sys.argv[1:] if argv is None else argv)
    if not argv:
        return play([])
    first = argv[0]
    if first in ("-h", "--help", "help"):
        print(USAGE)
        return 0
    if first in ("--version", "-V", "version"):
        print(f"Melon {VERSION}")
        return 0
    if first in ("play", "launch", "open"):
        return play(argv[1:])
    handler = COMMANDS.get(first)
    if handler:
        return handler(argv[1:])
    # Anything else is a launch: a URI, a place id, or play flags.
    return play(argv)


if __name__ == "__main__":
    raise SystemExit(main())
