// Modified by vii from komaruworld/mocktail. See README "About this fork".
#include "runtime/runtime_config_bootstrap.h"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

namespace mocktail {
namespace runtime {
namespace {

constexpr std::string_view kDefaultRuntimeConfig =
    R"yaml(# Modified by vii from komaruworld/mocktail. See README "About this fork".
# Mocktail configuration.
# The file is created once with mode 0600. Mocktail never replaces your edits.

# Integer: configuration schema version. Only version 1 is supported.
version: 1

# One-line device preset. Short aliases pc, mobile, and console are accepted.
# Presets: pc-windows-11, mobile-pixel-7, console-ps5.
# Use the mapping below for a custom profile.
device: pc-windows-11

# Detailed alternative (replace the scalar device line above):
# device:
#   type: mobile
#   platform: Android
#   name: Google Pixel 9 Pro
#   manufacturer: Google
#   model: Pixel 9 Pro
#   brand: google
#   code: komodo
#   sku: pixel-9-pro
#   soc_model: Google Tensor G4
#   touch: true
#   mouse: false
#   keyboard: false

runtime:
  # Boolean (default: false): start without a visible SDL window.
  headless: false
  # String (optional): use a specific x86_64 libroblox.so instead of the
  # active verified payload.
  # roblox_library: /absolute/path/to/libroblox.so

launcher:
  # Integer 0-100 (default: 20): servers kept in servers.json in the state
  # folder. 0 keeps none and empties the list.
  server_history: 20
  # Boolean (default: true): Rejoin asks Roblox, with your sign-in, whether a public server still runs.
  check_servers: true
  # Boolean (default: false): start the game without showing the launcher.
  open_game_directly: false
  # String (default: keep): what the launcher does once the game window shows.
  # keep, minimize (to the tray when the desktop has one), or close.
  after_play: keep
  # Boolean (default: false): bring the launcher back when the game closes, after minimize or close.
  reopen_after_game: false
  # Up to 4 setting keys, comma-separated: the quick settings on the launcher's Home.
  # quick_settings: graphics.frame_rate_limit,overlay.fps
  # String (default: nightcap): Home's banner. nightcap, off, or custom.
  home_background: nightcap
  # home_background_image: /home/you/Pictures/dusk.jpg
  # Integer 50-100 (default: 100): the launcher window's opacity in percent.
  window_opacity: 100

launch:
  # Command line the game starts through; %command% marks Nightcap, else last.
  # wrapper: gamescope -f --
  # One NAME=value a line; a line starting with # is switched off.
  # environment: "MESA_SHADER_CACHE_MAX_SIZE=4G"

auth:
  use_libsecret: false

appearance:
  # String (default: roblox): use Roblox's saved account theme. Supported
  # overrides: dark, light, or system (follow the desktop color scheme).
  theme: roblox

graphics:
  # String (default: direct-vulkan): graphics backend. Use opengl on hardware
  # without a working Vulkan driver; OpenGL ES 3.0 or newer is required.
  # Recommended values: direct-vulkan, opengl, system, angle-vulkan.
  backend: direct-vulkan
  # Optional string or integer: Mocktail frame-rate override. Leave commented
  # (or use -1) to let Roblox Basic Settings own the cap. Supported overrides:
  # display, unlimited, or any positive integer. Values up to 240 are forwarded
  # to DFIntTaskSchedulerTargetFps; unlimited and higher values set FramerateCap
  # in Roblox's own settings, since Roblox stops the scheduler flag at 240.
  # frame_rate_limit: -1
  # Optional presentation synchronization override: auto, on, or off. auto
  # presents through the lowest-latency synchronized mode the driver offers
  # unless frame_rate_limit is unlimited.
  # vsync: off
  # Boolean (default: true): keep ETC2/EAC textures compressed as BC7/BC4/BC5
  # on the GPU to use less video memory. Set false if textures look wrong;
  # new textures are then still compressed while video memory is low.
  # texture_compression: true
  # Boolean (default: true): use a faster texture encoder while many textures
  # load, to avoid stutter. Only applies with texture_compression on. Set false
  # if textures turn black on a low-memory GPU.
  # smooth_texture_loading: true

assets:
  # Boolean (default: true): use asset_overlay's cursors, fonts and sounds.
  overlay: true
  # Boolean (default: true): use the PNGs in the textures folder.
  texture_overrides: true

# vr:
  # String (default: off): VR through OpenXR on supported Roblox
  # builds. off always starts on the desktop. on always starts in VR, like
  # --vr. auto starts in VR when SteamVR is already running with a connected
  # headset (ALVR included), and on the desktop otherwise. auto never starts
  # SteamVR. --vr and --no-vr override this for one launch. The older
  # enabled: true/false still works as on/off; set one or the other.
  # Standalone OpenXR test scene: mocktail-vr-probe --scene.
  # mode: off
  # play_button: false (true adds Play VR next to Play in the launcher)
  # String (default: fxaa): smooth jagged edges in the headset. Roblox draws
  # the VR eyes without anti-aliasing, so each eye is filtered on its way to
  # the headset. fxaa is the cheapest. smaa finds edges more precisely and
  # keeps text and fine detail sharper, at a little more GPU time. off sends
  # the eyes as rendered.
  # anti_aliasing: fxaa
  # Optional string or integer: frame-rate limit used instead of
  # graphics.frame_rate_limit while VR is active. Same values: -1 (Roblox's
  # own cap, usually 60), display, unlimited, or any positive integer. The
  # default, unlimited, lets the OpenXR runtime pace frames at the headset's
  # refresh rate.
  # frame_rate_limit: unlimited
  # Boolean (default: true): use the Quest app's floating in-game toolbar,
  # which you can drag, instead of the older bottom bar. A value for its
  # FFlags in fflags.json still wins.
  # spatial_toolbar: true
  # runtime: auto (or system, wivrn, steamvr, alvr; XR_RUNTIME_JSON wins)
  # Number (default: 1.0): scales each side of the eye size the runtime asks
  # for, from 0.25 to 2.0. Lower is faster and blurrier.
  # render_scale: 1.0
  # Boolean (default: true): copy the left eye to the desktop window.
  # desktop_mirror: true
  # Number (default: 1.0): scales head, hand and eye offsets, from 0.1 to 10.
  # world_scale: 1.0
  # String (default: aim): aim points hands where the controller points; grip
  # follows how it is held.
  # hand_pose_source: aim
  # Number (default: -20): degrees added to Roblox's own hand pitch, from -90
  # to 90.
  # hand_pitch_offset: -20

performance:
  # Boolean (default: false): size Roblox scheduler/render queues from every
  # physical CPU core. A place's Lua/main thread can still remain serial.
  multithreaded_rendering: false
  # String (default: throughput): `throughput` makes every physical core
  # available to Roblox worker pools; `latency` preserves Roblox-managed pool
  # sizes and coalesces midphase work. Supported: auto, latency, throughput.
  physics_worker_mode: throughput
  # Integer MiB (default: 0): hard RAM cap for the Mocktail process tree.
  # 0 disables the cap. cgroup v2 also disables swap; other Linux systems use
  # an RSS+swap watchdog. 6144 is a conservative starting point for 32 GiB RAM.
  memory_limit_mb: 0
  # String (default: auto): request Feral GameMode when its host daemon and
  # client library are available. Supported values: auto, on, off.
  gamemode: auto
  mangohud: false

audio:
  # String (default: default): `default` follows the host system output.
  # To pin output, copy an exact SDL device name printed during startup.
  output_device: default
  # String (default: default): input device name, `id:<number>` printed during
  # startup, or `disabled`. IDs disambiguate duplicate names but may change
  # between boots; prefer the exact device name when it is unique.
  input_device: default

input:
  # Boolean (default: false): send mouse look deltas in the host's own units.
  # They are otherwise scaled by the window's pixel density divided by the
  # desktop display scale, which cancels to 1.0 unless fractional scaling makes
  # the two disagree. Turn this on when first-person aiming feels too slow or
  # too fast under fractional scaling. The pointer position is unaffected.
  raw_mouse: false
  # Boolean (default: false): tap Scroll Lock after 10 minutes without
  # input, so Roblox doesn't kick you for being idle.
  anti_afk: false
  # Boolean (default: false): use the desktop's cursor theme for the arrow,
  # hand and text cursors instead of Roblox's pictures.
  system_cursor: false
  # Boolean (default: false): only for desktop cursor effects, like Hyprland
  # plugins. The desktop draws a game's own cursor instead of Roblox; the
  # shift lock cursor stays Roblox's. Most people should leave this off.
  hardware_cursor: false
  # Whole number from 0 to 50 (default: 5): how far a controller stick moves,
  # in percent, before it counts. 0 turns the deadzone off.
  controller_deadzone: 5

overlay:
  # Boolean (default: false): show the game server's location for a few
  # seconds after each join, at the top center. Downloads the community
  # server list, and asks ipinfo.io about servers not on it, only while
  # this is on.
  location: false
  # Boolean (default: false): show the country's flag instead of its code.
  location_flag: false
  # Integer (default: 12, 0-200): the location popup's distance from the top,
  # in pixels. 12 lines it up with Roblox's top bar.
  location_offset: 12
  # Booleans (default: false): keep the frame rate and ping on screen in game.
  fps: false
  ping: false
  # String (default: bottom_left): where the frame rate and ping go:
  # top_center, top_right, bottom_left, bottom_center, or bottom_right.
  position: bottom_left
  # Integer (default: 500): how often the frame rate and ping change, in
  # milliseconds: 250, 500, 1000, 2000, or 4000.
  update_interval_ms: 500
  # String (default: f8): the key or mouse button that lets you move, resize,
  # and switch the overlays in game, such as f8, left_alt, or mouse_4. off for
  # none.
  edit_key: f8
  # Boolean (default: false): show the keys and mouse buttons you press.
  keys: false
  # String (default: keycaps): how they look: keycaps, outline, or pill.
  keys_style: keycaps
  # String (default: action): movement is WASD and Space, action adds Q, E,
  # Shift, and Ctrl, and full adds 1 to 4, Tab, R, and F.
  keys_preset: action
  # String (default: movement): what the mouse shows beside them: off, clicks,
  # or movement for clicks and movement.
  keys_mouse: movement
  # String (default: auto): which device it shows: keys (keyboard and mouse),
  # controller, or auto for whichever was used last.
  keys_device: auto
  # String (default: auto): the controller drawn: xbox, playstation, or auto.
  keys_controller: auto

integrations:
  discord_rpc:
    # Boolean (default: true): publish Nightcap activity to Discord Desktop.
    # This never signs in to Discord and never reads an account token.
    enabled: true
    # Boolean (default: true): show the current Roblox experience name.
    show_place_name: true
    # Boolean (default: true): show how long the current session has run.
    show_elapsed_time: true
    join:
      # Boolean (default: true): let friends open the current experience. When
      # Roblox provides a public server ID, the button targets that server.
      enabled: true
      # Boolean (default: true): never expose private or reserved joins.
      public_servers_only: true
      # button_label: Join Server
    # English defaults. Uncomment only the lines you want to customize.
    # Text and image fields accept {place_name}, {place_icon}, and
    # {creator_name}. A field that expands an empty placeholder is left out,
    # and a "" title shows the app name.
    # title, state, and the images fields may be "" to hide them.
    # text:
    #   browsing: Browsing experiences
    #   joining: Joining an experience
    #   playing: "Playing {place_name}"
    #   state: "by {creator_name}"
    #   unknown_place: Unknown experience
    #   title: Roblox
    # Images take an https:// URL, or an asset key uploaded to application_id.
    # large: "" hides both images; the small image needs a large one.
    # images:
    #   large: "{place_icon}"
    #   large_text: "{place_name}"
    #   small: roblox_small
    #   small_text: Roblox
    # nightcap (default) or roblox: which Discord app shows your activity.
    # Roblox's app has no asset keys, so only image URLs show with it.
    # app: nightcap
    # Advanced: your own Discord application. It replaces app.
    # application_id: 123456789012345678

window:
  # Integer (default: 1280): initial window width in logical desktop units.
  width: 1280
  # Integer (default: 720): initial window height in logical desktop units.
  height: 720
  # String (default: Roblox): window title.
  title: Roblox
  # Boolean (default: false): render at physical display-pixel density instead
  # of the logical desktop resolution. Enable only for sharper high-DPI output.
  high_dpi: false
  # Boolean (default: false): close Nightcap when you leave a game, instead of
  # going back to the Roblox home screen. Switching games does not count.
  close_on_leave: false

network:
  # Boolean (default: false): follow the host HTTP/SOCKS5 proxy and
  # automatically use its current port. Do not combine with a fixed proxy.
  use_system_proxy: false
  # Optional fixed HTTP/SOCKS5 proxy. Uncomment host and port together.
  # The host must not contain a scheme such as http://.
  # proxy_scheme: http
  # String (optional, default: disabled): proxy host name or IP address.
  # proxy_host: 127.0.0.1
  # Integer (optional, default: disabled): proxy TCP port from 1 to 65535.
  # proxy_port: 8080
  # proxy_username: "user"
  # proxy_password: "password"
  # Absolute path (optional): custom PEM CA bundle. Mocktail reads this file
  # directly and does not replace it during Roblox payload updates.
  # ca_bundle: /home/user/.config/mocktail/cacert.pem

updates:
  # Boolean (default: true): check the latest Roblox version, derive an exact
  # HostAbi profile, run two isolated canaries with the selected graphics
  # backend, and promote only on success. An existing current payload is
  # preserved when probation fails.
  automatic: true
  # String (default: apk-pure): direct x86_64 APK provider selection. Both
  # accepted values resolve the provider chain, which currently starts with
  # APKPure. Supported values: auto, apk-pure.
  source: apk-pure
  # String (default: auto): Nightcap's own updates. auto checks GitHub at
  # most every 6 hours and an AppImage installs a new release by itself;
  # notify only checks; off never asks GitHub. A Roblox build that needs
  # a newer Nightcap still shows the update dialog.
  nightcap: auto
)yaml";

std::string ErrorMessage(std::string_view action, int error_number) {
  return std::string(action) + ": " + std::strerror(error_number);
}

bool WriteAll(int file, std::string_view contents, std::string* error) {
  const char* next = contents.data();
  std::size_t remaining = contents.size();
  while (remaining != 0) {
    const ssize_t written = write(file, next, remaining);
    if (written < 0) {
      if (errno == EINTR) {
        continue;
      }
      *error = ErrorMessage("cannot write first-run configuration", errno);
      return false;
    }
    next += written;
    remaining -= static_cast<std::size_t>(written);
  }
  return true;
}

bool InspectExistingConfig(const std::filesystem::path& config_file,
                           bool* exists, std::string* error) {
  struct stat metadata = {};
  if (lstat(config_file.c_str(), &metadata) != 0) {
    if (errno == ENOENT) {
      *exists = false;
      return true;
    }
    *error = ErrorMessage("cannot inspect first-run configuration", errno);
    return false;
  }
  *exists = true;
  if (!S_ISREG(metadata.st_mode)) {
    *error = S_ISLNK(metadata.st_mode)
                 ? "refusing symlink runtime configuration"
                 : "runtime configuration must be a regular file";
    return false;
  }
  return true;
}

}  // namespace

std::string_view DefaultRuntimeConfigYaml() { return kDefaultRuntimeConfig; }

RuntimeConfigBootstrapResult EnsureRuntimeConfigFile(
    const std::filesystem::path& config_file) {
  RuntimeConfigBootstrapResult result;
  if (config_file.empty() || config_file.filename().empty()) {
    result.error = "first-run configuration path must name a file";
    return result;
  }

  bool exists = false;
  if (!InspectExistingConfig(config_file, &exists, &result.error)) {
    return result;
  }
  if (exists) {
    return result;
  }

  std::filesystem::path parent = config_file.parent_path();
  if (parent.empty()) {
    parent = ".";
  }
  std::error_code filesystem_error;
  const bool parent_created =
      std::filesystem::create_directories(parent, filesystem_error);
  if (filesystem_error) {
    result.error = "cannot create configuration directory " + parent.string() +
                   ": " + filesystem_error.message();
    return result;
  }
  if (parent_created) {
    const int parent_directory =
        open(parent.c_str(), O_RDONLY | O_CLOEXEC | O_DIRECTORY | O_NOFOLLOW);
    if (parent_directory < 0 || fchmod(parent_directory, S_IRWXU) != 0) {
      const int operation_error = errno;
      if (parent_directory >= 0) {
        (void)close(parent_directory);
      }
      result.error = ErrorMessage("cannot secure configuration directory",
                                  operation_error);
      return result;
    }
    if (close(parent_directory) != 0) {
      result.error =
          ErrorMessage("cannot close configuration directory", errno);
      return result;
    }
  }

  std::string temporary_pattern =
      (parent / ("." + config_file.filename().string() + ".tmp.XXXXXX"))
          .string();
  std::vector<char> temporary_path(temporary_pattern.begin(),
                                   temporary_pattern.end());
  temporary_path.push_back('\0');
  const int temporary_file = mkstemp(temporary_path.data());
  if (temporary_file < 0) {
    result.error = ErrorMessage("cannot create temporary configuration", errno);
    return result;
  }

  const auto discard_temporary = [&temporary_path]() {
    (void)unlink(temporary_path.data());
  };
  if (fcntl(temporary_file, F_SETFD, FD_CLOEXEC) != 0 ||
      fchmod(temporary_file, S_IRUSR | S_IWUSR) != 0) {
    const int operation_error = errno;
    (void)close(temporary_file);
    discard_temporary();
    result.error =
        ErrorMessage("cannot secure temporary configuration", operation_error);
    return result;
  }
  if (!WriteAll(temporary_file, kDefaultRuntimeConfig, &result.error)) {
    (void)close(temporary_file);
    discard_temporary();
    return result;
  }
  if (fsync(temporary_file) != 0) {
    const int operation_error = errno;
    (void)close(temporary_file);
    discard_temporary();
    result.error = ErrorMessage("cannot synchronize first-run configuration",
                                operation_error);
    return result;
  }
  if (close(temporary_file) != 0) {
    const int operation_error = errno;
    discard_temporary();
    result.error =
        ErrorMessage("cannot close first-run configuration", operation_error);
    return result;
  }

  if (link(temporary_path.data(), config_file.c_str()) != 0) {
    const int publish_error = errno;
    discard_temporary();
    if (publish_error == EEXIST) {
      bool raced_entry_exists = false;
      if (!InspectExistingConfig(config_file, &raced_entry_exists,
                                 &result.error)) {
        return result;
      }
      if (!raced_entry_exists) {
        result.error = "runtime configuration disappeared during creation";
      }
      return result;
    }
    result.error =
        ErrorMessage("cannot publish first-run configuration", publish_error);
    return result;
  }
  result.status = RuntimeConfigBootstrapStatus::kCreated;
  if (unlink(temporary_path.data()) != 0) {
    result.error = ErrorMessage(
        "configuration was created but its temporary link cannot be removed",
        errno);
  }
  return result;
}

}  // namespace runtime
}  // namespace mocktail
