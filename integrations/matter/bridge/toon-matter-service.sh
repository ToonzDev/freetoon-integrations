#!/bin/sh
# toon-matter-service.sh - starts and stops the Matter bridge (Node.js +
# Matterbridge) on a Toon 2. Installed by matter-setup.sh of the FreeToon
# marketplace app "Matter Bridge"; works on the original firmware and on ReToon.
#
# Based on the service script of the ToonStore app by djvanleest and the fixes
# of DanceM0nkey (MIT, see LICENSE next to this file in the package).
# FreeToon-Matter-Service: 1          (marker: "installed by the FreeToon app")

SERVICE_ROOT=/mnt/data/tsc/matter-service
RUNTIME_ROOT="$SERVICE_ROOT/node-runtime-v22"
APP_ROOT="$SERVICE_ROOT/app-v0.1.0"
MATTERBRIDGE_HOME="$SERVICE_ROOT/home"
PAIRING_FILE="$MATTERBRIDGE_HOME/toon-pairing"
STATUS_ROOT=/var/volatile/tmp/toon-matter-bridge
LOG_ROOT=/var/volatile/log
PID_FILE=/var/run/toon-matter-service.pid
LOG_FILE="$LOG_ROOT/toon-matter-service.log"
SWAP_FILE="$SERVICE_ROOT/matter.swap"
SWAP_MB=160
LOW_MEM_KB=260000                       # less than this available: use swap
LOADER="$RUNTIME_ROOT/lib/ld-musl-armhf.so.1"
NODE="$RUNTIME_ROOT/usr/bin/node"
LIBRARY_PATH="$RUNTIME_ROOT/lib:$RUNTIME_ROOT/usr/lib"
MATTERBRIDGE="$APP_ROOT/node_modules/matterbridge/bin/matterbridge.js"
PLUGIN_PACKAGE="$APP_ROOT/plugins/matterbridge-toon/package.json"
PLUGIN_REGISTRY="$MATTERBRIDGE_HOME/.matterbridge/storage/.matterbridge/92cd10e6b8b068a931196d1d73a032543d5ca1a5bf445e27a1af74258254517c"

say() { echo "$(date '+%Y-%m-%d %H:%M:%S') matter-service: $*"; }

# The pid must really be our Node: after a crash the number may belong to
# another process by now.
is_running() {
    [ -f "$PID_FILE" ] || return 1
    _pid=$(sed -n '1p' "$PID_FILE")
    case "$_pid" in ''|*[!0-9]*) return 1 ;; esac
    { tr '\0' ' ' < "/proc/$_pid/cmdline"; } 2>/dev/null | grep -q "$SERVICE_ROOT"
}

