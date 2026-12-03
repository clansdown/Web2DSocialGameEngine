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

expect_fail_contains() {
    local label="$1"
    local expected="$2"
    shift 2
    local output
    if output="$("$@" 2>&1)"; then
        fail "$label (expected a non-zero exit)"
    fi
    case "$output" in
        *"$expected"*) ;;
        *) fail "$label (output did not contain '$expected'): $output" ;;
    esac
}

expect_ok_contains() {
    local label="$1"
    local expected="$2"
    shift 2
    local output
    if ! output="$("$@" 2>&1)"; then
        fail "$label (expected success): $output"
    fi
    case "$output" in
        *"$expected"*) ;;
        *) fail "$label (output did not contain '$expected'): $output" ;;
    esac
}

assert_no_private_values() {
    local label="$1"
    local config_path="$2"
    local output_path="$3"
    python3 - "$label" "$config_path" "$output_path" <<'PY'
import json
import sys
from pathlib import Path

label, config_path, output_path = sys.argv[1:4]
data = json.loads(Path(config_path).read_text(encoding="utf-8"))
output = Path(output_path).read_text(encoding="utf-8")
secrets = []
vapid = data.get("vapid", {})
for entry in (vapid.get("keys") or {}).values():
    if isinstance(entry, dict) and isinstance(entry.get("private"), str):
        secrets.append(entry["private"])
for entry in vapid.get("archived") or []:
    if isinstance(entry, dict) and isinstance(entry.get("private"), str):
        secrets.append(entry["private"])
for secret in secrets:
    if secret and secret in output:
        raise SystemExit(f"{label}: private key material leaked into output")
PY
}

make_two_key_config() {
    local path="$1"
    python3 - "$path" "$ROOT/tools" <<'PY'
import json
import sys
from pathlib import Path

path = Path(sys.argv[1])
sys.path.insert(0, sys.argv[2])
from generate_vapid_keys import _b64url_encode, generate_p256_keypair

keys = {}
for key_id in ("current", "grace"):
    pair = generate_p256_keypair()
    keys[key_id] = {
        "public": _b64url_encode(pair.public_key),
        "private": _b64url_encode(pair.private_key),
        "created_at": 1700000000,
    }
data = {
    "vapid": {"current": "current", "keys": keys},
    "sub": "mailto:test@example.com",
    "default_ttl": 2419200,
    "notification": {
        "icon": "/images/ui/push/ravenest-notification-icon.png",
        "badge": "/images/ui/push/ravenest-notification-badge.png",
    },
}
path.write_text(json.dumps(data, indent=2) + "\n", encoding="utf-8")
PY
}

corrupt_public_for_key() {
    local path="$1"
    local key_id="$2"
    python3 - "$path" "$key_id" "$ROOT/tools" <<'PY'
import json
import sys
from pathlib import Path

path = Path(sys.argv[1])
key_id = sys.argv[2]
sys.path.insert(0, sys.argv[3])
from generate_vapid_keys import _b64url_encode, generate_p256_keypair

data = json.loads(path.read_text(encoding="utf-8"))
pair = generate_p256_keypair()
data["vapid"]["keys"][key_id]["public"] = _b64url_encode(pair.public_key)
path.write_text(json.dumps(data, indent=2) + "\n", encoding="utf-8")
PY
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

echo "== deep verification detects a mismatched current keypair"
MISMATCH="$TMP/mismatch.json"
python3 "$ROOT/tools/generate_vapid_keys.py" \
    --config "$MISMATCH" --key-id mismatch --sub mailto:test@example.com
CURRENT_ID="$(python3 - "$MISMATCH" <<'PY'
import json
import sys
from pathlib import Path
print(json.loads(Path(sys.argv[1]).read_text(encoding="utf-8"))["vapid"]["current"])
PY
)"
corrupt_public_for_key "$MISMATCH" "$CURRENT_ID"
expect_fail_contains "mismatched current passed" \
    "public key does not match private scalar" \
    python3 "$ROOT/tools/check_push_config.py" --config "$MISMATCH" --require-keys
