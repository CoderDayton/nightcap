#!/usr/bin/env bash
# Runs site/install.sh against a fake release signed with a throwaway key.
set -euo pipefail

root=$(cd "${1:-$(dirname "$0")/..}" && pwd)
script=$root/site/install.sh
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

fail() {
  echo "FAIL: $*" >&2
  exit 1
}

bash -n "$script"
# The key in the script has to be the one releases are signed with.
grep -Fq "$(sed -n 2p "$root/packaging/release/nightcap-release.pub")" "$script" ||
  fail "install.sh does not carry the release key"

openssl genpkey -algorithm ed25519 -out "$tmp/key" 2>/dev/null
openssl pkey -in "$tmp/key" -pubout -out "$tmp/pub" 2>/dev/null

dir=$tmp/releases/download/v1.2.3
mkdir -p "$dir" "$tmp/bin"
printf '#!/bin/sh\n' >"$dir/Nightcap-x86_64.AppImage"
printf 'ID=debian\nPRETTY_NAME=Test\n' >"$tmp/os-release"
# Keeps the host's flatpak and architecture out of the run.
# shellcheck disable=SC2016
printf '#!/bin/sh\necho "${FAKE_ARCH:-x86_64}"\n' >"$tmp/bin/uname"
printf '#!/bin/sh\nexit 1\n' >"$tmp/bin/flatpak"
chmod +x "$tmp/bin/uname" "$tmp/bin/flatpak"

# sign TAG: writes the sums and their signature the way release.yml does.
sign() {
  (cd "$dir" && sha256sum Nightcap-x86_64.AppImage >SHA256SUMS)
  { printf 'nightcap %s\n' "$1" && cat "$dir/SHA256SUMS"; } >"$tmp/signed"
  openssl pkeyutl -sign -inkey "$tmp/key" -rawin -in "$tmp/signed" -out "$dir/SHA256SUMS.sig"
}

install_it() {
  rm -rf "${tmp:?}/home"
  mkdir -p "$tmp/home"
  env -u XDG_CONFIG_HOME -u XDG_DATA_HOME -u XDG_STATE_HOME -u XDG_CACHE_HOME \
    HOME="$tmp/home" PATH="$tmp/bin:$PATH" \
    NIGHTCAP_INSTALL_RELEASES="file://$tmp/releases" NIGHTCAP_INSTALL_PUBLIC_KEY="$(cat "$tmp/pub")" \
    NIGHTCAP_INSTALL_OS_RELEASE="$tmp/os-release" NIGHTCAP_INSTALL_OSTREE="$tmp/none" \
    bash "$script" --yes --version 1.2.3 --method appimage "$@" >"$tmp/out" 2>&1
}

installed=$tmp/home/Applications/Nightcap.AppImage

sign v1.2.3
install_it || fail "a signed release did not install: $(cat "$tmp/out")"
[[ -x $installed && -L $tmp/home/.local/bin/nightcap ]] || fail "AppImage or link missing"

mkdir -p "$tmp/home/.config/mocktail"
env -u XDG_CONFIG_HOME -u XDG_DATA_HOME HOME="$tmp/home" PATH="$tmp/bin:$PATH" \
  bash "$script" --uninstall --yes >"$tmp/out" 2>&1 || fail "uninstall failed: $(cat "$tmp/out")"
[[ ! -e $installed && -d $tmp/home/.config/mocktail ]] || fail "uninstall kept the app or lost the settings"

echo changed >>"$dir/Nightcap-x86_64.AppImage"
install_it && fail "a file that does not match the sums installed"
[[ ! -e $installed ]] || fail "a bad file was left installed"

sign v1.2.2
install_it && fail "another release's signature was accepted"
grep -q 'not signed by the Nightcap release key' "$tmp/out" || fail "wrong error: $(cat "$tmp/out")"

sign v1.2.3
install_it --method deb && fail "a .deb was accepted on a system it does not fit"

# ARM has no release packages: it builds the release tag, and only that is offered.
FAKE_ARCH=aarch64 install_it --method source --dry-run || fail "no source build on aarch64: $(cat "$tmp/out")"
grep -q 'git clone --depth 1 --branch v1.2.3' "$tmp/out" || fail "source build does not clone the tag"
FAKE_ARCH=aarch64 install_it --dry-run && fail "an x86_64 package was accepted on aarch64"
install_it --method source && fail "source was offered where packages exist"

echo "install script: ok"
