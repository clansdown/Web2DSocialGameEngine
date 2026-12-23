#!/usr/bin/env bash
# Tower Defense general-template fallback smoke test.
#
# Starts the server on an isolated port + scratch database, kicks off Great
# Wolf Marche level 10, and verifies it uses general wave templates with 10
# rounds, 120 starting copper, and zero Great Wolf reward overrides.
#
# Usage: ./tools/td_general_template_smoke.sh [PORT]
# Exit codes: 0 = pass, 1 = server build/start failed, 2 = smoke test failed
set -u

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
PORT="${1:-3395}"
GAME_DIR="$ROOT/game"
DB_DIR="$ROOT/test_run/smoke_${PORT}"
SERVER_BIN="${SERVER_BIN:-$ROOT/server/build/server}"

source "$ROOT/tools/postgres_test_env.sh"
postgres_test_env_init "ravenest_td_general_template_${PORT}"

if [ ! -x "$SERVER_BIN" ]; then
    echo "Building server…"
    (cd "$ROOT" && ./compile_server.sh -q >/dev/null 2>&1) || {
        echo "Server build failed" >&2
        exit 1
    }
fi

mkdir -p "$DB_DIR"

( cd "$DB_DIR" && "$SERVER_BIN" --port "$PORT" --content "$GAME_DIR" ) &
SRV_PID=$!
trap 'kill $SRV_PID 2>/dev/null; wait $SRV_PID 2>/dev/null; postgres_test_env_cleanup; rm -rf "$DB_DIR"' EXIT

sleep 1.5
if ! kill -0 "$SRV_PID" 2>/dev/null; then
    echo "TD general-template smoke: server failed to start" >&2
    exit 1
fi

for _ in $(seq 1 80); do
    if (exec 3<>/dev/tcp/127.0.0.1/"$PORT") 2>/dev/null; then
        break
    fi
    sleep 0.25
done

if node "$ROOT/tools/td_general_template_smoke.mjs" --port "$PORT"; then
    echo "TD general-template smoke PASSED"
    exit 0
fi
echo "TD general-template smoke FAILED" >&2
exit 2
