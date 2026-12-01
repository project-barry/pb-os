#!/usr/bin/env bash
# pbos-qamd's tests that run anywhere (no Steam, no root, no network):
# the App Store's Barry apps and its catalog (store_barry_test.cpp), and
# the file search Import APK and the App Store's source lists share
# (find_files_test.cpp), and the App Store's own sources (store_sources_test.cpp,
# with python3 for Barry Launcher's check and zip for its test archives), and
# JiNX's companion store helper against a fake link socket (companion_store_test.py).
#   tests/run.sh
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/../../.." && pwd)"
CXX="${CXX:-c++}"
work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT
"$CXX" -std=c++20 -O1 -Wall -Wextra -Werror -o "$work/store_barry_test" \
  "$HERE/store_barry_test.cpp" "$HERE/../daemon/storebarry.cpp" "$HERE/../daemon/json.cpp"
"$work/store_barry_test" "$ROOT"
"$CXX" -std=c++20 -O1 -Wall -Wextra -Werror -o "$work/find_files_test" \
  "$HERE/find_files_test.cpp" "$HERE/../daemon/findfiles.cpp" "$HERE/../daemon/json.cpp"
"$work/find_files_test"
"$CXX" -std=c++20 -O1 -Wall -Wextra -Werror -o "$work/store_sources_test" \
  "$HERE/store_sources_test.cpp" "$HERE/../daemon/storesources.cpp" "$HERE/../daemon/storebarry.cpp" "$HERE/../daemon/json.cpp"
"$work/store_sources_test" "$ROOT"
python3 -I "$HERE/companion_store_test.py" "$ROOT"
