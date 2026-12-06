#!/usr/bin/env bash
# Pure null-safe JSON field/collection helper test.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
BIN="$ROOT/server/build/json_helpers_test"

if [ ! -x "$BIN" ]; then
    echo "json_helpers_test: missing build artifact; run ./compile_server.sh" >&2
    exit 1
fi

"$BIN"
