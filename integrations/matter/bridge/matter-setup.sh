#!/bin/sh
# matter-setup.sh - puts the Matter bridge itself (Node.js + Matterbridge) on
# a Toon 2, and takes it off again. The app's daemon runs `install` by itself
# when the bridge is missing or older than this package; the marketplace runs
# `remove` through ../uninstall.sh.
#
#   matter-setup.sh install | remove [--purge]
#
# Everything lives in /mnt/data/tsc/matter-service, the folder of the
# ToonStore app: /mnt/data is shared by the original firmware and ReToon, so
# after a switch nothing has to be installed or paired again.
#
# Exit: 0 done, 10 not on this Toon, 11 no room, 12 download, 13 checksum,
#       14 unpacking, 15 other.
set -u

HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=/mnt/data/tsc/matter-service
RT="$ROOT/node-runtime-v22"
APP="$ROOT/app-v0.1.0"
SCRIPT="$ROOT/toon-matter-service.sh"
DL="$ROOT/download"
VERSION_FILE="$ROOT/freetoon-version"
PROGRESS=/var/run/freetoon-matter/progress
MARK="FreeToon-Matter-Service:"
NEED_KB=320000

# A fixed commit, and every file checked with its sha256 before use.
SRC=https://raw.githubusercontent.com/ToonSoftwareCollective/matterbridge/f98f646854b4dcbb8999451ca8fee906dfe1d970/vendor
RT_FILE=toon-node-runtime.complete.tar.gz
RT_SIZE=26929755
RT_SHA=9f6de98d07d021110d69861d842d28e87cd0c4307917dbe72a2a82efe9b07b62
APP_FILE=toon-matter-app-busybox.complete.tar.gz
APP_SIZE=15073745
APP_SHA=8e0ab976ec84421a0698c6824981ea93b171731db53c3bcaddcceb1148e83f61
# ICU data (Alpine icu-data-en 76.1-r1): missing in the runtime archive; without
# it Node stops with "out of memory" at the first date it prints.
ICU_SRC=https://raw.githubusercontent.com/ToonzDev/freetoon-integrations/main/packages
ICU_FILE=matter-icudt76l.dat.gz
ICU_DAT=c2a3fd74d2d7634ddae740c64ed90a714cd22f90538f563197155128c50b7daf

say()  { echo "$(date '+%Y-%m-%d %H:%M:%S') matter-setup: $*"; }
die()  { rc=$1; shift; say "ERROR: $*"; rm -f "$PROGRESS"; exit "$rc"; }
step() { mkdir -p "${PROGRESS%/*}" 2>/dev/null; echo "$1 $2" > "$PROGRESS.new" && mv "$PROGRESS.new" "$PROGRESS"; }
sha()  { sha256sum "$1" 2>/dev/null | awk '{ print $1 }'; }
size() { { wc -c < "$1"; } 2>/dev/null || echo 0; }
ours() { grep -q "$MARK" "$SCRIPT" 2>/dev/null; }

# get <url> <file> <size> <first percent> <last percent>: resumes a download
# that was cut off; the percentage comes from the file's size.
get() {
    try=1
    while [ "$try" -le 5 ]; do
        curl -fsSL --connect-timeout 20 --speed-limit 500 --speed-time 60 -C - -o "$DL/$2" "$1/$2" &
        cpid=$!
        while kill -0 "$cpid" 2>/dev/null; do
            have=$(size "$DL/$2")
            step download $(( $4 + have / 1024 * ($5 - $4) / ($3 / 1024 + 1) ))
            sleep 2
        done
        wait "$cpid" && return 0
        [ "$(size "$DL/$2")" -ge "$3" ] && return 0
        say "download of $2 broke off (try $try)"
        try=$((try + 1)); sleep 10
    done
    return 1
}

# archive <url> <file> <size> <sha> <p1> <p2>: downloaded and checked
archive() {
    [ -f "$DL/$2" ] && [ "$(sha "$DL/$2")" = "$4" ] && return 0
    get "$1" "$2" "$3" "$5" "$6" || die 12 "download of $2 failed"
    if [ "$(sha "$DL/$2")" != "$4" ]; then rm -f "$DL/$2"; die 13 "$2 is damaged (checksum)"; fi
}

# unpack <file> <target> <file that must be in it>: next to it first, then a
# rename, so a power cut never leaves half a bridge.
unpack() {
    rm -rf "$2".install-*
    st="$2.install-$$"
    mkdir -p "$st" || die 14 "cannot create $st"
    nice -n 10 tar -xzf "$DL/$1" -C "$st" || { rm -rf "$st"; die 14 "unpacking $1 failed"; }
    [ -f "$st/$3" ] || { rm -rf "$st"; die 14 "$1 has no $3"; }
    chown -R 0:0 "$st" 2>/dev/null
    chmod -R go-w "$st" 2>/dev/null
    rm -rf "$2"
    mv "$st" "$2" || die 14 "cannot move $2 in place"
    rm -f "$DL/$1"
}

