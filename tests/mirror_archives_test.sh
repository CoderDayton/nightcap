#!/usr/bin/env bash
# Runs scripts/add_mirror_archives.sh against a fake mirror: gh serves
# releases from a directory, and apksigner prints the signers a case sets.

set -Eeuo pipefail
umask 077

SCRIPT="${1:?add_mirror_archives.sh is required}"
TEMP="$(mktemp -d)"
trap 'rm -rf -- "${TEMP}"' EXIT

TRUSTED_OLD="$(printf 'a%.0s' {1..64})"
TRUSTED_NEW="$(printf 'b%.0s' {1..64})"
UNTRUSTED="$(printf 'c%.0s' {1..64})"

mkdir -p "${TEMP}/bin" "${TEMP}/mirror/400" "${TEMP}/apk/lib/x86_64"
cat >"${TEMP}/bin/gh" <<'EOF'
#!/usr/bin/env bash
[[ "$1 $2" == "release view" ]] && { [[ -d "${FAKE_MIRROR}/$3" ]]; exit; }
[[ "$1 $2" == "release download" ]] || exit 2
code="$3"; shift 3; patterns=(); destination=
while (( $# )); do
  case "$1" in
    -p) patterns+=("$2"); shift 2 ;;
    -D) destination="$2"; shift 2 ;;
    *) shift ;;
  esac
done
for pattern in "${patterns[@]}"; do
  cp "${FAKE_MIRROR}/${code}/${pattern}" "${destination}/" || exit 1
done
EOF
cat >"${TEMP}/bin/apksigner" <<'EOF'
#!/usr/bin/env bash
for digest in ${FAKE_SIGNERS}; do
  echo "V3.0 Signer: (minSdkVersion=24) certificate SHA-256 digest: ${digest}"
done
echo "Source Stamp Signer: certificate SHA-256 digest: $(printf 'd%.0s' {1..64})"
EOF
chmod 0700 "${TEMP}/bin/gh" "${TEMP}/bin/apksigner"

echo 'int nightcap_fixture(void) { return 1; }' >"${TEMP}/fixture.c"
cc -shared -fPIC -Wl,--build-id=sha1 -o "${TEMP}/apk/lib/x86_64/libroblox.so" \
  "${TEMP}/fixture.c"
BUILD_ID="$(readelf -n "${TEMP}/apk/lib/x86_64/libroblox.so" |
  sed -n 's/.*Build ID: \([0-9a-f]*\).*/\1/p')"
(cd "${TEMP}/apk" &&
  zip -q "${TEMP}/mirror/400/com.roblox.client-config.x86_64-400.apk" \
    lib/x86_64/libroblox.so)
echo base >"${TEMP}/base.txt"
zip -qj "${TEMP}/mirror/400/com.roblox.client-400.apk" "${TEMP}/base.txt"

jq -n --arg old "${TRUSTED_OLD}" --arg new "${TRUSTED_NEW}" \
  '{schema_version: 1, package: "com.roblox.client",
    trusted_sha256: [$new, $old]}' >"${TEMP}/trust.json"

Catalog() {
  jq -n --arg build "$1" --arg cert "${TRUSTED_OLD}" '{schema_version: 1,
    profiles: [
      {version_name: "2.400.0", version_code: 400, abi: "x86_64",
       elf_build_id: $build, signing_certificates_sha256: [$cert]},
      {version_name: "2.500.0", version_code: 500, abi: "x86_64",
       elf_build_id: "\("e" * 40)", signing_certificates_sha256: [$cert]},
      {version_name: "2.300.0", version_code: 300, abi: "x86_64",
       elf_build_id: "\("f" * 40)", signing_certificates_sha256: [$cert],
       archives: []}]}' >"${TEMP}/catalog.json"
  cp "${TEMP}/catalog.json" "${TEMP}/original.json"
}

Run() {
  PATH="${TEMP}/bin:${PATH}" FAKE_MIRROR="${TEMP}/mirror" \
    FAKE_SIGNERS="$1" bash "${SCRIPT}" "${TEMP}/catalog.json" \
    "${TEMP}/trust.json" "${TEMP}/work" >"${TEMP}/out" 2>&1
}

ExpectRejected() {
  if Run "$1"; then
    echo "accepted: $2" >&2
    exit 1
  fi
  cmp -s "${TEMP}/catalog.json" "${TEMP}/original.json" ||
    { echo "catalog changed: $2" >&2; exit 1; }
  grep -Fq "$3" "${TEMP}/out" || { cat "${TEMP}/out" >&2; exit 1; }
}

# A mirrored build gets both archives; the rest of the catalog is untouched.
Catalog "${BUILD_ID}"
Run "${TRUSTED_OLD} ${TRUSTED_NEW}" || { cat "${TEMP}/out" >&2; exit 1; }
split="${TEMP}/mirror/400/com.roblox.client-config.x86_64-400.apk"
jq -e --arg sha "$(sha256sum "${split}" | cut -d' ' -f1)" \
  --argjson size "$(stat -c %s "${split}")" '
  .profiles[0].archives | length == 2 and
  .[0].filename == "base.apk" and
  .[0].url == "https://github.com/Roblox-DeployHistory-Updates/android-runner/releases/download/400/com.roblox.client-400.apk" and
  .[1].filename == "split_config.x86_64.apk" and
  .[1].sha256 == $sha and .[1].size == $size
' "${TEMP}/catalog.json" >/dev/null || { cat "${TEMP}/catalog.json" >&2; exit 1; }
[[ "$(jq -S 'del(.profiles[0].archives)' "${TEMP}/catalog.json")" == \
   "$(jq -S . "${TEMP}/original.json")" ]]
grep -Fq "500 x86_64: not mirrored yet" "${TEMP}/out"

Catalog "$(printf '0%.0s' {1..40})"
ExpectRejected "${TRUSTED_OLD}" "another Build ID" "libroblox.so is ${BUILD_ID}"

Catalog "${BUILD_ID}"
ExpectRejected "${TRUSTED_OLD} ${UNTRUSTED}" "an untrusted signer" \
  "signed by untrusted ${UNTRUSTED}"
ExpectRejected "${TRUSTED_NEW}" "a missing catalog certificate" \
  "is not signed by ${TRUSTED_OLD}"
ExpectRejected "" "no signer" "has no valid signature"

echo "mirror archive checks passed"
