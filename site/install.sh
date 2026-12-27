#!/usr/bin/env bash
# Copyright 2026 CoderDayton
# SPDX-License-Identifier: Apache-2.0
#
# Installs Nightcap the way that fits this Linux:
#   curl -fsSL https://coderdayton.github.io/nightcap/install.sh | bash
# Options go after `bash -s --`. Run it again to update.
set -euo pipefail

repo=CoderDayton/nightcap
app_id=io.github.CoderDayton.nightcap
flatpakref=https://coderdayton.github.io/nightcap/nightcap.flatpakref
releases=${NIGHTCAP_INSTALL_RELEASES:-https://github.com/$repo/releases}
os_release=${NIGHTCAP_INSTALL_OS_RELEASE:-/etc/os-release}
appimage=${NIGHTCAP_INSTALL_APPIMAGE:-$HOME/Applications/Nightcap.AppImage}
link=$HOME/.local/bin/nightcap
# Signs each release's tag and SHA256SUMS; packaging/release/nightcap-release.pub.
source_url=${NIGHTCAP_INSTALL_SOURCE:-https://github.com/$repo.git}
release_key='-----BEGIN PUBLIC KEY-----
MCowBQYDK2VwAyEAI6sZs5m5nWNIcpudvwF+qkfDfByxFgTQA2jhDuvHiz8=
-----END PUBLIC KEY-----'

usage() {
  cat <<EOF
usage: install.sh [--method NAME] [--version X.Y.Z] [--yes] [--dry-run]
       install.sh --uninstall [--purge] [--yes]

  --method NAME   skip the question: appimage, flatpak, aur-bin, aur-git, deb, rpm,
                  or source (aarch64, which has no release packages)
  --version X.Y.Z install this release instead of the newest
  --yes           take the recommended answer to every question
  --dry-run       print what would run, change nothing
  --uninstall     remove Nightcap; your settings and Roblox stay unless you add --purge
EOF
}

say() { printf '%s\n' "$*"; }
fail() {
  printf 'nightcap install: %s\n' "$*" >&2
  exit 1
}

# Piped through bash, stdin is this script: questions and the commands we run read the terminal.
tty=/dev/null
if [[ -r /dev/tty ]] && { : </dev/tty; } 2>/dev/null; then tty=/dev/tty; fi

run() {
  printf '+ %s\n' "$*"
  ((dry)) || "$@" <"$tty"
}

as_root() {
  if ((EUID == 0)); then run "$@"; else run sudo "$@"; fi
}

# ask QUESTION DEFAULT(y|n): yes or no, with the default on Enter, --yes or no terminal.
ask() {
  local answer=
  if ((yes == 0)) && [[ $tty != /dev/null ]]; then
    printf '%s [%s] ' "$1" "$([[ $2 == y ]] && echo Y/n || echo y/N)" >/dev/tty
    read -r answer </dev/tty || true
  fi
  answer=${answer:-$2}
  [[ ${answer,,} == y* ]]
}

# choose: picks from the numbered `choices`, the first one being the recommended.
choose() {
  local i pick=
  say "How should Nightcap be installed?"
  for i in "${!choices[@]}"; do
    printf '  %d) %s%s\n' $((i + 1)) "$(describe "${choices[i]}")" "$( ((i == 0)) && echo ' (recommended)')"
  done
  if ((yes == 0)) && [[ $tty != /dev/null ]]; then
    printf 'Choose [1]: ' >/dev/tty
    read -r pick </dev/tty || true
  fi
  pick=${pick:-1}
  if ! [[ $pick =~ ^[0-9]+$ ]] || ((pick < 1 || pick > ${#choices[@]})); then fail "no choice $pick"; fi
  method=${choices[pick - 1]}
}

describe() {
  case $1 in
    aur-bin) echo "AUR nightcap-bin: the release build, updated with your AUR helper" ;;
    aur-git) echo "AUR nightcap-git: built here from the newest source" ;;
    deb) echo "Ubuntu package, installed by apt" ;;
    rpm) echo "Fedora package, installed by dnf" ;;
    flatpak) echo "Flatpak: sandboxed, updated by flatpak update" ;;
    appimage) echo "AppImage in ~/Applications: one file, updates itself" ;;
    source) echo "Build from source into ~/.local (takes a while)" ;;
  esac
}