# The bridge locks its storage with a file that holds its pid. After a restart
# of the Toon or a power cut that file is still there, and the number may belong
# to another program by now: the bridge then says "Storage is locked by another
# process" and stops, every time. Remove a lock whose owner is not our bridge.
drop_stale_locks() {
    for _lock in "$MATTERBRIDGE_HOME"/.matterbridge/*/*/matter.lock \
                 "$MATTERBRIDGE_HOME"/.matterbridge/*/matter.lock; do
        [ -e "$_lock" ] || continue
        _owner="${_lock%.lock}.pid"
        _pid=""
        [ -r "$_owner" ] && read -r _pid _rest < "$_owner"      # "<pid> <token>"
        if [ -n "$_pid" ] && { tr '\0' ' ' < "/proc/$_pid/cmdline"; } 2>/dev/null | grep -q "$SERVICE_ROOT"; then
            continue
        fi
        rm -f "$_owner" "$_lock" && say "removed an old storage lock (pid ${_pid:-?})"
    done
}

allow_udp_rule() {
    firewall="$1"
    shift
    [ -x "$firewall" ] || return 0      # ReToon has no firewall
    "$firewall" -C HCB-INPUT "$@" -j ACCEPT 2>/dev/null || \
        "$firewall" -I HCB-INPUT 1 "$@" -j ACCEPT 2>/dev/null || true
}

# Matter: UDP 5540, mDNS 5353, and IPv6 neighbour discovery (ICMPv6).
allow_matter_traffic() {
    allow_udp_rule /usr/sbin/iptables -i wlan0 -p udp --dport 5540
    allow_udp_rule /usr/sbin/iptables -i wlan0 -p udp --dport 5353
    allow_udp_rule /usr/sbin/iptables -i wlan0 -p udp --sport 5353
    allow_udp_rule /usr/sbin/ip6tables -i wlan0 -p udp --dport 5540
    allow_udp_rule /usr/sbin/ip6tables -i wlan0 -p udp --dport 5353
    allow_udp_rule /usr/sbin/ip6tables -i wlan0 -p udp --sport 5353
    allow_udp_rule /usr/sbin/ip6tables -i wlan0 -p ipv6-icmp
}

swap_active() { grep -q "^$SWAP_FILE " /proc/swaps 2>/dev/null; }

# Swap only when memory is short (the original firmware leaves less free than
# ReToon). Best effort: without it the bridge may still fit.
swap_if_needed() {
    swap_active && return 0
    avail=$(awk '/^MemAvailable:/ { print $2 }' /proc/meminfo)
    if [ -z "$avail" ]; then            # older kernel: free + cached
        avail=$(awk '/^(MemFree|Cached|Buffers):/ { s += $2 } END { print s }' /proc/meminfo)
    fi
    say "memory available: ${avail:-?} kB"
    [ "${avail:-0}" -ge "$LOW_MEM_KB" ] && return 0
    if [ ! -f "$SWAP_FILE" ]; then
        rm -f "$SWAP_FILE".new-*
        t="$SWAP_FILE.new-$$"
        if dd if=/dev/zero of="$t" bs=1048576 count="$SWAP_MB" 2>/dev/null \
           && chmod 600 "$t" && mkswap "$t" >/dev/null 2>&1; then
            mv "$t" "$SWAP_FILE"
        else
            rm -f "$t"; say "no swap file (no room?), going on without"; return 0
        fi
    fi
    swapon "$SWAP_FILE" 2>/dev/null && say "swap on" || say "swap did not start, going on without"
}

# Every Toon its own pairing code: "<passcode> <discriminator>", made once.
ensure_pairing() {
    if [ -s "$PAIRING_FILE" ]; then
        read -r PASSCODE DISCRIMINATOR < "$PAIRING_FILE"
        case "$PASSCODE$DISCRIMINATOR" in ''|*[!0-9]*) ;; *) [ -n "$DISCRIMINATOR" ] && return 0 ;; esac
    fi
    while :; do
        set -- $(od -An -N6 -tu2 /dev/urandom 2>/dev/null || hexdump -n6 -e '3/2 "%u "' /dev/urandom)
        [ -n "$3" ] || { say "no random numbers"; exit 1; }
        PASSCODE=$(( ($1 * 65536 + $2) % 99999998 + 1 ))
        DISCRIMINATOR=$(( $3 % 4096 ))
        case "$PASSCODE" in             # forbidden by the Matter standard
            11111111|22222222|33333333|44444444|55555555|66666666|77777777|88888888|12345678|87654321) ;;
            *) break ;;
        esac
    done
    ( umask 077; echo "$PASSCODE $DISCRIMINATOR" > "$PAIRING_FILE.new" ) || exit 1
    mv "$PAIRING_FILE.new" "$PAIRING_FILE"
    say "made a pairing code for this Toon"
}

run_matterbridge() {
    exec env \
        HOME="$MATTERBRIDGE_HOME" \
        ICU_DATA="$RUNTIME_ROOT/usr/share/icu/76.1" \
        NODE_OPTIONS=--max-old-space-size=160 \
        TOON_PAIRING_FILE="$PAIRING_FILE" \
        "$LOADER" --library-path "$LIBRARY_PATH" "$NODE" "$MATTERBRIDGE" "$@"
}

ensure_toon_plugin() {
    [ -r "$PLUGIN_PACKAGE" ] || { say "plugin missing"; exit 1; }
    [ -s "$PLUGIN_REGISTRY" ] && return 0
    mkdir -p "$(dirname "$PLUGIN_REGISTRY")"
    t="$PLUGIN_REGISTRY.tmp-$$"
    printf '%s\n' '{"key":"plugins","value":[{"name":"matterbridge-toon","path":"'"$PLUGIN_PACKAGE"'","type":"DynamicPlatform","version":"0.2.1","description":"Expose selected Toon devices through Matter","author":"djvanleest","enabled":true,"private":false}]}' > "$t"
    mv "$t" "$PLUGIN_REGISTRY"
}

start_service() {
    [ -x "$LOADER" ] && [ -x "$NODE" ] && [ -r "$MATTERBRIDGE" ] || { say "bridge files missing"; exit 1; }
    is_running && exit 0

    mkdir -p "$MATTERBRIDGE_HOME" "$STATUS_ROOT" "$LOG_ROOT"
    chmod 700 "$MATTERBRIDGE_HOME"
    # the log lives in memory: do not let it grow without end
    if [ -f "$LOG_FILE" ] && [ "$(wc -c < "$LOG_FILE")" -gt 262144 ]; then mv -f "$LOG_FILE" "$LOG_FILE.1"; fi
    # Node stops with "ENOENT uv_cwd" when the caller's folder is gone.
    cd "$MATTERBRIDGE_HOME" 2>/dev/null || cd /
    # Matterbridge looks for its web page files in the app folder.
    [ -e "$APP_ROOT/apps" ] || ln -s node_modules/matterbridge/apps "$APP_ROOT/apps"
    drop_stale_locks
    swap_if_needed
    ensure_pairing
    ensure_toon_plugin
    allow_matter_traffic
    # --frontend 0: no web page. Matterbridge's own page (port 8283) has no
    # password and would be open to the whole home network.
    run_matterbridge \
        --bridge \
        --homedir "$MATTERBRIDGE_HOME" \
        --mdnsinterface wlan0 \
        --passcode "$PASSCODE" \
        --discriminator "$DISCRIMINATOR" \
        --frontend 0 \
        --logger info \
        --matterlogger warn \
        --novirtual \
        --nosudo \
        --no-ansi \
        --fixed_delay 0 >>"$LOG_FILE" 2>&1 </dev/null &
    service_pid=$!
    echo "$service_pid" > "$PID_FILE"
    # The Toon's own screen comes first: lower priority, and the bridge is the
    # one to go when memory runs out.
    renice 10 "$service_pid" >/dev/null 2>&1 || renice -n 10 -p "$service_pid" >/dev/null 2>&1 || true
    echo 500 > "/proc/$service_pid/oom_score_adj" 2>/dev/null || true
    sleep 2
    is_running || { rm -f "$PID_FILE"; say "stopped right after the start"; exit 1; }
}

stop_service() {
    if is_running; then
        service_pid=$(sed -n '1p' "$PID_FILE")
        kill "$service_pid" 2>/dev/null
        attempt=0
        while is_running && [ "$attempt" -lt 10 ]; do
            sleep 1
            attempt=$((attempt + 1))
        done
        is_running && kill -9 "$service_pid" 2>/dev/null
    fi
    rm -f "$PID_FILE"
}

# Forget every pairing. Not with Matterbridge's own --reset: that says "done"
# but leaves the fabrics on disk, and the bridge comes back as paired. The
# pairing code (toon-pairing) and the plugin's registration stay.
unpair() {
    stop_service
    m="$MATTERBRIDGE_HOME/.matterbridge"
    rm -rf "$m/matterstorage" "$m/matterstorage.backup" "$STATUS_ROOT/status.json"
    [ ! -e "$m/matterstorage" ] || { say "could not remove the pairing"; exit 1; }
    say "pairing removed"
}

case "$1" in
    start) start_service ;;
    stop) stop_service ;;
    restart) stop_service; start_service ;;
    status) is_running && echo running || { echo stopped; exit 1; } ;;
    unpair) unpair ;;
    cli) shift; cd "$MATTERBRIDGE_HOME" 2>/dev/null || cd /
         run_matterbridge --homedir "$MATTERBRIDGE_HOME" --frontend 0 --no-ansi --nosudo "$@" ;;
    *) echo "usage: $0 {start|stop|restart|status|unpair|cli}"; exit 2 ;;
esac
