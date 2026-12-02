#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
#
# Release gate.
#   check_release_tag.sh --version       prints the CMake project VERSION
#   check_release_tag.sh <tag> <main>    fails unless <tag> is v<VERSION> and
#                                        HEAD is already on <main>
# Pitfall: a mismatched tag makes the self-updater re-offer that release forever.

set -Eeuo pipefail

root="$(git rev-parse --show-toplevel)"
version="$(sed -nE '/^project\(/,/\)/s/^[[:space:]]+VERSION[[:space:]]+([0-9]+\.[0-9]+\.[0-9]+)[[:space:]]*$/\1/p' \
  "${root}/CMakeLists.txt")"
if [[ ! "${version}" =~ ^[0-9]+\.[0-9]+\.[0-9]+$ ]]; then
  echo "::error::no project VERSION in CMakeLists.txt" >&2
  exit 1
fi

if [[ "${1:-}" == --version ]]; then
  printf '%s\n' "${version}"
  exit 0
fi

tag="${1:?usage: check_release_tag.sh <tag> <main-ref>}"
main_ref="${2:?usage: check_release_tag.sh <tag> <main-ref>}"

if [[ "${tag}" != "v${version}" ]]; then
  echo "::error::tag ${tag} does not match CMakeLists.txt VERSION ${version}" >&2
  exit 1
fi
if ! git merge-base --is-ancestor HEAD "${main_ref}"; then
  echo "::error::${tag} points at a commit that is not on ${main_ref}" >&2
  exit 1
fi
