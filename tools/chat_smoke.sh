#!/usr/bin/env bash
# Chat smoke test harness — end-to-end verification of the chat subsystem.
#
# Starts the server on an isolated port + scratch database, runs the Node
# chat_smoke.mjs flow (DMs, poll, edit/delete, reactions, friends, groups,
# moderation, blocks, wildlands, mocked Web Push mute enforcement), then tears
# everything down.
#
# Usage: ./tools/chat_smoke.sh [PORT]
# Exit codes: 0 = pass, 1 = server build/start failed, 2 = smoke test failed
set -u

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
PORT="${1:-3393}"
DB_DIR="$ROOT/test_run/smoke_${PORT}"
CONTENT_DIR="$DB_DIR/content"
SERVER_BIN="$ROOT/server/build/server"

source "$ROOT/tools/postgres_test_env.sh"
postgres_test_env_init "ravenest_chat_${PORT}"

if [ ! -x "$SERVER_BIN" ]; then
    echo "Building server…"
    (cd "$ROOT" && ./compile_server.sh -q >/dev/null 2>&1) || {
        echo "Server build failed" >&2
        exit 1
    }
fi

rm -rf "$DB_DIR"
mkdir -p "$CONTENT_DIR/config"
for entry in "$ROOT/game/config"/*; do
    name="$(basename "$entry")"
    [ "$name" = "push.json" ] && continue
    cp -a "$entry" "$CONTENT_DIR/config/"
done
cat > "$CONTENT_DIR/config/push.json" <<'JSON'
{
  "vapid": {
    "current": "smoke",
    "keys": {}
  },
  "sub": "mailto:smoke@localhost",
  "default_ttl": 2419200,
  "delivery": {
    "queue_capacity": 128,
    "worker_count": 2,
    "coalesce_high_water": 0.8,
    "max_event_age_seconds": 300,
    "max_attempts": 2,
    "backoff_seconds": [1],
    "request_timeout_ms": 2000,
    "max_deliveries_per_event": 512,
    "max_subscriptions_per_account": 8,
    "endpoint_max_length": 4096,
    "allow_insecure_test_endpoints": true,
    "rate_limit": {
      "subscription_global_refill_per_second": 1000,
      "subscription_global_burst": 1000,
      "subscription_account_refill_per_second": 1000,
      "subscription_account_burst": 1000,
      "delivery_overall_refill_per_second": 1000,
      "delivery_overall_burst": 1000,
      "delivery_global_refill_per_second": 1000,
      "delivery_global_burst": 1000,
      "delivery_account_refill_per_second": 1000,
      "delivery_account_burst": 1000,
      "retry_after_seconds": 1,
      "max_deferrals": 2,
      "map_capacity": 128
    }
  }
}
JSON
ln -sfn "$ROOT/game/images" "$CONTENT_DIR/images"
ln -sfn "$ROOT/game/text" "$CONTENT_DIR/text"

# The smoke test needs a configured VAPID key to exercise the mock push
# endpoint. Generate a throwaway keypair in the temporary content tree only.
if ! python3 "$ROOT/tools/generate_vapid_keys.py" \
        --config "$CONTENT_DIR/config/push.json" \
        --key-id smoke --sub mailto:smoke@localhost --force >/dev/null; then
    echo "Chat smoke: failed to generate VAPID keys" >&2
    rm -rf "$DB_DIR"
    exit 1
fi

( cd "$DB_DIR" && RAVENEST_TEST_ADULT_ACCOUNTS=1 \
    "$SERVER_BIN" --port "$PORT" --content "$CONTENT_DIR" --test-timeout-seconds 600 ) &
SRV_PID=$!
trap 'kill $SRV_PID 2>/dev/null; wait $SRV_PID 2>/dev/null; postgres_test_env_cleanup; rm -rf "$DB_DIR"' EXIT

sleep 0.3
# Wait for the listener to accept connections (schema creation on a fresh DB can
# take >1.5s on the project filesystem, so a fixed sleep races startup).
ready=0
for _ in $(seq 1 200); do
    if ! kill -0 "$SRV_PID" 2>/dev/null; then
        echo "Chat smoke: server failed to start" >&2
        exit 1
    fi
    if bash -c "exec 3<>/dev/tcp/127.0.0.1/$PORT" 2>/dev/null; then
        ready=1
        break
    fi
    sleep 0.1
done
if [ "$ready" -ne 1 ]; then
    echo "Chat smoke: server did not become ready" >&2
    exit 1
fi

if node "$ROOT/tools/chat_smoke.mjs" --port "$PORT"; then
    echo "Chat smoke PASSED"
    exit 0
fi
echo "Chat smoke FAILED" >&2
exit 2
