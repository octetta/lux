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

if git -C "$SRR_SRC" rev-parse HEAD >/dev/null 2>&1; then
    git -C "$SRR_SRC" rev-parse HEAD > "$DEST/SRR_REV"
else
    echo "unknown" > "$DEST/SRR_REV"
fi

echo "Vendored srr @ $(cat "$DEST/SRR_REV")"
