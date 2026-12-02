#!/usr/bin/env bash
# needs-newer-qt.sh <rootfs> <file or dir>...
# Exit 0 and print the version when a file needs a newer Qt symbol version
# (Qt_6.N) than the rootfs's own libQt6Core.so.6 has, exit 1 when everything
# fits. Arch Linux ARM's KDE Gear runs ahead of the Frame's Qt (Qt 6.11 when
# the base had 6.8, Qt 6.12 now that it has 6.10): such a package will not
# start, so it is skipped and built here instead.
set -uo pipefail
R="${1:?rootfs}"; shift
have="$(strings "$R/usr/lib/libQt6Core.so.6" 2>/dev/null | grep -oE '^Qt_6\.[0-9]+$' | sort -V | tail -1)"
[[ -n "$have" ]] || { echo "no Qt version found in $R/usr/lib/libQt6Core.so.6"; exit 0; }
need="$(for f in "$@"; do
  if [[ -d "$f" ]]; then find "$f" -type f \( -name '*.so*' -o -perm -111 \) -exec strings {} + 2>/dev/null
  else strings "$f" 2>/dev/null; fi
done | grep -oE 'Qt_6\.[0-9]+' | sort -uV | tail -1)"
[[ -n "$need" ]] || exit 1
if [[ "$(printf '%s\n' "$have" "$need" | sort -V | tail -1)" != "$have" ]]; then
  echo "$need (the rootfs has $have)"
  exit 0
fi
exit 1
