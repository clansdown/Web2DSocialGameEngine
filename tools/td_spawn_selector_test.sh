#!/usr/bin/env bash
# Pure Tower Defense spawn-point selector/allocator regression test.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
BIN="$ROOT/server/build/td_spawn_selector_test"

if [ ! -x "$BIN" ]; then
    echo "td_spawn_selector_test: missing build artifact; run ./compile_server.sh" >&2
    exit 1
fi

"$BIN"
