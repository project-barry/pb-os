#!/usr/bin/env bash
# Install Plasma work extras into a SteamOS Frame rootfs.
#
# Frame extra.db is a stripped 6.0 snapshot (no kate/ark/kscreen).
# kate comes from deckard-arch-hotfixes (built for this KF6).
# ark/kcalc/gwenview/okular/filelight come from Arch Linux ARM extra
# (KDE Gear, KF-only deps). Plasma 6.7 applets (kscreen/plasma-nm/…)
# are skipped — they will not load on Plasma 6.2.5.
#
# Usage: install-plasma-extras.sh [rootfs]
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "${SCRIPT_DIR}/.." && pwd)"
R="${1:-${ROOT}/rootfs}"
R="$(cd "$R" && pwd)"
DB="$R/usr/lib/holo/pacmandb"
CONF="$R/etc/pacman.conf"

log() { echo "== plasma-extras: $*"; }
warn() { echo "WARN plasma-extras: $*" >&2; }

[[ -d "$R/usr" && -f "$CONF" ]] || { echo "ERROR: bad rootfs $R" >&2; exit 1; }
mkdir -p "$DB/local"

already_installed() {
  local name="$1"
  case "$name" in
    networkmanager-qt)
      [[ -e "$R/usr/lib/libKF6NetworkManagerQt.so" \
        || -e "$R/usr/lib/libKF6NetworkManagerQt.so.6" ]] || return 1
      # Frame extra is 6.1.0; plasma-nm 6.2.5 needs KF6 >= 6.5.
      strings "$R/usr/lib/libKF6NetworkManagerQt.so.6" 2>/dev/null \
        | grep -q '6\.1\.0' && return 1
      return 0
      ;;
    modemmanager-qt)
      [[ -e "$R/usr/lib/libKF6ModemManagerQt.so" \
        || -e "$R/usr/lib/libKF6ModemManagerQt.so.6" ]] || return 1
      strings "$R/usr/lib/libKF6ModemManagerQt.so.6" 2>/dev/null \
        | grep -q '6\.1\.0' && return 1
      return 0
      ;;
    plasma-nm)
      [[ -e "$R/usr/lib/qt6/plugins/plasma/kcms/systemsettings_qwidgets/kcm_networkmanagement.so" \
        && -e "$R/usr/lib/libKF6NetworkManagerQt.so" ]] && return 0
      return 1
      ;;
    nm-connection-editor)
      [[ -x "$R/usr/bin/nm-connection-editor" ]] && return 0
      return 1
      ;;
    libnma)
      [[ -e "$R/usr/lib/libnma.so" || -e "$R/usr/lib/libnma.so.0" ]] && return 0
      return 1
      ;;
    unarchiver)
      [[ -x "$R/usr/bin/unar" ]] && return 0
      return 1
      ;;
    extra-cmake-modules)
      [[ -f "$R/usr/share/ECM/cmake/ECMConfig.cmake" ]] && return 0
      return 1
      ;;
    ark|kcalc|gwenview|okular|filelight|kate)
      [[ -x "$R/usr/bin/$name" ]] || return 1
      # ALARM Gear runs ahead of the Frame's Qt: treat as missing so we rebuild 26.04.2.
      "$SCRIPT_DIR/needs-newer-qt.sh" "$R" "$R/usr/bin/$name" >/dev/null && return 1
      return 0
      ;;
  esac
  compgen -G "$DB/local/${name}-[0-9]*" >/dev/null 2>&1 \
    || [[ -x "$R/usr/bin/$name" ]]
}