expect_fail_contains "mismatched current did not print repair hint" \
    "--repair" \
    python3 "$ROOT/tools/check_push_config.py" --config "$MISMATCH" --require-keys
MISMATCH_JSON="$(python3 "$ROOT/tools/check_push_config.py" \
    --config "$MISMATCH" --json --require-keys 2>/dev/null || true)"
python3 - "$MISMATCH_JSON" "$CURRENT_ID" <<'PY'
import json
import sys
result = json.loads(sys.argv[1])
assert result["ok"] is False, result
assert result["repair_required"] is True, result
assert sys.argv[2] in result["invalid_key_ids"], result
PY
python3 - "$MISMATCH" "$ROOT/tools" "$CURRENT_ID" <<'PY'
import json
import sys
from pathlib import Path
sys.path.insert(0, sys.argv[2])
from push_config import validate_push_config
data = json.loads(Path(sys.argv[1]).read_text(encoding="utf-8"))
structural = validate_push_config(data, require_keys=False)
assert not structural.errors, structural.errors
deep = validate_push_config(data, require_keys=False, verify_keypairs=True)
assert deep.errors, "deep validation accepted a mismatched pair"
assert sys.argv[3] in deep.invalid_active_key_ids, deep.invalid_active_key_ids
PY
echo "== repair archives the mismatched current key"
expect_ok_contains "repair current mismatch failed" \
    "archived invalid key(s)" \
    python3 "$ROOT/tools/generate_vapid_keys.py" --config "$MISMATCH" --repair
expect_ok "repaired current mismatch failed the deploy gate" \
    python3 "$ROOT/tools/check_push_config.py" --config "$MISMATCH" --require-keys
python3 - "$MISMATCH" "$CURRENT_ID" <<'PY'
import json
import sys
from pathlib import Path
data = json.loads(Path(sys.argv[1]).read_text(encoding="utf-8"))
vapid = data["vapid"]
old_id = sys.argv[2]
assert vapid["current"] != old_id, vapid
assert old_id not in vapid["keys"], vapid["keys"]
archived = vapid.get("archived") or []
record = next((entry for entry in archived if entry.get("key_id") == old_id), None)
assert record is not None, archived
assert record.get("reason") == "public_private_mismatch", record
assert record.get("public") and record.get("private"), record
assert len(vapid["keys"]) == 1, vapid["keys"]
PY
BEFORE_REPAIR="$(sha256sum "$MISMATCH")"
expect_ok_contains "no-op repair did not report clean state" \
    "no invalid VAPID keys to archive" \
    python3 "$ROOT/tools/generate_vapid_keys.py" --config "$MISMATCH" --repair
AFTER_REPAIR="$(sha256sum "$MISMATCH")"
[ "$BEFORE_REPAIR" = "$AFTER_REPAIR" ] ||
    fail "no-op repair changed the config file"
DRY_OUT="$TMP/dry-repair.out"
python3 "$ROOT/tools/generate_vapid_keys.py" \
    --config "$MISMATCH" --key-id dry-repair-check --dry-run \
    >"$DRY_OUT" 2>&1
assert_no_private_values "deep dry-run" "$MISMATCH" "$DRY_OUT"
grep -q '<redacted>' "$DRY_OUT" ||
    fail "deep dry-run did not redact private keys"

echo "== grace-key mismatch archives only the grace key"
GRACE="$TMP/grace.json"
make_two_key_config "$GRACE"
corrupt_public_for_key "$GRACE" grace
expect_fail_contains "mismatched grace key passed" \
    "public key does not match private scalar" \
    python3 "$ROOT/tools/check_push_config.py" --config "$GRACE" --require-keys
expect_ok "repair grace mismatch failed" \
    python3 "$ROOT/tools/generate_vapid_keys.py" --config "$GRACE" --repair
