#!/usr/bin/env bash
# needs-newer-glibc.sh <rootfs> <file or dir>...
# Exit 0 and print the version when a file needs a newer glibc symbol version
# than the rootfs's own libc.so.6 has (a build linked on the wrong system),
# exit 1 when everything fits. Builds made inside the rootfs must fit it,
# whatever glibc the base ships (2.39 up to SteamOS 0.4.5, 2.43 in 0.5.11).
set -uo pipefail
R="${1:?rootfs}"; shift
have="$(strings "$R/usr/lib/libc.so.6" 2>/dev/null | grep -oE '^GLIBC_2\.[0-9]+$' | sort -V | tail -1)"
[[ -n "$have" ]] || { echo "no glibc version found in $R/usr/lib/libc.so.6"; exit 0; }
need="$(for f in "$@"; do
  if [[ -d "$f" ]]; then find "$f" -type f -exec strings {} + 2>/dev/null; else strings "$f" 2>/dev/null; fi
done | grep -oE 'GLIBC_2\.[0-9]+' | sort -uV | tail -1)"
[[ -n "$need" ]] || exit 1
if [[ "$(printf '%s\n' "$have" "$need" | sort -V | tail -1)" != "$have" ]]; then
  echo "$need (the rootfs has $have)"
  exit 0
fi
exit 1
