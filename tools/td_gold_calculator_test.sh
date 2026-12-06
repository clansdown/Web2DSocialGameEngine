#!/usr/bin/env bash
# Pure Tower Defense placement/gold diff regression test.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
BIN="$ROOT/server/build/td_gold_calculator_test"

if [ ! -x "$BIN" ]; then
    echo "td_gold_calculator_test: missing build artifact; run ./compile_server.sh" >&2
    exit 1
fi

"$BIN"
