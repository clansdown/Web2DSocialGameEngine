#!/usr/bin/env bash
# Pure building image resolution/construction-convention test.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
BIN="$ROOT/server/build/building_images_test"

if [ ! -x "$BIN" ]; then
    echo "building_images_test: missing build artifact; run ./compile_server.sh" >&2
    exit 1
fi

"$BIN"
