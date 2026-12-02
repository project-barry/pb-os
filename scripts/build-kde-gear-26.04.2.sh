#!/usr/bin/env bash
# Build one KDE Gear 26.04.2 app against Frame Qt 6.8 (not ALARM Qt 6.11).
# Usage: build-kde-gear-26.04.2.sh <rootfs> <ark|kcalc|filelight|gwenview|okular>
set -euo pipefail

R="${1:-}"
NAME="${2:-}"
[[ -n "$R" && -d "$R/usr" && -n "$NAME" ]] || {
  echo "Usage: $0 <rootfs> <ark|kcalc|filelight|gwenview|okular>" >&2
  exit 1
}
R="$(cd "$R" && pwd)"
# Okular 26.04.2 wants Poppler >= 24.08: SteamOS 0.4.5 had 24.03.0 (Okular
# 24.12.3 was built then), 0.5.11 has 26.02, and 24.12.3 does not build
# against Qt 6.10 (Qt6::GuiPrivate).
VER="26.04.2"
[[ "$NAME" == okular ]] && VER="${OKULAR_VER:-26.04.2}"
SRC_TGZ="/tmp/kde-gear-src/${NAME}-${VER}.tar.xz"
SRC_DIR="/tmp/kde-gear-src/${NAME}-${VER}"
BUILD="/tmp/kde-gear-build/${NAME}-${VER}"

mkdir -p /tmp/kde-gear-src /tmp/kde-gear-build
if [[ ! -f "$SRC_DIR/CMakeLists.txt" ]]; then
  if [[ ! -f "$SRC_TGZ" ]]; then
    curl -fsSL --max-time 180 -o "$SRC_TGZ" \
      "https://download.kde.org/stable/release-service/${VER}/src/${NAME}-${VER}.tar.xz"
  fi
  tar -xJf "$SRC_TGZ" -C /tmp/kde-gear-src
fi
# Frame Qt is 6.8.0. filelight 26.04.2 advertises 6.9 but does not need it.
if [[ -f "$SRC_DIR/CMakeLists.txt" ]]; then
  sed -i 's/set(QT_REQUIRED_VERSION "6.9.0")/set(QT_REQUIRED_VERSION "6.8.0")/' \
    "$SRC_DIR/CMakeLists.txt"
fi
command -v bwrap >/dev/null 2>&1 || { echo "ERROR: bwrap required" >&2; exit 1; }

# Frame/holo ships ECM 6.1.0 (plasma-extras may install it); Plasma 6.2.5
# needs >= 6.5. ECM is build-time cmake only, so upgrading is safe.
ecm_version() {
  sed -n 's/^set(PACKAGE_VERSION "\([0-9.]*\)").*/\1/p' \
    "$R/usr/share/ECM/cmake/ECMConfigVersion.cmake" 2>/dev/null | head -1
}
ecm_too_old() {
  local v; v="$(ecm_version)"
  [[ -z "$v" ]] && return 0
  [[ "$(printf '%s\n6.5.0\n' "$v" | sort -V | head -1)" != "6.5.0" ]]
}
if [[ ! -f "$R/usr/share/ECM/cmake/ECMConfig.cmake" ]] || ecm_too_old; then
  rm -rf "$R/usr/share/ECM"
  echo "ERROR: extra-cmake-modules missing in rootfs" >&2
  exit 1
fi

rm -rf "$BUILD"
mkdir -p "$BUILD"

run() {
  bwrap --bind "$R" / \
    --bind /tmp /tmp --dev /dev --proc /proc --ro-bind /sys /sys --tmpfs /run \
    --unshare-pid --die-with-parent --chdir /tmp \
    "$@"
}

# Okular needs KF6 ThreadWeaver (not in the stripped Frame extra).
if [[ "$NAME" == okular && ! -f "$R/usr/lib/cmake/KF6ThreadWeaver/KF6ThreadWeaverConfig.cmake" ]]; then
  TW_VER="6.14.0"
  TW_SRC="/tmp/kf6-src/threadweaver-${TW_VER}"
  TW_BUILD="/tmp/kf6-build/threadweaver-${TW_VER}"
  mkdir -p /tmp/kf6-src /tmp/kf6-build
  if [[ ! -f "$TW_SRC/CMakeLists.txt" ]]; then
    curl -fsSL --max-time 120 -o "/tmp/kf6-src/threadweaver-${TW_VER}.tar.xz" \
      "https://download.kde.org/stable/frameworks/6.14/threadweaver-${TW_VER}.tar.xz"
    tar -xJf "/tmp/kf6-src/threadweaver-${TW_VER}.tar.xz" -C /tmp/kf6-src
  fi
  rm -rf "$TW_BUILD"
  mkdir -p "$TW_BUILD"
  echo "==> cmake threadweaver ${TW_VER} (okular dep)"
  run /usr/bin/cmake -S "$TW_SRC" -B "$TW_BUILD" -G Ninja \
    -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_INSTALL_PREFIX=/usr \
    -DCMAKE_INSTALL_LIBDIR=lib \
    -DBUILD_TESTING=OFF
  run /usr/bin/cmake --build "$TW_BUILD" -j"$(nproc)"
  run /usr/bin/cmake --install "$TW_BUILD"
fi

CMAKE_EXTRA=()
# Annotation tools need kImageAnnotator (not on Frame). Viewer still works.
[[ "$NAME" == gwenview ]] && CMAKE_EXTRA+=(-DGWENVIEW_IMAGEANNOTATOR=OFF)
# Docs/PS/DjVu are optional; PDF stays required. Phonon (sound and video
# inside documents) is gone from SteamOS 0.5.11.
[[ "$NAME" == okular ]] && CMAKE_EXTRA+=(
  -DFORCE_NOT_REQUIRED_DEPENDENCIES="KF6DocTools;LibSpectre;DjVuLibre;QMobipocket6;Phonon4Qt6"
)

echo "==> cmake ${NAME} ${VER}"
run /usr/bin/cmake -S "$SRC_DIR" -B "$BUILD" -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_INSTALL_PREFIX=/usr \
  -DCMAKE_INSTALL_LIBDIR=lib \
  -DBUILD_TESTING=OFF \
  -DBUILD_DOC=OFF \
  "${CMAKE_EXTRA[@]}"
run /usr/bin/cmake --build "$BUILD" -j"$(nproc)"
# Remove incompatible ALARM leftovers that this build does not produce.
case "$NAME" in
  ark) rm -f "$R/usr/lib/libkerfuffle.so.26.08.1" ;;
  gwenview)
    rm -f "$R/usr/bin/gwenview_importer" "$R/usr/share/applications/org.kde.gwenview_importer.desktop" \
      "$R/usr/share/solid/actions/gwenview_importer.desktop" "$R/usr/share/solid/actions/gwenview_importer_camera.desktop"
    ;;
  okular)
    rm -rf "$R/usr/lib/qt6/plugins/okular_generators"
    rm -f "$R/usr/lib/libOkular6Core.so.4" "$R/usr/lib/libOkular6Core.so.4.0.0"
    ;;
esac
run /usr/bin/cmake --install "$BUILD"
if strings "$R/usr/bin/${NAME}" 2>/dev/null | grep 'Qt_6\.11' >/dev/null; then
  echo "ERROR: ${NAME} still linked against Qt_6.11" >&2
  exit 1
fi
echo "OK: ${NAME} ${VER} installed into $R"
