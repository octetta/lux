#!/usr/bin/env sh
# Pin and copy srr C core into vendor/srr without git submodules
set -eu

SRR_SRC="${1:-../srr}"
DEST="vendor/srr"

if [ ! -d "$SRR_SRC/include/srr" ] || [ ! -d "$SRR_SRC/src" ]; then
    echo "error: expected srr repository at '$SRR_SRC'" >&2
    exit 1
fi

rm -rf "$DEST"
mkdir -p "$DEST/include/srr" "$DEST/src"

cp "$SRR_SRC"/include/srr/*.h "$DEST/include/srr/"
cp "$SRR_SRC"/src/*.c "$SRR_SRC"/src/*.h "$DEST/src/"

VER="unknown"
if [ -f "$SRR_SRC/VERSION" ]; then
    VER="$(tr -d ' \t\r\n' < "$SRR_SRC/VERSION")"
fi

if git -C "$SRR_SRC" rev-parse HEAD >/dev/null 2>&1; then
    REV="$(git -C "$SRR_SRC" rev-parse HEAD)"
else
    REV="unknown"
fi

echo "$VER $REV" > "$DEST/SRR_REV"
echo "Vendored srr v$VER @ $REV"
