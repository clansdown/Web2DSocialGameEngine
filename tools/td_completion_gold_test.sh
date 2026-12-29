#!/usr/bin/env bash
# Pure Tower Defense completion gold regression test.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
BIN="$ROOT/server/build/td_completion_gold_test"

if [ ! -x "$BIN" ]; then
    echo "td_completion_gold_test: missing build artifact; run ./compile_server.sh" >&2
    exit 1
fi

"$BIN"