read_os() {
  ID='' ID_LIKE='' VERSION_ID='' UBUNTU_CODENAME='' PRETTY_NAME=''
  # shellcheck disable=SC1090
  [[ -r $os_release ]] && . "$os_release"
  family=" $ID $ID_LIKE "
}

# The ways that fit this system, best first.
detect() {
  # Releases are x86_64 only.
  if [[ $(uname -m) == aarch64 ]]; then
    choices=(source)
    return
  fi
  choices=()
  # SteamOS and Fedora Atomic keep /usr read-only.
  local immutable=0
  [[ $ID == steamos || -e ${NIGHTCAP_INSTALL_OSTREE:-/run/ostree-booted} ]] && immutable=1
  if ((immutable)); then
    :
  elif [[ $family == *" arch "* ]]; then
    choices+=(aur-bin aur-git)
  elif [[ $family == *" fedora "* && $VERSION_ID =~ ^(44|45)$ ]]; then
    choices+=(rpm)
  elif [[ ($ID == ubuntu && ${VERSION_ID%%.*} -ge 26) || $UBUNTU_CODENAME == resolute ]]; then
    choices+=(deb)
  fi
  command -v flatpak >/dev/null && choices+=(flatpak)
  [[ $ID == nixos ]] || choices+=(appimage)
  ((${#choices[@]})) || fail "nothing here fits ${PRETTY_NAME:-this system}; install Flatpak first"
}

latest_version() {
  local url
  url=$(curl -fsSLI -o /dev/null -w '%{url_effective}' "$releases/latest") || fail "cannot reach GitHub"
  [[ $url =~ /tag/v([0-9]+\.[0-9]+\.[0-9]+)$ ]] || fail "no published release at $releases"
  printf '%s' "${BASH_REMATCH[1]}"
}

# fetch ASSET: downloads it into $work and checks it against the signed SHA256SUMS.
fetch() {
  local base=$releases/download/v$version
  if [[ ! -f $work/verified ]]; then
    command -v openssl >/dev/null || fail "openssl is needed to check the download's signature"
    curl -fsSL "$base/SHA256SUMS" -o "$work/SHA256SUMS" || fail "v$version has no SHA256SUMS"
    curl -fsSL "$base/SHA256SUMS.sig" -o "$work/SHA256SUMS.sig" || fail "v$version has no SHA256SUMS.sig"
    printf '%s\n' "${NIGHTCAP_INSTALL_PUBLIC_KEY:-$release_key}" >"$work/release.pub"
    # The tag is signed with the sums, so another release's files cannot pass as this one.
    { printf 'nightcap v%s\n' "$version" && cat "$work/SHA256SUMS"; } >"$work/signed"
    openssl pkeyutl -verify -pubin -inkey "$work/release.pub" -rawin -in "$work/signed" \
      -sigfile "$work/SHA256SUMS.sig" >/dev/null 2>&1 ||
      fail "SHA256SUMS for v$version is not signed by the Nightcap release key; nothing was installed"
    : >"$work/verified"
  fi
  local want
  want=$(awk -v n="$1" '$2 == n || $2 == "*" n { print $1; exit }' "$work/SHA256SUMS")
  [[ -n $want ]] || fail "$1 is not in v$version's SHA256SUMS"
  say "Downloading $1"
  curl -fL --progress-bar "$base/$1" -o "$work/$1" || fail "cannot download $1"
  [[ $(sha256sum "$work/$1" | cut -d' ' -f1) == "$want" ]] || fail "$1 does not match SHA256SUMS"
}

aur() {
  local package=$1 helper
  for helper in paru yay; do
    if command -v $helper >/dev/null; then
      run $helper -S --needed "$package"
      return
    fi
  done
  if ! command -v makepkg >/dev/null || ! command -v git >/dev/null; then fail "the AUR needs git and base-devel"; fi
  run git clone --depth 1 "https://aur.archlinux.org/$package.git" "$work/$package"
  run env -C "$work/$package" makepkg -si --needed
}

# The build packages listed in the README.
build_dependencies() {
  if [[ $family == *" arch "* ]]; then
    ask "Install the build packages with pacman?" y || return 0
    as_root pacman -S --needed --noconfirm base-devel cmake git ninja pkgconf lld sdl3 sdl3_ttf \
      curl openssl nlohmann-json libyaml libpng libelf minizip capstone gtk4 libadwaita libsecret \
      webkitgtk-6.0 libutf8proc fontconfig libglvnd libplacebo ffmpeg vulkan-headers vulkan-icd-loader zlib
  elif [[ $family == *" fedora "* ]]; then
    ask "Install the build packages with dnf?" y || return 0
    as_root dnf install -y gcc-c++ cmake git ninja-build pkgconf-pkg-config lld SDL3-devel \
      SDL3_ttf-devel libcurl-devel openssl-devel nlohmann-json-devel libyaml-devel libpng-devel \
      elfutils-libelf-devel minizip-ng-compat-devel capstone-devel gtk4-devel libadwaita-devel \
      webkitgtk6.0-devel libsecret-devel utf8proc-devel fontconfig-devel libglvnd-devel \
      vulkan-headers vulkan-loader-devel libplacebo-devel ffmpeg-free-devel zlib-ng-compat-devel
  elif [[ ($ID == ubuntu && ${VERSION_ID%%.*} -ge 26) || $UBUNTU_CODENAME == resolute ]]; then
    ask "Install the build packages with apt?" y || return 0
    as_root apt-get update
    as_root apt-get install -y build-essential cmake git ninja-build pkg-config lld libsdl3-dev \
      libsdl3-ttf-dev libcurl4-openssl-dev libssl-dev nlohmann-json3-dev libyaml-dev libpng-dev \
      libelf-dev libminizip-dev libcapstone-dev libgtk-4-dev libadwaita-1-dev libwebkitgtk-6.0-dev \
      libsecret-1-dev libutf8proc-dev libfontconfig1-dev libegl-dev libvulkan-dev libplacebo-dev \
      libavcodec-dev zlib1g-dev
  else
    say "Install the build packages under Building in the README first if the build stops."
  fi
}

# A compile job needs about 2 GiB; small ARM boards run out before they run out of cores.
jobs() {
  local cores memory
  cores=$(nproc)
  memory=$(awk '/^MemTotal:/ { print int($2 / 2097152) }' /proc/meminfo)
  ((memory > 0)) || memory=1
  echo $((cores < memory ? cores : memory))
}

build_from_source() {
  local src=$cache/nightcap-install/source tool
  build_dependencies
  if ((dry == 0)); then
    for tool in git cmake ninja; do
      command -v $tool >/dev/null || fail "$tool is needed to build"
    done
  fi
  say "Building the v$version tag from GitHub; the release signature covers packages, not source."
  run rm -rf "${src:?}"
  run git clone --depth 1 --branch "v$version" --recurse-submodules --shallow-submodules "$source_url" "$src"
  run cmake -S "$src" -B "$src/build" -G Ninja -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=OFF
  run cmake --build "$src/build" -j "$(jobs)"
  run cmake --install "$src/build" --prefix "$HOME/.local"
  run mkdir -p "${manifest%/*}"
  run cp "$src/build/install_manifest.txt" "$manifest"
  run rm -rf "${src:?}"
}

install_method() {
  case $method in
    appimage)
      fetch Nightcap-x86_64.AppImage
      run mkdir -p "${appimage%/*}" "${link%/*}"
      run install -m 0755 "$work/Nightcap-x86_64.AppImage" "$appimage"
      run ln -sfn "$appimage" "$link"
      ;;
    flatpak) run flatpak install --user --noninteractive --or-update --from "$flatpakref" ;;
    aur-bin | aur-git) aur "nightcap-${method#aur-}" ;;
    deb)
      fetch "nightcap_${version}_amd64.deb"
      as_root apt-get install -y "$work/nightcap_${version}_amd64.deb"
      ;;
    rpm)
      fetch "nightcap-$version-1.fc$VERSION_ID.x86_64.rpm"
      as_root dnf install -y "$work/nightcap-$version-1.fc$VERSION_ID.x86_64.rpm"
      ;;
    source) build_from_source ;;
    *) fail "unknown method '$method' (see --help)" ;;
  esac
}

