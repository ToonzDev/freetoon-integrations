#!/bin/sh
# package.sh — compiles (if Makefile exists) and packages each integration in integrations/<id>
# into multi-arch (Toon 1 + Toon 2) packages/<id>.tgz
set -eu

REPO_ROOT="$(cd "$(dirname "$0")/.." && pwd)"
INTEGRATIONS_DIR="$REPO_ROOT/integrations"
PACKAGES_DIR="$REPO_ROOT/packages"

mkdir -p "$PACKAGES_DIR"

for d in "$INTEGRATIONS_DIR"/*; do
    if [ -d "$d" ]; then
        id="$(basename "$d")"
        BIN=""
        echo "Processing $id ..."

        if [ -f "$d/manifest.json" ]; then
            BIN=$(sed -n 's/.*"binary":[ ]*"\([^"]*\)".*/\1/p' "$d/manifest.json" | head -n1)
            if [ -n "$BIN" ] && [ -f "$d/Makefile" ]; then
                echo "  -> Compiling $BIN for Toon 2 (ARMv7)..."
                make -C "$d" clean || true
                make -C "$d" TARGET=toon2 OUT="$BIN.toon2"
                if grep -q '"only_toon":[ ]*"2"' "$d/manifest.json"; then
                    echo "  -> Toon 2 only: no Toon 1 build"
                else
                    echo "  -> Compiling $BIN for Toon 1 (ARMv5)..."
                    make -C "$d" TARGET=toon1 OUT="$BIN.toon1"
                    chmod +x "$d/$BIN.toon1"
                fi

                echo "  -> Generating multi-arch launcher wrapper $BIN..."
                cat > "$d/$BIN" <<EOF
#!/bin/sh
DIR="\$(dirname "\$0")"
ARCH="\$(uname -m)"
case "\$ARCH" in
    armv5*)
        exec "\$DIR/$BIN.toon1" "\$@"
        ;;
    *)
        exec "\$DIR/$BIN.toon2" "\$@"
        ;;
esac
EOF
                chmod +x "$d/$BIN" "$d/$BIN.toon2"
            fi
        fi

        # An app that only draws a tile (README, own_tile) has no program, but then the library for both Toons.
        if [ -f "$d/manifest.json" ] && [ -z "${BIN:-}" ]; then
            for a in toon1 toon2; do
                [ -f "$d/${id}_tile.$a.so" ] || { echo "$id: no binary in manifest.json and no ${id}_tile.$a.so" >&2; exit 1; }
            done
        fi

        echo "Packaging $id -> $PACKAGES_DIR/$id.tgz ..."
        # root-owned, not group/world-writable: these files are extracted by root
        # and the binaries are respawned by init as root.
        (cd "$d" && tar --owner=0 --group=0 --numeric-owner --mode=go-w -czf "$PACKAGES_DIR/$id.tgz" .)
    fi
done

echo "Done packaging integrations."


