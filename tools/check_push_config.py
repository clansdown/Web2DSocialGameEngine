#!/usr/bin/env python3
"""Validate the Web Push VAPID config before a server deploy.

This is the hard deploy gate used by ``tools/install.sh``.  It checks that
every active keyring entry has usable public/private material and, when both
fields are present, that the public key matches the private scalar.
``--require-keys`` turns empty keys into errors; without it the checker only
reports warnings. Invalid active keys are reported with the exact
``generate_vapid_keys.py --repair`` command.

Usage:
    python3 tools/check_push_config.py
    python3 tools/check_push_config.py --require-keys
    python3 tools/check_push_config.py --config game/config/push.json --json

Exit codes:
    0: Valid (warnings may be present unless --require-keys is set)
    1: Invalid or missing required keys
    2: Usage error
"""

from __future__ import annotations

import argparse
import json
import sys
from pathlib import Path
from typing import Final

from push_config import (
    PushConfigError,
    load_push_config,
    missing_keys_command,
    repair_keys_command,
    validate_push_config,
)

DEFAULT_CONFIG_PATH: Final[Path] = Path("game/config/push.json")


def parse_args() -> argparse.Namespace:
    """Parse command line arguments."""
    parser = argparse.ArgumentParser(
        prog="check_push_config.py",
        description="Validate Web Push VAPID keys in game/config/push.json",
        formatter_class=argparse.RawDescriptionHelpFormatter,
        epilog="""
Examples:
  python3 tools/check_push_config.py
  python3 tools/check_push_config.py --require-keys
  python3 tools/check_push_config.py --config game/config/push.json --json

The checker never prints private key material.
        """,
    )
    parser.add_argument(
        "--config",
        type=Path,
        default=DEFAULT_CONFIG_PATH,
        help=f"push.json path (default: {DEFAULT_CONFIG_PATH})",
    )
    parser.add_argument(
        "--require-keys",
        action="store_true",
        help="treat empty selected public/private keys as errors",
    )
    parser.add_argument(
        "--json",
        action="store_true",
        help="print the validation result as JSON",
    )
    parser.add_argument(
        "--quiet",
        action="store_true",
        help="suppress the success line",
    )
    return parser.parse_args()


def main() -> int:
    """Validate the config and return a process exit code."""
    args = parse_args()

    try:
        data = load_push_config(args.config)
    except PushConfigError as error:
        if args.json:
            print(json.dumps({
                "ok": False,
                "error": str(error),
                "config": str(args.config),
            }))
        else:
            print(f"error: {error}", file=sys.stderr)
            print(f"generate keys with: {missing_keys_command(args.config)}", file=sys.stderr)
        return 1

    result = validate_push_config(
        data, require_keys=args.require_keys, verify_keypairs=True
    )

    if args.json:
        print(json.dumps({
            "ok": result.ok,
            "key_id": result.key_id,
            "public_sha256": result.public_fingerprint,
            "repair_required": result.repair_required,
            "archive_invalid": result.archive_invalid,
            "invalid_key_ids": result.invalid_active_key_ids,
            "archived_key_ids": result.archived_key_ids,
            "archived_key_id_collisions": result.archived_key_id_collisions,
            "errors": result.errors,
            "warnings": result.warnings,
            "config": str(args.config),
        }))
    else:
        for warning in result.warnings:
            print(f"warning: {warning}", file=sys.stderr)
        for error in result.errors:
            print(f"error: {error}", file=sys.stderr)
        if not result.ok:
            if result.archive_invalid:
                print(
                    "fix the reported vapid.archived errors and rerun",
                    file=sys.stderr,
                )
            elif result.repair_required:
                print(
                    f"repair with: {repair_keys_command(args.config)}",
                    file=sys.stderr,
                )
            else:
                print(
                    "generate keys with: "
                    f"{missing_keys_command(args.config, result.key_id or 'prod')}",
                    file=sys.stderr,
                )
        elif not args.quiet:
            print(
                f"push config: key_id={result.key_id} "
                f"public_sha256={result.public_fingerprint or 'unconfigured'}  OK"
            )

    return 0 if result.ok else 1


if __name__ == "__main__":
    try:
        sys.exit(main())
    except KeyboardInterrupt:
        sys.exit(2)