# The AppImage asks about its own menu entry on first start; packages already have one.
set_up_links() {
  [[ $method == appimage ]] && return 0
  command -v xdg-mime >/dev/null || return 0
  ask "Open Roblox's Play buttons on the website with Nightcap?" y || return 0
  run xdg-mime default "$app_id.desktop" x-scheme-handler/roblox-player x-scheme-handler/roblox ||
    say "That didn't take; pick Nightcap for Roblox links in your desktop's default apps."
}

uninstall() {
  local found=0 entry=$data/applications/$app_id.desktop
  if [[ -e $appimage || -L $link ]]; then
    found=1
    run rm -f "$appimage" "$link"
  fi
  if [[ -f $manifest ]]; then
    found=1
    local file
    while IFS= read -r file || [[ -n $file ]]; do
      [[ $file == "$HOME/.local/"* && $file != *..* ]] && run rm -f "$file"
    done <"$manifest"
    run rm -f "$manifest"
  fi
  # Only the entry the AppImage wrote; a source install uses the same name.
  if grep -qx 'X-Nightcap-AppImage=true' "$entry" 2>/dev/null; then
    run rm -f "$entry"
  fi
  if command -v flatpak >/dev/null && flatpak info --user "$app_id" >/dev/null 2>&1; then
    found=1
    run flatpak uninstall --user --noninteractive "$app_id"
  fi
  local package
  for package in nightcap nightcap-bin nightcap-git; do
    if command -v pacman >/dev/null && pacman -Qq "$package" >/dev/null 2>&1; then
      found=1
      as_root pacman -R --noconfirm "$package"
    fi
  done
  if command -v dpkg-query >/dev/null && dpkg-query -W nightcap >/dev/null 2>&1; then
    found=1
    as_root apt-get remove -y nightcap
  elif command -v rpm >/dev/null && rpm -q nightcap >/dev/null 2>&1; then
    found=1
    as_root dnf remove -y nightcap
  fi
  ((found)) || say "No Nightcap install found."
  # Nightcap keeps upstream Mocktail's folder names, so both apps share them.
  if ((purge)) && ask "Delete settings, logs and downloaded Roblox (shared with Mocktail)?" y; then
    run rm -rf "$config/mocktail" "$data/mocktail" "$state/mocktail" "$cache/mocktail" "$HOME/.var/app/$app_id"
  fi
}

