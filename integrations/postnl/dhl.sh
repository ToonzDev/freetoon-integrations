#!/bin/sh
# dhl.sh — Fetch incoming parcels from Mijn DHL (my.dhlparcel.nl)
# Uses DHL_USER and DHL_PASS environment variables (or -u / -p).

TMPDIR="/tmp/postnl"
USER="${DHL_USER:-}"
PASS="${DHL_PASS:-}"

while getopts "u:p:d:" opt; do
	case "$opt" in
		u) USER="$OPTARG" ;;
		p) PASS="$OPTARG" ;;
		d) TMPDIR="$OPTARG" ;;
	esac
done

[ -z "$USER" ] && exit 1
[ -z "$PASS" ] && exit 1

mkdir -p "$TMPDIR" || exit 1
COOKIEFILE="$TMPDIR/dhl-cookies.txt"
OUTFILE="$TMPDIR/DHL-Parcels.json"
TMPFILE="$TMPDIR/DHL-Parcels.json.tmp"
UA="Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/128.0.0.0 Safari/537.36"

# Escape double quotes and backslashes for JSON body
jesc() {
	printf '%s' "$1" | sed 's/\\/\\\\/g; s/"/\\"/g'
}

EU=`jesc "$USER"`
EP=`jesc "$PASS"`
BODY="{\"email\":\"$EU\",\"password\":\"$EP\"}"

rm -f "$COOKIEFILE" "$TMPFILE"
CODE=`curl -s -k -m 15 -A "$UA" -c "$COOKIEFILE" -o /dev/null -w "%{http_code}" \
	-H "Content-Type: application/json" \
	--data "$BODY" \
	"https://my.dhlparcel.nl/api/user/login"`

if [ "$CODE" != "200" ]; then
	echo "DHL login failed (HTTP $CODE)" >&2
	rm -f "$COOKIEFILE"
	exit 1
fi

XSRF=`grep -w "XSRF-TOKEN" "$COOKIEFILE" | tail -n 1 | awk '{print $NF}'`
if [ -z "$XSRF" ]; then
	echo "DHL XSRF-TOKEN cookie missing" >&2
	rm -f "$COOKIEFILE"
	exit 1
fi

PCODE=`curl -s -k -m 15 -A "$UA" -b "$COOKIEFILE" -o "$TMPFILE" -w "%{http_code}" \
	-H "X-XSRF-TOKEN: $XSRF" \
	-H "Accept: application/json" \
	"https://my.dhlparcel.nl/receiver-parcel-api/parcels"`

rm -f "$COOKIEFILE"

if [ "$PCODE" = "200" ] && grep -q '"parcels"' "$TMPFILE"; then
	mv "$TMPFILE" "$OUTFILE"
	echo "Succeeded: DHL parcels fetched"
	exit 0
fi

echo "DHL parcels fetch failed (HTTP $PCODE)" >&2
rm -f "$TMPFILE"
exit 1
