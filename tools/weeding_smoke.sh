#!/usr/bin/env bash
# Assarter/weeding smoke test harness.
#
# Uses a temporary content root whose level 1 board is 5x4 with one explicit
# rock and one explicit starting plant, so the smoke test exercises NxM boards,
# level-time rock/plant placement, resume, and forfeit. Before rewriting level 1
# it asserts the shipped campaign policy (levels 1-7 disable procedural rocks).
#
# Usage: ./tools/weeding_smoke.sh [PORT]
# Exit codes: 0 = pass, 1 = server build/start failed, 2 = smoke test failed
set -u

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
PORT="${1:-3394}"
DB_DIR="$ROOT/test_run/smoke_${PORT}"
CONTENT_DIR="$DB_DIR/content"
SERVER_BIN="${SERVER_BIN:-$ROOT/server/build/server}"

source "$ROOT/tools/postgres_test_env.sh"
postgres_test_env_init "ravenest_weeding_${PORT}"

if [ ! -x "$SERVER_BIN" ]; then
    echo "Building server…"
    (cd "$ROOT" && ./compile_server.sh -q >/dev/null 2>&1) || {
        echo "Server build failed" >&2
        exit 1
    }
fi

rm -rf "$DB_DIR"
mkdir -p "$CONTENT_DIR"
cp -a "$ROOT/game/config" "$CONTENT_DIR/config"
ln -sfn "$ROOT/game/images" "$CONTENT_DIR/images"
ln -sfn "$ROOT/game/text" "$CONTENT_DIR/text"

if ! node "$ROOT/tools/weeding_smoke.mjs" --prepare-content --content "$CONTENT_DIR"; then
    echo "Weeding smoke: content preparation failed" >&2
    exit 2
fi

( cd "$DB_DIR" && "$SERVER_BIN" --port "$PORT" --content "$CONTENT_DIR" ) &
SRV_PID=$!
trap 'kill $SRV_PID 2>/dev/null; wait $SRV_PID 2>/dev/null; postgres_test_env_cleanup; rm -rf "$DB_DIR"' EXIT

sleep 1.5
if ! kill -0 "$SRV_PID" 2>/dev/null; then
    echo "Weeding smoke: server failed to start" >&2
    exit 1
fi

for _ in $(seq 1 80); do
    if (exec 3<>/dev/tcp/127.0.0.1/"$PORT") 2>/dev/null; then
        break
    fi
    sleep 0.25
done

if node "$ROOT/tools/weeding_smoke.mjs" --port "$PORT"; then
    echo "Weeding smoke PASSED"
    exit 0
fi
echo "Weeding smoke FAILED" >&2
exit 2
