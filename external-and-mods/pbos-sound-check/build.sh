#!/usr/bin/env bash
# Build pbos-sound-check inside a SteamOS rootfs (as pbos-platformd/build.sh
# does): the rootfs has g++ and the SDL3 and SDL3_ttf headers.
#
# Usage: build.sh <rootfs> <output binary>
set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
R="$(cd "${1:?rootfs}" && pwd)"
OUT="${2:?output binary}"

command -v bwrap >/dev/null || { echo "bwrap required" >&2; exit 1; }
[[ -x "$R/usr/bin/g++" && -f "$R/usr/include/SDL3/SDL.h" && -f "$R/usr/include/SDL3_ttf/SDL_ttf.h" ]] \
  || { echo "rootfs needs g++ and the SDL3 and SDL3_ttf headers" >&2; exit 1; }

work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT
cp "$HERE"/main.cpp "$work/"
run() {
  # Read-only: the build writes nothing into the rootfs.
  bwrap --ro-bind "$R" / --bind "$work" /build --dev /dev --proc /proc --ro-bind /sys /sys --tmpfs /tmp \
    --unshare-pid --die-with-parent --chdir /build --setenv PATH /usr/bin "$@"
}
run g++ -std=c++20 -O2 -g0 -U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=3 -fstack-protector-strong -Wall -Wextra -Werror -fno-plt -pthread \
  -o pbos-sound-check main.cpp -lSDL3 -lSDL3_ttf
run strip pbos-sound-check
install -D -m0755 "$work/pbos-sound-check" "$OUT"
echo "built $OUT"