main() {
  method='' version='' yes=0 dry=0 action=install purge=0
  while (($#)); do
    case $1 in
      --method) method=${2:-} && shift ;;
      --version) version=${2:-} && shift ;;
      --yes | -y) yes=1 ;;
      --dry-run) dry=1 ;;
      --uninstall) action=uninstall ;;
      --purge) purge=1 ;;
      -h | --help) usage && return 0 ;;
      *) usage >&2 && fail "unknown option $1" ;;
    esac
    shift
  done
  config=${XDG_CONFIG_HOME:-$HOME/.config} data=${XDG_DATA_HOME:-$HOME/.local/share}
  state=${XDG_STATE_HOME:-$HOME/.local/state} cache=${XDG_CACHE_HOME:-$HOME/.cache}
  manifest=$data/nightcap-install/manifest.txt
  if [[ $action == uninstall ]]; then
    uninstall
    return
  fi

  [[ $(uname -m) =~ ^(x86_64|aarch64)$ ]] || fail "Nightcap runs on x86_64 and aarch64"
  command -v curl >/dev/null || fail "curl is needed"
  read_os
  detect
  if [[ -n $method ]]; then
    [[ " ${choices[*]} " == *" $method "* ]] || fail "$method does not fit ${PRETTY_NAME:-this system} (fits: ${choices[*]})"
  fi
  [[ -n $version ]] || version=$(latest_version)
  [[ $version =~ ^[0-9]+\.[0-9]+\.[0-9]+$ ]] || fail "version '$version' is not X.Y.Z"
  say "Nightcap $version for ${PRETTY_NAME:-Linux}"
  [[ -n $method ]] || choose

  work=$(mktemp -d)
  trap 'rm -rf "$work"' EXIT
  install_method
  set_up_links
  local command=
  [[ $method == appimage ]] && command=", or run nightcap"
  [[ $method == source ]] && command=", or run mocktail (~/.local/bin must be in your PATH)"
  say "Nightcap is installed. Start it from your app menu$command."
}

# Everything is in functions, so a download cut off half way runs nothing.
main "$@"
