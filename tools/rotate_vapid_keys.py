#!/usr/bin/env python3
"""Rotate the Web Push VAPID keyring without user intervention.

Normal rotation keeps the previous key for a grace period so existing browser
subscriptions continue to receive notifications until their next app-load sync.
It refuses to run while any active keypair is invalid and points at
``generate_vapid_keys.py --repair``. An emergency (``--leak``) rotation deletes
all old keys immediately.

Usage:
    python3 tools/rotate_vapid_keys.py
    python3 tools/rotate_vapid_keys.py --key-id prod_2027 --grace-days 182
    python3 tools/rotate_vapid_keys.py --leak --key-id prod_emergency
    python3 tools/rotate_vapid_keys.py --prune-retired

Exit codes:
    0: success
    1: configuration/argument error
    2: usage error
"""

from __future__ import annotations

import argparse
import sys
import time
from datetime import datetime, timezone
from pathlib import Path
from typing import Any

from generate_vapid_keys import (
    _b64url_encode,
    generate_p256_keypair,
    write_config_atomic,
)
from push_config import (
    DEFAULT_SUB,
    DEFAULT_TTL,
    PushConfigError,
    load_push_config,
    missing_keys_command,
    public_key_fingerprint,
    repair_keys_command,
    validate_push_config,
)

DEFAULT_CONFIG_PATH = Path("game/config/push.json")


def parse_args() -> argparse.Namespace:
    parser = argparse.ArgumentParser(
        prog="rotate_vapid_keys.py",
        description="Rotate the Web Push VAPID keyring in push.json",
    )
    parser.add_argument("--config", type=Path, default=DEFAULT_CONFIG_PATH)
    parser.add_argument("--key-id", default="")
    parser.add_argument("--sub", default="")
    parser.add_argument("--grace-days", type=int, default=182)
    parser.add_argument("--leak", action="store_true",
                        help="remove all old keys immediately")
    parser.add_argument("--prune-retired", action="store_true",
                        help="remove keys whose retire_at has passed")
    parser.add_argument("--force", action="store_true",
                        help="replace an existing key id")
    parser.add_argument("--dry-run", action="store_true")
    return parser.parse_args()


def ensure_active_keys_valid(data: dict[str, Any], path: Path) -> bool:
    """Refuse rotation while any active keypair is missing or mismatched."""
    result = validate_push_config(
        data, require_keys=True, verify_keypairs=True
    )
    for warning in result.warnings:
        print(f"warning: {warning}", file=sys.stderr)
    for error in result.errors:
        print(f"error: {error}", file=sys.stderr)
    if result.errors:
        if result.archive_invalid:
            print(
                "fix the reported vapid.archived errors and rerun",
                file=sys.stderr,
            )
        elif result.repair_required:
            print(f"repair with: {repair_keys_command(path)}", file=sys.stderr)
        else:
            print(
                "generate keys with: "
                f"{missing_keys_command(path, result.key_id or 'prod')}",
                file=sys.stderr,
            )
        return False
    return True


def write_config(path: Path, data: dict[str, Any], dry_run: bool) -> None:
    if dry_run:
        # Never print private key material, even in a dry run.
        print(f"dry-run: would write {path}")
        return
    write_config_atomic(path, data)


def main() -> int:
    args = parse_args()
    if args.grace_days < 0:
        print("error: --grace-days must be non-negative", file=sys.stderr)
        return 2
    try:
        data = load_push_config(args.config)
    except PushConfigError as error:
        print(f"error: {error}", file=sys.stderr)
        return 1

    vapid = data.get("vapid")
    if not isinstance(vapid, dict):
        print("error: push.json has no vapid object", file=sys.stderr)
        return 1
    keys = vapid.get("keys")
    if not isinstance(keys, dict):
        print("error: vapid.keys must be an object", file=sys.stderr)
        return 1
    current = vapid.get("current")
    if not isinstance(current, str):
        current = ""

    if not args.leak and not ensure_active_keys_valid(data, args.config):
        return 1

    now = int(time.time())
    if args.prune_retired:
        retained = {}
        for key_id, entry in keys.items():
            if key_id == current:
                retained[key_id] = entry
                continue
            retire_at = entry.get("retire_at") if isinstance(entry, dict) else None
            if isinstance(retire_at, int) and retire_at <= now:
                continue
            retained[key_id] = entry
        if retained == keys:
            print("no retired keys to prune")
            return 0
        vapid["keys"] = retained
        write_config(args.config, data, args.dry_run)
        print(f"pruned retired keys; kept {len(retained)}")
        return 0

    year = datetime.now(timezone.utc).year
    key_id = args.key_id or f"prod_{year}"
    if key_id in keys and not args.force:
        print(f"error: key id already exists: {key_id}", file=sys.stderr)
        return 1

    generated = generate_p256_keypair()
    public_key = _b64url_encode(generated.public_key)
    private_key = _b64url_encode(generated.private_key)

    if not args.leak:
        for old_id, entry in list(keys.items()):
            if old_id == key_id or not isinstance(entry, dict):
                continue
            if not entry.get("retire_at"):
                entry["retire_at"] = now + args.grace_days * 86400
    else:
        keys = {
            old_id: entry for old_id, entry in keys.items()
            if old_id == key_id
        }

    keys[key_id] = {
        "public": public_key,
        "private": private_key,
        "created_at": now,
    }
    vapid["keys"] = keys
    vapid["current"] = key_id
    data.setdefault("sub", args.sub or DEFAULT_SUB)
    data.setdefault("default_ttl", DEFAULT_TTL)
    if args.sub:
        data["sub"] = args.sub

    write_config(args.config, data, args.dry_run)
    print(
        f"rotated key_id={key_id} public_sha256="
        f"{public_key_fingerprint(generated.public_key)}"
        + (" (leak mode)" if args.leak else "")
    )
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except KeyboardInterrupt:
        sys.exit(2)
