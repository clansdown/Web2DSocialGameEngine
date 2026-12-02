#!/usr/bin/env bash
# Push config smoke test — validates VAPID generation and deploy-gate behavior.
#
# Exercises:
#   - empty selected keys fail --require-keys
#   - generator fills game/config/push.json
#   - normal linter treats empty keys as warnings
#   - regeneration without --force is refused; --force replaces
#   - malformed key material and a missing current key fail the checker
#
# Usage: bash tools/push_config_smoke.sh
# Exit codes: 0 = pass, 1 = failure
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
TMP="$(mktemp -d)"
trap 'rm -rf "$TMP"' EXIT

CONFIG="$TMP/config/push.json"
mkdir -p "$TMP/config"

fail() {
    echo "PUSH CONFIG SMOKE FAILED: $*" >&2
    exit 1
}

expect_ok() {
    local label="$1"
    shift
    if ! "$@"; then
        fail "$label"
    fi
}

expect_fail() {
    local label="$1"
    shift
    if "$@"; then
        fail "$label (expected a non-zero exit)"
    fi
}

write_empty_config() {
    cat > "$CONFIG" <<'JSON'
{
  "vapid": {
    "current": "test",
    "keys": {
      "test": {
        "public": "",
        "private": ""
      }
    }
  },
  "sub": "mailto:test@example.com",
  "default_ttl": 2419200,
  "notification": {
    "icon": "/images/ui/push/ravenest-notification-icon.png",
    "badge": "/images/ui/push/ravenest-notification-badge.png"
  }
}
JSON
}

echo "== empty keys fail the deploy gate"
write_empty_config
expect_fail "empty keys passed --require-keys" \
    python3 "$ROOT/tools/check_push_config.py" --config "$CONFIG" --require-keys

echo "== normal linter reports a warning, not an error"
python3 - "$CONFIG" "$ROOT/tools" <<'PY'
import json
import sys
from pathlib import Path

sys.path.insert(0, sys.argv[2])
from push_config import validate_push_config

data = json.loads(Path(sys.argv[1]).read_text(encoding="utf-8"))
result = validate_push_config(data, require_keys=False)
assert not result.errors, result.errors
assert result.warnings, "expected an empty-key warning"
PY

echo "== generator writes a usable keypair"
expect_ok "generator failed" \
    python3 "$ROOT/tools/generate_vapid_keys.py" \
        --config "$CONFIG" --key-id test --sub mailto:test@example.com
expect_ok "generated keys failed the deploy gate" \
    python3 "$ROOT/tools/check_push_config.py" --config "$CONFIG" --require-keys

echo "== delivery block validates"
python3 - "$CONFIG" <<'PY'
import json
import sys
from pathlib import Path

path = Path(sys.argv[1])
data = json.loads(path.read_text(encoding="utf-8"))
data["delivery"] = {
    "queue_capacity": 32,
    "worker_count": 2,
    "coalesce_high_water": 0.8,
    "max_event_age_seconds": 300,
    "max_attempts": 3,
    "backoff_seconds": [1, 2],
    "request_timeout_ms": 2000,
    "max_subscriptions_per_account": 4,
    "endpoint_max_length": 4096,
    "standard_push_domains": ["fcm.googleapis.com", "*.push.apple.com"],
    "allow_insecure_test_endpoints": True,
    "rate_limit": {
        "subscription_global_refill_per_second": 1,
        "subscription_global_burst": 2,
        "subscription_account_refill_per_second": 1,
        "subscription_account_burst": 2,
        "delivery_global_refill_per_second": 1,
        "delivery_global_burst": 2,
        "delivery_account_refill_per_second": 1,
        "delivery_account_burst": 2,
        "retry_after_seconds": 1,
        "max_deferrals": 1,
        "map_capacity": 16,
    },
}
path.write_text(json.dumps(data, indent=2) + "\n", encoding="utf-8")
PY
expect_ok "valid delivery block failed the normal linter" \
    python3 "$ROOT/tools/check_push_config.py" --config "$CONFIG"
