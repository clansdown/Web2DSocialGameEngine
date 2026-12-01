#!/usr/bin/env bash
# Standalone Web Push transport test: verifies OpenSSL EC key import, RFC 8291
# encryption, VAPID signing, and a loopback HTTP POST. No database required.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
BIN="$ROOT/server/build/push_sender_test"

if [ ! -x "$BIN" ]; then
    echo "push_sender_test not built; run ./compile_server.sh first" >&2
    exit 1
fi

"$BIN"
