#!/usr/bin/env bash
# Copyright 2026 Mocktail Project Authors
# Licensed under the Apache License, Version 2.0.

set -Eeuo pipefail

trust="${1:?trust manifest is required}"
catalog="${2:?compatibility catalog is required}"
jq -e '.schema_version == 1 and .package == "com.roblox.client" and
       (.trusted_sha256 | type == "array" and length > 0) and
       all(.trusted_sha256[]; test("^[0-9a-f]{64}$"))' "${trust}" >/dev/null

# Every listed build records the certificate it is signed with, and that
# certificate is trusted; a rotated key fails here instead of on users' installs.
untrusted="$(jq -r --slurpfile trust "${trust}" '
  ($trust[0].trusted_sha256 | map(ascii_downcase)) as $trusted
  | .profiles[]
  | select((.signing_certificates_sha256 | type) != "array"
           or (.signing_certificates_sha256 | length) == 0
           or any(.signing_certificates_sha256[];
                  (ascii_downcase | IN($trusted[])) | not))
  | "\(.version_name) (\(.abi // "x86_64"))"' "${catalog}")"
if [[ -n "${untrusted}" ]]; then
  echo "builds without a trusted signing certificate:" >&2
  echo "${untrusted}" >&2
  exit 1
fi

echo "Roblox signing trust checks passed"