repo_url() {
  local section="$1"
  awk -v sec="[$section]" '
    $0 == sec { insec=1; next }
    /^\[/ { insec=0 }
    insec && $1 == "Server" {
      sub(/^Server[[:space:]]*=[[:space:]]*/, "")
      print
      exit
    }
  ' "$CONF"
}

WORKDIR="$(mktemp -d /tmp/holo-plasma-extras.XXXXXX)"
cleanup() { rm -rf "$WORKDIR"; }
trap cleanup EXIT

download_db() {
  local url="$1" dest="$2"
  curl -k -fsSL --max-time 40 "$url" -o "$dest"
}

# name -> "url filename"
declare -A PKG_URL PKG_FILE

index_db() {
  local dbfile="$1" baseurl="$2"
  python3 - "$dbfile" "$baseurl" "$WORKDIR/index.pyout" <<'PY'
import sys, tarfile
db, base, out = sys.argv[1], sys.argv[2].rstrip("/"), sys.argv[3]
rows = []
with tarfile.open(db, "r:*") as tf:
    for m in tf.getmembers():
        n = m.name.replace("\\", "/").lstrip("./")
        if not n.endswith("/desc"):
            continue
        pkgdir = n.rsplit("/", 1)[0].split("/")[-1]
        if "debug" in pkgdir:
            continue
        text = tf.extractfile(m).read().decode("utf-8", "replace")
        name = fn = ""
        lines = text.splitlines()
        for i, line in enumerate(lines):
            if line.strip() == "%NAME%" and i + 1 < len(lines):
                name = lines[i + 1].strip()
            if line.strip() == "%FILENAME%" and i + 1 < len(lines):
                fn = lines[i + 1].strip()
        if name and fn:
            rows.append(f"{name}\t{base}/{fn}\t{fn}")
with open(out, "w", encoding="utf-8") as fh:
    fh.write("\n".join(rows) + "\n")
PY
  while IFS=$'\t' read -r name url file; do
    [[ -n "$name" ]] || continue
    # First repo wins (SteamOS extra/hotfixes before ALARM).
    [[ -n "${PKG_URL[$name]:-}" ]] && continue
    PKG_URL["$name"]="$url"
    PKG_FILE["$name"]="$file"
  done <"$WORKDIR/index.pyout"
}

log "index repos"
extra_server="$(repo_url extra)"
extra_server="${extra_server//\$repo/extra}"
extra_server="${extra_server//\$arch/aarch64}"
if download_db "${extra_server}/extra.db" "$WORKDIR/extra.db"; then
  index_db "$WORKDIR/extra.db" "$extra_server"
fi

# main builds call it deckard-arch-hotfixes, stable deckard-arch-hotfixes-release-0.3.
hf_repo="$(sed -n 's/^\[\(deckard-arch-hotfixes[^]]*\)\]$/\1/p' "$CONF" | head -1)"
hf_server=""
[[ -n "$hf_repo" ]] && hf_server="$(repo_url "$hf_repo")"
if [[ -n "$hf_server" ]] && download_db "${hf_server}/${hf_repo}.db" "$WORKDIR/hf.db"; then
  index_db "$WORKDIR/hf.db" "$hf_server"
fi

# ALARM Gear only (not Plasma 6.7 applets).
if download_db "http://mirror.archlinuxarm.org/aarch64/extra/extra.db" "$WORKDIR/alarm.db"; then
  index_db "$WORKDIR/alarm.db" "http://mirror.archlinuxarm.org/aarch64/extra"
fi

# Prefer SteamOS-built kate; skip Plasma-6.7 modules from ALARM.
# plasma-nm 6.0.4 is already on Frame but networkmanager-qt was stripped —
# without libKF6NetworkManagerQt the panel applet and kcm do nothing.
WANT_STEAMOS=(kate networkmanager-qt modemmanager-qt extra-cmake-modules)
WANT_GEAR=(ark kcalc gwenview okular filelight)
WANT_OPTIONAL=(p7zip 7zip unrar unzip zip kdialog unarchiver lrzip yyjson fastfetch)
# Per-device additions from the caller (space-separated), e.g. xdotool on SM8550.
# "alarm-core:<name>" replaces an installed package with Arch Linux ARM core's
# newer build, when a package needs something newer than the Frame snapshot.
WANT_EXTRA=()
WANT_ALARM_CORE=()
for p in ${EXTRA_PKGS:-}; do
  case "$p" in
    alarm-core:*) WANT_ALARM_CORE+=("${p#alarm-core:}") ;;
    *) WANT_EXTRA+=("$p") ;;
  esac
done

