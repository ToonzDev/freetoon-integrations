#!/bin/sh
# Host test of bridge/toon-matter-service.sh: storage locks left by a restart.
cd "$(dirname "$0")/.." || exit 1
T=$(mktemp -d) || exit 1
OWN=""
trap '[ -n "$OWN" ] && kill "$OWN" 2>/dev/null; rm -rf "$T"' EXIT
fail=0; n=0
ok() { n=$((n + 1)); if [ "$1" = 0 ]; then echo "ok   $2"; else echo "FAIL $2"; fail=$((fail + 1)); fi; }

# only the function under test, with its root in a temporary folder
{ echo "SERVICE_ROOT=$T/svc; MATTERBRIDGE_HOME=$T/svc/home"
  echo 'say() { echo "$*"; }'
  sed -n '/^drop_stale_locks() {/,/^}/p' bridge/toon-matter-service.sh
  echo drop_stale_locks; } > "$T/run.sh"
grep -q 'matter.lock' "$T/run.sh"; ok $? "function found"
S="$T/svc/home/.matterbridge/matterstorage/Matterbridge"
B="$T/svc/home/.matterbridge/matterstorage.backup/Matterbridge"
mkdir -p "$S" "$B"

sh "$T/run.sh" > "$T/out"; ok $? "no lock: nothing to do"
[ ! -s "$T/out" ]; ok $? "no lock: no message"

# the number belongs to another program (this shell), as after a restart
: > "$S/matter.lock"; printf '%s abcdef' $$ > "$S/matter.pid"; : > "$B/matter.lock"; : > "$S/fabrics"
sh "$T/run.sh" > "$T/out"
[ ! -e "$S/matter.lock" ] && [ ! -e "$S/matter.pid" ]; ok $? "pid of another program: lock removed"
[ ! -e "$B/matter.lock" ]; ok $? "lock without pid file: removed"
[ -e "$S/fabrics" ]; ok $? "the pairing stays"
grep -q "pid $$" "$T/out"; ok $? "says so in the log"

: > "$S/matter.lock"; echo "999999999 abcdef" > "$S/matter.pid"
sh "$T/run.sh" > /dev/null; [ ! -e "$S/matter.lock" ]; ok $? "pid that does not exist: lock removed"

# our own bridge still runs: hands off
echo 'sleep 30; :' > "$T/svc/bridge.sh"; sh "$T/svc/bridge.sh" & OWN=$!
sleep 1
: > "$S/matter.lock"; printf '%s abcdef' "$OWN" > "$S/matter.pid"
sh "$T/run.sh" > /dev/null; [ -e "$S/matter.lock" ] && [ -e "$S/matter.pid" ]; ok $? "our bridge runs: lock stays"

echo "$n checks, $fail failed"
[ "$fail" = 0 ]