expect_fail "test endpoint mode passed the production gate" \
    python3 "$ROOT/tools/check_push_config.py" --config "$CONFIG" --require-keys

echo "== malformed delivery block fails"
python3 - "$CONFIG" <<'PY'
import json
import sys
from pathlib import Path

path = Path(sys.argv[1])
data = json.loads(path.read_text(encoding="utf-8"))
data["delivery"]["worker_count"] = 0
path.write_text(json.dumps(data, indent=2) + "\n", encoding="utf-8")
PY
expect_fail "invalid worker_count passed" \
    python3 "$ROOT/tools/check_push_config.py" --config "$CONFIG"

echo "== invalid standard domain fails"
python3 - "$CONFIG" <<'PY'
import json
import sys
from pathlib import Path

path = Path(sys.argv[1])
data = json.loads(path.read_text(encoding="utf-8"))
data["delivery"]["worker_count"] = 2
data["delivery"]["standard_push_domains"] = ["*.example.com/path"]
path.write_text(json.dumps(data, indent=2) + "\n", encoding="utf-8")
PY
expect_fail "invalid standard domain passed" \
    python3 "$ROOT/tools/check_push_config.py" --config "$CONFIG"

python3 - "$CONFIG" <<'PY'
import json
import sys
from pathlib import Path

path = Path(sys.argv[1])
data = json.loads(path.read_text(encoding="utf-8"))
data["delivery"]["standard_push_domains"] = [
    "fcm.googleapis.com",
    "*.push.apple.com",
]
data["delivery"]["allow_insecure_test_endpoints"] = False
path.write_text(json.dumps(data, indent=2) + "\n", encoding="utf-8")
PY
expect_ok "restored delivery block failed" \
    python3 "$ROOT/tools/check_push_config.py" --config "$CONFIG" --require-keys

echo "== --dry-run redacts the private key and writes nothing"
DRY_CONFIG="$TMP/dry-run.json"
DRY_OUTPUT="$(python3 "$ROOT/tools/generate_vapid_keys.py" \
    --config "$DRY_CONFIG" --key-id dry --sub mailto:test@example.com --dry-run)"
case "$DRY_OUTPUT" in
    *'"private": "<redacted>"'*) ;;
    *) fail "--dry-run did not redact the private key" ;;
esac
[ ! -e "$DRY_CONFIG" ] || fail "--dry-run wrote $DRY_CONFIG"

echo "== --dry-run redacts every keyring entry"
DRY_SEEDED="$TMP/dry-seeded.json"
cat > "$DRY_SEEDED" <<'JSON'
{
  "vapid": {
    "current": "existing",
    "keys": {
      "existing": {
        "public": "public-existing",
        "private": "existing-secret-should-not-print"
      },
      "other": {
        "public": "public-other",
        "private": "other-secret-should-not-print"
      }
    }
  },
  "sub": "mailto:test@example.com",
  "default_ttl": 2419200,
  "notification": {
    "icon": "/images/ui/push/ravenest-notification-icon.png",
    "badge": "/images/ui/push/ravenest-notification-badge.png"
  }
}
JSON
DRY_SEEDED_OUTPUT="$(python3 "$ROOT/tools/generate_vapid_keys.py" \
    --config "$DRY_SEEDED" --key-id dry --sub mailto:test@example.com --dry-run)"
case "$DRY_SEEDED_OUTPUT" in
    *"existing-secret-should-not-print"* | *"other-secret-should-not-print"*)
        fail "--dry-run leaked a pre-existing private key"
        ;;
esac
REDACTED_COUNT="$(printf '%s' "$DRY_SEEDED_OUTPUT" | grep -c '"private": "<redacted>"' || true)"
[ "$REDACTED_COUNT" -ge 3 ] ||
    fail "--dry-run redacted $REDACTED_COUNT key(s), expected at least 3"