python3 - "$GRACE" <<'PY'
import json
import sys
from pathlib import Path
data = json.loads(Path(sys.argv[1]).read_text(encoding="utf-8"))
vapid = data["vapid"]
assert vapid["current"] == "current", vapid
assert list(vapid["keys"]) == ["current"], vapid["keys"]
record = next(
    entry for entry in vapid["archived"] if entry["key_id"] == "grace"
)
assert record["reason"] == "public_private_mismatch", record
assert record["public"] and record["private"], record
PY
expect_ok "repaired grace mismatch failed the deploy gate" \
    python3 "$ROOT/tools/check_push_config.py" --config "$GRACE" --require-keys

echo "== partial key archives only the valid field"
PARTIAL="$TMP/partial.json"
make_two_key_config "$PARTIAL"
python3 - "$PARTIAL" <<'PY'
import json
import sys
from pathlib import Path
path = Path(sys.argv[1])
data = json.loads(path.read_text(encoding="utf-8"))
data["vapid"]["keys"]["grace"]["public"] = ""
path.write_text(json.dumps(data, indent=2) + "\n", encoding="utf-8")
PY
expect_fail "partial key passed" \
    python3 "$ROOT/tools/check_push_config.py" --config "$PARTIAL" --require-keys
expect_ok "repair partial key failed" \
    python3 "$ROOT/tools/generate_vapid_keys.py" --config "$PARTIAL" --repair
python3 - "$PARTIAL" <<'PY'
import json
import sys
from pathlib import Path
data = json.loads(Path(sys.argv[1]).read_text(encoding="utf-8"))
record = next(
    entry for entry in data["vapid"]["archived"] if entry["key_id"] == "grace"
)
assert record["reason"] == "partial_keypair", record
assert "public" not in record, record
assert record.get("private"), record
assert list(data["vapid"]["keys"]) == ["current"], data["vapid"]["keys"]
PY
expect_ok "repaired partial key failed the deploy gate" \
    python3 "$ROOT/tools/check_push_config.py" --config "$PARTIAL" --require-keys

echo "== active/archive key-id collision is repaired"
COLLISION="$TMP/collision.json"
cp "$MISMATCH" "$COLLISION"
ARCHIVED_ID="$(python3 - "$COLLISION" <<'PY'
import json
import sys
from pathlib import Path
data = json.loads(Path(sys.argv[1]).read_text(encoding="utf-8"))
print(data["vapid"]["archived"][0]["key_id"])
PY
)"
python3 - "$COLLISION" "$ARCHIVED_ID" "$ROOT/tools" <<'PY'
import json
import sys
from pathlib import Path
path = Path(sys.argv[1])
sys.path.insert(0, sys.argv[3])
from generate_vapid_keys import _b64url_encode, generate_p256_keypair
data = json.loads(path.read_text(encoding="utf-8"))
pair = generate_p256_keypair()
data["vapid"]["keys"][sys.argv[2]] = {
    "public": _b64url_encode(pair.public_key),
    "private": _b64url_encode(pair.private_key),
    "created_at": 1700000000,
}
path.write_text(json.dumps(data, indent=2) + "\n", encoding="utf-8")
PY
expect_fail_contains "active/archive collision passed" \
    "also appears in archive" \
    python3 "$ROOT/tools/check_push_config.py" --config "$COLLISION" --require-keys
expect_ok "repair collision failed" \
    python3 "$ROOT/tools/generate_vapid_keys.py" --config "$COLLISION" --repair
python3 - "$COLLISION" "$ARCHIVED_ID" <<'PY'
import json
import sys
from pathlib import Path
data = json.loads(Path(sys.argv[1]).read_text(encoding="utf-8"))
vapid = data["vapid"]
assert sys.argv[2] not in vapid["keys"], vapid["keys"]
collisions = [
    entry for entry in vapid["archived"] if entry["key_id"] == sys.argv[2]
]
assert len(collisions) >= 2, collisions
assert any(entry["reason"] == "archived_key_id_reused" for entry in collisions), collisions
PY
expect_ok "repaired collision failed the deploy gate" \
    python3 "$ROOT/tools/check_push_config.py" --config "$COLLISION" --require-keys