do_install() {
    case "$(uname -m)" in armv7*) ;; *) die 10 "needs a Toon 2 (this is $(uname -m))" ;; esac
    # The bridge of the ToonStore app (0.2.1) stops within a minute or so. Its
    # big files and its pairing (home/) are fine and stay; the start script, the
    # plugin and the missing ICU data are replaced below.
    if [ -e "$SCRIPT" ] && ! ours; then say "taking over the ToonStore app's bridge"; fi
    mkdir -p "$ROOT" "$DL" || die 15 "cannot create $ROOT"

    rt=0; app=0
    [ -f "$RT/usr/bin/node" ] && rt=1
    [ -f "$APP/node_modules/matterbridge/bin/matterbridge.js" ] && app=1
    if [ "$rt$app" != 11 ]; then
        free=$(df -k /mnt/data | awk 'NR > 1 && NF >= 4 { v = $(NF-2) } END { print v }')
        case "$free" in ''|*[!0-9]*) free=0 ;; esac
        [ "$free" -ge "$NEED_KB" ] || die 11 "needs $((NEED_KB / 1000)) MB on /mnt/data, $((free / 1000)) MB free"
    fi
    say "installing (runtime present: $rt, app present: $app)"
    if [ "$rt" = 0 ];  then archive "$SRC" "$RT_FILE" "$RT_SIZE" "$RT_SHA" 0 62; fi
    if [ "$app" = 0 ]; then archive "$SRC" "$APP_FILE" "$APP_SIZE" "$APP_SHA" 62 97; fi
    if [ "$rt" = 0 ];  then step unpack 0; unpack "$RT_FILE" "$RT" usr/bin/node; fi

    icu="$RT/usr/share/icu/76.1/icudt76l.dat"
    if [ "$(sha "$icu")" != "$ICU_DAT" ]; then
        [ -s "$DL/$ICU_FILE" ] || get "$ICU_SRC" "$ICU_FILE" 1020366 97 99 || die 12 "download of $ICU_FILE failed"
        mkdir -p "${icu%/*}"
        gzip -dc "$DL/$ICU_FILE" > "$icu.new" 2>/dev/null
        if [ "$(sha "$icu.new")" != "$ICU_DAT" ]; then rm -f "$icu.new" "$DL/$ICU_FILE"; die 13 "ICU data is damaged"; fi
        mv "$icu.new" "$icu"; rm -f "$DL/$ICU_FILE"
    fi
    if [ "$app" = 0 ]; then step unpack 1; unpack "$APP_FILE" "$APP" node_modules/matterbridge/bin/matterbridge.js; fi

    step files 0
    [ -x "$SCRIPT" ] && "$SCRIPT" stop >/dev/null 2>&1
    p="$APP/plugins/matterbridge-toon"
    mkdir -p "$p/dist" "$ROOT/home" || die 15 "cannot create $p"
    chmod 700 "$ROOT/home"
    cp "$HERE"/plugin/*.json "$p/" && cp "$HERE/plugin/dist/module.js" "$p/dist/module.js" \
        && cp "$HERE/toon-matter-service.sh" "$SCRIPT.new" || die 15 "cannot copy the bridge's files"
    chmod 755 "$SCRIPT.new" "$RT/usr/bin/node"
    mv "$SCRIPT.new" "$SCRIPT"
    cp "$HERE/VERSION" "$VERSION_FILE"
    rm -rf "$DL"
    sync
    rm -f "$PROGRESS"
    say "bridge installed"
}

do_remove() {
    if [ ! -d "$ROOT" ] || { [ -e "$SCRIPT" ] && ! ours; }; then
        say "no bridge of this app here: nothing removed"; exit 0
    fi
    if [ -d /qmf/qml/apps/matterbridge ]; then
        say "the ToonStore app Matter Bridge uses this bridge too: left in place"; exit 0
    fi
    [ -x "$SCRIPT" ] && "$SCRIPT" stop
    if grep -q "^$ROOT/matter.swap " /proc/swaps 2>/dev/null; then swapoff "$ROOT/matter.swap"; fi
    rm -rf "$RT" "$APP" "$DL" "$ROOT"/*.install-* "$ROOT"/matter.swap* "$SCRIPT" "$VERSION_FILE"
    rm -rf /var/volatile/tmp/toon-matter-bridge /var/volatile/log/toon-matter-service.log*
    rm -f "$PROGRESS"
    # The pairing (a few hundred kB) stays for a later reinstall.
    if [ "${1:-}" = "--purge" ]; then rm -rf "$ROOT/home"; rmdir "$ROOT" 2>/dev/null; fi
    say "bridge removed"
}

case "${1:-}" in
    install) do_install ;;
    remove) do_remove "${2:-}" ;;
    *) echo "usage: $0 install | remove [--purge]"; exit 2 ;;
esac
