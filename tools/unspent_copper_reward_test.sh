#!/usr/bin/env bash
# Pure Tower Defense unspent-copper bonus regression test.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
BIN="$ROOT/server/build/unspent_copper_reward_test"

if [ ! -x "$BIN" ]; then
    echo "unspent_copper_reward_test: missing build artifact; run ./compile_server.sh" >&2
    exit 1
fi

"$BIN"
