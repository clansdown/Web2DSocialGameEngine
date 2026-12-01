#!/usr/bin/env bash
# Focused Web Push policy test: endpoint classification, standard-domain
# matching, test-mode loopback, and token-bucket behavior. No database or
# network access.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
BIN="$ROOT/server/build/push_policy_test"

if [ ! -x "$BIN" ]; then
    echo "push_policy_test not built; run ./compile_server.sh first" >&2
    exit 1
fi

"$BIN"
