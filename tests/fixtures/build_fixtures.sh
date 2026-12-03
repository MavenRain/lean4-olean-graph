#!/bin/sh
set -eu
LEAN_BIN="${1:-lean}"
SYSROOT="$("$LEAN_BIN" --print-prefix)"
DIR="$(cd "$(dirname "$0")" && pwd)"
export LEAN_PATH="$DIR:$SYSROOT/lib/lean"

"$LEAN_BIN" -R "$DIR" -o "$DIR/GraphFixture/Base.olean" "$DIR/GraphFixture/Base.lean"
"$LEAN_BIN" -R "$DIR" -o "$DIR/GraphFixture/Main.olean" "$DIR/GraphFixture/Main.lean"
"$LEAN_BIN" -R "$DIR" -o "$DIR/GraphFixture/Legacy.olean" "$DIR/GraphFixture/Legacy.lean"
rm -f "$DIR/GraphFixture"/*.ir "$DIR/GraphFixture"/*.ir.sig

ls -la "$DIR/GraphFixture"/*.olean*
