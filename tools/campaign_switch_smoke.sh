#!/usr/bin/env bash
# Initial-campaign switching smoke test harness.
#
# Runs two short server phases against one scratch database:
#   1. mode=switch, repeatable=true
#   2. mode=abandon, repeatable=false
#
# Each server start also asserts the public getUITextures('book') geometry via
# tools/book_config_smoke.mjs, so the Book config cannot silently fall back.
#
# Usage: ./tools/campaign_switch_smoke.sh [PORT]
# Exit codes: 0 = pass, 1 = server build/start failed, 2 = smoke test failed
set -u

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
PORT="${1:-3395}"
DB_DIR="$ROOT/test_run/smoke_${PORT}"
CONTENT_DIR="$DB_DIR/content"
LOG_FILE="$DB_DIR/server.log"
SERVER_BIN="${SERVER_BIN:-$ROOT/server/build/server}"

source "$ROOT/tools/postgres_test_env.sh"
postgres_test_env_init "ravenest_campaign_switch_${PORT}"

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

SRV_PID=""

stop_server() {
    if [ -n "$SRV_PID" ] && kill -0 "$SRV_PID" 2>/dev/null; then
        kill "$SRV_PID" 2>/dev/null
        wait "$SRV_PID" 2>/dev/null
    fi
    SRV_PID=""
}

cleanup() {
    stop_server
    postgres_test_env_cleanup
    rm -rf "$DB_DIR"
}
trap cleanup EXIT

start_server() {
    local mode="$1"
    local repeatable="$2"

    if ! node "$ROOT/tools/campaign_switch_smoke.mjs" \
        --prepare-content --content "$CONTENT_DIR" \
        --mode "$mode" --repeatable "$repeatable"; then
        echo "Campaign switch smoke: content preparation failed" >&2
        return 1
    fi

    ( cd "$DB_DIR" && "$SERVER_BIN" --port "$PORT" --content "$CONTENT_DIR" ) \
        >"$LOG_FILE" 2>&1 &
    SRV_PID=$!

    sleep 1.5
    if ! kill -0 "$SRV_PID" 2>/dev/null; then
        echo "Campaign switch smoke: server failed to start (mode=$mode)" >&2
        return 1
    fi

    for _ in $(seq 1 80); do
        if (exec 3<>/dev/tcp/127.0.0.1/"$PORT") 2>/dev/null; then
            if ! node "$ROOT/tools/book_config_smoke.mjs" --port "$PORT"; then
                echo "Campaign switch smoke: book config assertion failed (mode=$mode)" >&2
                return 1
            fi
            return 0
        fi
        sleep 0.25
    done
    echo "Campaign switch smoke: server did not open port $PORT" >&2
    return 1
}

if ! start_server switch true; then
    exit 1
fi
if ! node "$ROOT/tools/campaign_switch_smoke.mjs" --port "$PORT" --phase switch; then
    echo "Campaign switch smoke FAILED (switch phase)" >&2
    exit 2
fi
stop_server

if ! start_server abandon false; then
    exit 1
fi
if ! node "$ROOT/tools/campaign_switch_smoke.mjs" --port "$PORT" --phase abandon; then
    echo "Campaign switch smoke FAILED (abandon phase)" >&2
    exit 2
fi
stop_server

echo "Campaign switch smoke PASSED"
exit 0