install_pkg() {
  local name="$1"
  local url="${PKG_URL[$name]:-}"
  local file="${PKG_FILE[$name]:-}"
  if [[ -z "$url" || -z "$file" ]]; then
    warn "not found: $name"
    return 1
  fi
  # Refuse Plasma 6.7 applets if they came from ALARM.
  case "$name" in
    kscreen|plasma-nm|bluedevil|spectacle|plasma-pa|plasma-desktop|plasma-workspace)
      if [[ "$url" == *archlinuxarm* ]]; then
        warn "skip $name (Plasma 6.7 would break 6.2.5)"
        return 1
      fi
      ;;
  esac
  log "get $name ($file)"
  if ! curl -k -fsSL --max-time 120 "$url" -o "$WORKDIR/$file"; then
    warn "download failed: $name"
    return 1
  fi
  local dest="$WORKDIR/extract"
  rm -rf "$dest"
  mkdir -p "$dest"
  if command -v bsdtar >/dev/null 2>&1; then
    bsdtar -C "$dest" -xf "$WORKDIR/$file"
  else
    tar -C "$dest" -xf "$WORKDIR/$file"
  fi
  # ALARM Gear is linked against a newer Qt than the Frame's (6.8, then 6.10).
  local newer
  if newer="$("$SCRIPT_DIR/needs-newer-qt.sh" "$R" "$dest")"; then
    warn "skip $name ($file needs $newer)"
    return 1
  fi
  for d in usr etc opt; do
    [[ -d "$dest/$d" ]] || continue
    mkdir -p "$R/$d"
    cp -a "$dest/$d/." "$R/$d/"
  done
  if [[ -f "$dest/.PKGINFO" ]]; then
    local pkgver
    pkgver="$(awk -F' = ' '/^pkgname /{n=$2} /^pkgver /{v=$2} END{print n"-"v}' "$dest/.PKGINFO")"
    if [[ -n "$pkgver" ]]; then
      mkdir -p "$DB/local/${pkgver}"
      {
        echo "%NAME%"
        awk -F' = ' '/^pkgname /{print $2}' "$dest/.PKGINFO"
        echo
        echo "%VERSION%"
        awk -F' = ' '/^pkgver /{print $2}' "$dest/.PKGINFO"
        echo
      } >"$DB/local/${pkgver}/desc"
    fi
  fi
  return 0
}

ok=0
fail=0
if (( ${#WANT_ALARM_CORE[@]} )); then
  alarm_core="http://mirror.archlinuxarm.org/aarch64/core"
  if download_db "$alarm_core/core.db" "$WORKDIR/alarm-core.db"; then
    for name in "${WANT_ALARM_CORE[@]}"; do
      unset "PKG_URL[$name]" "PKG_FILE[$name]"
    done
    # Index only the wanted names, so everything else keeps its source.
    declare -A KEEP_URL KEEP_FILE
    for k in "${!PKG_URL[@]}"; do KEEP_URL[$k]="${PKG_URL[$k]}"; KEEP_FILE[$k]="${PKG_FILE[$k]}"; done
    index_db "$WORKDIR/alarm-core.db" "$alarm_core"
    for k in "${!PKG_URL[@]}"; do
      if [[ " ${WANT_ALARM_CORE[*]} " != *" $k "* ]]; then
        if [[ -n "${KEEP_URL[$k]:-}" ]]; then
          PKG_URL[$k]="${KEEP_URL[$k]}"; PKG_FILE[$k]="${KEEP_FILE[$k]}"
        else
          unset "PKG_URL[$k]" "PKG_FILE[$k]"
        fi
      fi
    done
  else
    warn "cannot fetch Arch Linux ARM core.db"
  fi
  for name in "${WANT_ALARM_CORE[@]}"; do
    [[ "${PKG_URL[$name]:-}" == *archlinuxarm* ]] || { warn "not found in ALARM core: $name"; fail=$((fail + 1)); continue; }
    if compgen -G "$DB/local/${name}-[0-9]*" >/dev/null 2>&1 \
        && [[ -n "$(ls -d "$DB/local/${name}-"[0-9]* 2>/dev/null | grep -F "${PKG_FILE[$name]%-aarch64.pkg.tar*}")" ]]; then
      log "have $name (ALARM core)"
      continue
    fi
    if install_pkg "$name"; then
      # Drop the older entry, so pacman's view matches the files.
      for old in "$DB/local/${name}-"[0-9]*; do
        [[ -d "$old" && "$old" != *"${PKG_FILE[$name]%-aarch64.pkg.tar*}"* ]] && rm -rf "$old"
      done
      ok=$((ok + 1))
    else
      fail=$((fail + 1))
    fi
  done
fi
for name in "${WANT_STEAMOS[@]}" "${WANT_GEAR[@]}" "${WANT_OPTIONAL[@]}" "${WANT_EXTRA[@]}"; do
  if already_installed "$name"; then
    log "have $name"
    continue
  fi
  if install_pkg "$name"; then
    ok=$((ok + 1))
  else
    fail=$((fail + 1))
  fi
done

log "installed $ok new packages, $fail missing"
exit 0