echo "== malformed archive is not silently repaired"
BAD_ARCHIVE="$TMP/bad_archive.json"
cp "$MISMATCH" "$BAD_ARCHIVE"
python3 - "$BAD_ARCHIVE" <<'PY'
import json
import sys
from pathlib import Path
path = Path(sys.argv[1])
data = json.loads(path.read_text(encoding="utf-8"))
data["vapid"]["archived"] = {}
path.write_text(json.dumps(data, indent=2) + "\n", encoding="utf-8")
PY
expect_fail_contains "malformed archive passed" \
    "vapid.archived must be an array" \
    python3 "$ROOT/tools/check_push_config.py" --config "$BAD_ARCHIVE" --require-keys
BEFORE_BAD_ARCHIVE="$(sha256sum "$BAD_ARCHIVE")"
expect_fail_contains "repair accepted malformed archive" \
    "vapid.archived must be an array" \
    python3 "$ROOT/tools/generate_vapid_keys.py" --config "$BAD_ARCHIVE" --repair
AFTER_BAD_ARCHIVE="$(sha256sum "$BAD_ARCHIVE")"
[ "$BEFORE_BAD_ARCHIVE" = "$AFTER_BAD_ARCHIVE" ] ||
    fail "repair modified a malformed archive"

echo "== normal linter is structural; deploy gate is deep"
python3 - "$ROOT/tools" "$MISMATCH" <<'PY'
import json
import sys
from pathlib import Path
sys.path.insert(0, sys.argv[1])
from push_config import validate_push_config
data = json.loads(Path(sys.argv[2]).read_text(encoding="utf-8"))
# The repaired config is valid; make a structural-only mismatch copy in memory.
current = data["vapid"]["current"]
other = data["vapid"]["archived"][0]["public"]
data["vapid"]["keys"][current]["public"] = other
structural = validate_push_config(data, require_keys=False)
assert not structural.errors, structural.errors
deep = validate_push_config(data, require_keys=False, verify_keypairs=True)
assert deep.errors, "deep validation accepted a mismatched pair"
PY

echo "== rotation refuses invalid active keys"
ROTATE_BAD="$TMP/rotate_bad.json"
make_two_key_config "$ROTATE_BAD"
corrupt_public_for_key "$ROTATE_BAD" grace
BEFORE_ROTATE_BAD="$(sha256sum "$ROTATE_BAD")"
expect_fail_contains "rotation accepted an invalid key" \
    "--repair" \
    python3 "$ROOT/tools/rotate_vapid_keys.py" --config "$ROTATE_BAD" --key-id next
AFTER_ROTATE_BAD="$(sha256sum "$ROTATE_BAD")"
[ "$BEFORE_ROTATE_BAD" = "$AFTER_ROTATE_BAD" ] ||
    fail "rotation modified a config containing invalid keys"

echo "== leak rotation deletes old keys and preserves the archive"
LEAK="$TMP/leak.json"
cp "$MISMATCH" "$LEAK"
python3 "$ROOT/tools/rotate_vapid_keys.py" \
    --config "$LEAK" --key-id emergency --leak
python3 - "$LEAK" <<'PY'
import json
import sys
from pathlib import Path
data = json.loads(Path(sys.argv[1]).read_text(encoding="utf-8"))
vapid = data["vapid"]
assert list(vapid["keys"]) == ["emergency"], vapid["keys"]
assert vapid["archived"], "leak rotation removed the archive"
PY
expect_ok "leak-rotated config failed the deploy gate" \
    python3 "$ROOT/tools/check_push_config.py" --config "$LEAK" --require-keys

echo "Push config smoke PASSED"
