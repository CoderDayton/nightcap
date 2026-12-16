#!/usr/bin/env bash
# Replaces third_party/quickjs-ng with a QuickJS-ng release's amalgamation.
set -euo pipefail

readonly TAG="${1:?usage: scripts/update_quickjs.sh <tag, e.g. v0.18.0>}"
[[ "${TAG}" =~ ^v[0-9]+\.[0-9]+\.[0-9]+$ ]] || {
  printf 'update_quickjs: %s is not a release tag like v0.18.0\n' "${TAG}" >&2
  exit 1
}
readonly ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
readonly DEST="${ROOT}/third_party/quickjs-ng"
readonly BASE="https://github.com/quickjs-ng/quickjs"
WORK="$(mktemp -d)"
readonly WORK
trap 'rm -rf -- "${WORK}"' EXIT

curl -fsSL --proto '=https' -o "${WORK}/amalgam.zip" \
  "${BASE}/releases/download/${TAG}/quickjs-amalgam.zip"
curl -fsSL --proto '=https' -o "${WORK}/LICENSE" \
  "https://raw.githubusercontent.com/quickjs-ng/quickjs/${TAG}/LICENSE"
mkdir "${WORK}/out"
unzip -q "${WORK}/amalgam.zip" quickjs-amalgam.c quickjs.h -d "${WORK}/out"
grep -q '#ifdef QJS_BUILD_LIBC' "${WORK}/out/quickjs-amalgam.c" || {
  printf 'update_quickjs: %s no longer gates quickjs-libc behind QJS_BUILD_LIBC\n' \
    "${TAG}" >&2
  exit 1
}
zip_sha="$(sha256sum "${WORK}/amalgam.zip" | cut -d' ' -f1)"

mkdir -p "${DEST}"
cp "${WORK}/out/quickjs-amalgam.c" "${WORK}/out/quickjs.h" "${WORK}/LICENSE" \
  "${DEST}/"
(cd "${DEST}" && sha256sum LICENSE quickjs-amalgam.c quickjs.h > SHA256SUMS)
cat > "${DEST}/SOURCE" <<EOF
QuickJS-ng ${TAG}, MIT (see LICENSE).

quickjs-amalgam.c and quickjs.h come unchanged from the release asset
${BASE}/releases/download/${TAG}/quickjs-amalgam.zip
sha256 ${zip_sha}

LICENSE comes from the ${TAG} tag. Update with scripts/update_quickjs.sh <tag>.
EOF
printf 'QuickJS-ng %s vendored in %s\n' "${TAG}" "${DEST}"
