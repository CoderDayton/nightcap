#!/usr/bin/env bash
# Adds mirror archives to each catalog entry that has none, once the mirror
# publishes that Roblox build. An entry is written only after its APKs pass
# the same checks the updater makes: every signer is trusted, the entry's
# certificate is among them, and libroblox.so has the entry's Build ID.
#
# Usage: add_mirror_archives.sh CATALOG TRUST WORK_DIR
# Needs gh, jq, unzip, readelf, sha256sum and apksigner on PATH.

set -Eeuo pipefail
umask 077

CATALOG="${1:?catalog path is required}"
TRUST="${2:?signing trust manifest is required}"
WORK="${3:?work directory is required}"
REPO="${NIGHTCAP_MIRROR_REPO:-Roblox-DeployHistory-Updates/android-runner}"

Fail() {
  echo "add_mirror_archives: $*" >&2
  exit 1
}

# Every signer digest of an APK except the Source Stamp, one per line.
SignerDigests() {
  apksigner verify --print-certs "$1" 2>/dev/null |
    grep -v '^Source Stamp' |
    sed -n 's/.*certificate SHA-256 digest: \([0-9a-f]\{64\}\)$/\1/p' |
    sort -u
}

CheckSigners() {
  local -r apk="$1" certificate="$2"
  local digests
  digests="$(SignerDigests "${apk}")" || digests=""
  [[ -n "${digests}" ]] || Fail "${apk##*/} has no valid signature"
  local digest
  while read -r digest; do
    jq -e --arg d "${digest}" '.trusted_sha256 | index($d)' "${TRUST}" \
      >/dev/null || Fail "${apk##*/} is signed by untrusted ${digest}"
  done <<<"${digests}"
  grep -qx "${certificate}" <<<"${digests}" ||
    Fail "${apk##*/} is not signed by ${certificate}"
}

Archive() {
  local -r filename="$1" asset="$2" path="$3" code="$4"
  jq -n --arg filename "${filename}" \
    --arg url "https://github.com/${REPO}/releases/download/${code}/${asset}" \
    --arg sha256 "$(sha256sum "${path}" | cut -d' ' -f1)" \
    --argjson size "$(stat -c %s "${path}")" \
    '{filename: $filename, url: $url, sha256: $sha256, size: $size}'
}

mkdir -p "${WORK}"
listed="$(jq -r '.profiles[] | select(has("archives") | not)
  | [.version_code, (.abi // "x86_64"), (.elf_build_id | ascii_downcase),
     .signing_certificates_sha256[0]] | map(tostring) | join(" ")' \
  "${CATALOG}")" || Fail "cannot read ${CATALOG}"
pending=()
[[ -z "${listed}" ]] || mapfile -t pending <<<"${listed}"

updated="$(cat "${CATALOG}")"
for line in "${pending[@]}"; do
  read -r code abi build_id certificate <<<"${line}"
  split_abi="${abi//-/_}"
  base="com.roblox.client-${code}.apk"
  split="com.roblox.client-config.${split_abi}-${code}.apk"
  if ! gh release view "${code}" --repo "${REPO}" --json tagName >/dev/null 2>&1
  then
    echo "${code} ${abi}: not mirrored yet"
    continue
  fi
  directory="${WORK}/${code}-${abi}"
  mkdir -p "${directory}"
  gh release download "${code}" --repo "${REPO}" --clobber \
    -p "${base}" -p "${split}" -D "${directory}" ||
    Fail "${code} ${abi}: cannot download ${base} and ${split}"
  for apk in "${base}" "${split}"; do
    [[ -f "${directory}/${apk}" ]] || Fail "${code} ${abi}: mirror lacks ${apk}"
    CheckSigners "${directory}/${apk}" "${certificate}"
  done
  unzip -p "${directory}/${split}" "lib/${abi}/libroblox.so" \
    >"${directory}/libroblox.so" ||
    Fail "${code} ${abi}: ${split} has no lib/${abi}/libroblox.so"
  found="$(readelf -n "${directory}/libroblox.so" |
    sed -n 's/.*Build ID: \([0-9a-f]*\).*/\1/p' | head -1)" || found=""
  [[ "${found}" == "${build_id}" ]] ||
    Fail "${code} ${abi}: libroblox.so is ${found:-unnamed}, not ${build_id}"
  archives="$(jq -s . \
    <(Archive base.apk "${base}" "${directory}/${base}" "${code}") \
    <(Archive "split_config.${split_abi}.apk" "${split}" \
       "${directory}/${split}" "${code}"))"
  updated="$(jq --argjson code "${code}" --arg abi "${abi}" \
    --argjson archives "${archives}" '
    # Before "reason", which every entry keeps last.
    .profiles |= map(if .version_code == $code and (.abi // "x86_64") == $abi
                     then del(.reason) + {archives: $archives}
                          + (if has("reason") then {reason} else {} end)
                     else . end)
  ' <<<"${updated}")"
  echo "${code} ${abi}: added ${base} and ${split}"
done

if [[ "${updated}" != "$(cat "${CATALOG}")" ]]; then
  printf '%s\n' "${updated}" >"${CATALOG}.tmp"
  mv -f "${CATALOG}.tmp" "${CATALOG}"
fi