echo "== regeneration without --force is refused"
expect_fail "generator replaced a key without --force" \
    python3 "$ROOT/tools/generate_vapid_keys.py" \
        --config "$CONFIG" --key-id test --sub mailto:test@example.com

echo "== --force replaces the key"
expect_ok "generator --force failed" \
    python3 "$ROOT/tools/generate_vapid_keys.py" \
        --config "$CONFIG" --key-id test --sub mailto:test@example.com --force
expect_ok "forced keys failed the deploy gate" \
    python3 "$ROOT/tools/check_push_config.py" --config "$CONFIG" --require-keys

echo "== malformed key material fails"
python3 - "$CONFIG" <<'PY'
import json
import sys
from pathlib import Path

path = Path(sys.argv[1])
data = json.loads(path.read_text(encoding="utf-8"))
current = data["vapid"]["current"]
data["vapid"]["keys"][current]["private"] = "AAAA"
path.write_text(json.dumps(data, indent=2) + "\n", encoding="utf-8")
PY
expect_fail "short private key passed" \
    python3 "$ROOT/tools/check_push_config.py" --config "$CONFIG" --require-keys

echo "== missing current key fails"
python3 - "$CONFIG" <<'PY'
import json
import sys
from pathlib import Path

path = Path(sys.argv[1])
data = json.loads(path.read_text(encoding="utf-8"))
data["vapid"]["current"] = "missing"
path.write_text(json.dumps(data, indent=2) + "\n", encoding="utf-8")
PY
expect_fail "missing current key passed" \
    python3 "$ROOT/tools/check_push_config.py" --config "$CONFIG" --require-keys

echo "== rotation keeps a grace key and --leak removes old keys"
ROTATE_CONFIG="$TMP/rotate.json"
python3 "$ROOT/tools/generate_vapid_keys.py" \
    --config "$ROTATE_CONFIG" --key-id old --sub mailto:test@example.com
python3 - "$ROTATE_CONFIG" <<'PY'
import json
import sys
from pathlib import Path
path = Path(sys.argv[1])
data = json.loads(path.read_text(encoding="utf-8"))
data["notification"] = {
    "icon": "/images/ui/push/ravenest-notification-icon.png",
    "badge": "/images/ui/push/ravenest-notification-badge.png",
}
path.write_text(json.dumps(data, indent=2) + "\n", encoding="utf-8")
PY
python3 "$ROOT/tools/rotate_vapid_keys.py" \
    --config "$ROTATE_CONFIG" --key-id new --grace-days 182
python3 - "$ROTATE_CONFIG" <<'PY'
import json
import sys
from pathlib import Path
path = Path(sys.argv[1])
data = json.loads(path.read_text(encoding="utf-8"))
keys = data["vapid"]["keys"]
assert data["vapid"]["current"] == "new", data["vapid"]
assert "old" in keys and "new" in keys, keys
assert keys["old"].get("retire_at"), keys["old"]
PY
expect_ok "rotated grace keyring failed the deploy gate" \
    python3 "$ROOT/tools/check_push_config.py" --config "$ROTATE_CONFIG" --require-keys
python3 "$ROOT/tools/rotate_vapid_keys.py" \
    --config "$ROTATE_CONFIG" --key-id emergency --leak
python3 - "$ROTATE_CONFIG" <<'PY'
import json
import sys
from pathlib import Path
path = Path(sys.argv[1])
data = json.loads(path.read_text(encoding="utf-8"))
keys = data["vapid"]["keys"]
assert list(keys) == ["emergency"], keys
assert data["vapid"]["current"] == "emergency"
PY
expect_ok "leak-rotated keyring failed the deploy gate" \
    python3 "$ROOT/tools/check_push_config.py" --config "$ROTATE_CONFIG" --require-keys

echo "Push config smoke PASSED"
