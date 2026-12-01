#!/usr/bin/env python3
"""Validate the Web Push VAPID config before a server deploy.

This is the hard deploy gate used by ``tools/install.sh``.  It checks that the
selected keyring entry has usable public/private material.  ``--require-keys``
turns empty keys into errors; without it the checker only reports warnings.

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

    result = validate_push_config(data, require_keys=args.require_keys)

    if args.json:
        print(json.dumps({
            "ok": result.ok,
            "key_id": result.key_id,
            "public_sha256": result.public_fingerprint,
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
