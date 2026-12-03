#!/usr/bin/env bash
# Pure account-notification text/url helper and kind-registry test.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
BIN="$ROOT/server/build/notification_text_test"

if [ ! -x "$BIN" ]; then
    echo "notification_text_test: missing build artifact; run ./compile_server.sh" >&2
    exit 1
fi

"$BIN"
