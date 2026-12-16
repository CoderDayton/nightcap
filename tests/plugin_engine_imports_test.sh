#!/usr/bin/env bash
# Fails if the plugin engine calls anything that reaches files, the network,
# other processes or the environment. Plugins get those only through the broker.
set -euo pipefail

readonly NM="${1:?nm is required}"
readonly ARCHIVE="${2:?the engine archive is required}"

imports="$("${NM}" -u --format=just-symbols "${ARCHIVE}" | sed 's/@.*//' | sort -u)"
[[ -n "${imports}" ]] || {
  printf 'plugin engine imports test: %s imports nothing; wrong file?\n' "${ARCHIVE}" >&2
  exit 1
}

readonly FORBIDDEN='^(open|open64|openat|openat64|creat|fopen|fopen64|freopen|fdopen|read|pread|write|pwrite|readv|writev|close|stat|lstat|fstat|access|mkdir|rmdir|unlink|unlinkat|rename|opendir|readdir|chdir|realpath|socket|connect|bind|listen|accept|send|sendto|recv|recvfrom|getaddrinfo|gethostbyname|fork|vfork|clone|execve|execv|execvp|execl|execlp|posix_spawn|posix_spawnp|system|popen|kill|dlopen|dlsym|getenv|secure_getenv|setenv|putenv|mmap|mprotect|ioctl|syscall|ptrace)$'

found="$(grep -E "${FORBIDDEN}" <<<"${imports}" || true)"
if [[ -n "${found}" ]]; then
  printf 'plugin engine imports test: %s calls:\n%s\n' "${ARCHIVE}" "${found}" >&2
  exit 1
fi
printf 'plugin engine imports test passed (%s imports checked)\n' \
  "$(wc -l <<<"${imports}")"
