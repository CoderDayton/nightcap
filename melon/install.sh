#!/bin/sh
# Install Melon for the current user: ~/.local/bin/melon + icon.
# Melon drives an existing Nightcap/Mocktail backend (`mocktail` on PATH
# by default); set "backend" in the config file to point elsewhere.
set -eu

PREFIX="${PREFIX:-$HOME/.local}"
SRC_DIR="$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)"

mkdir -p "$PREFIX/bin" \
         "$PREFIX/share/icons/hicolor/scalable/apps"

cp "$SRC_DIR/melon.py" "$PREFIX/bin/melon"
chmod +x "$PREFIX/bin/melon"

if [ -f "$SRC_DIR/melon.svg" ]; then
    cp "$SRC_DIR/melon.svg" "$PREFIX/share/icons/hicolor/scalable/apps/melon.svg"
fi

# Create the config file on first install (never overwrites your edits).
"$PREFIX/bin/melon" init || true
"$PREFIX/bin/melon" install-handler || true

echo "Installed: $PREFIX/bin/melon"
echo "Config:    $("$PREFIX/bin/melon" config)"
echo "Run:       melon            # opens Roblox"
echo "Check:     melon doctor"
