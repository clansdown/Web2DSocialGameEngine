#!/usr/bin/env python3
"""Generate or check the Web Push VAPID keypair in game/config/push.json.

The generated private key is a deployment secret.  This tool never prints it:
only the key id and a short public-key fingerprint are shown.  All backend
instances must receive the same push.json contents; generate once and deploy
that file everywhere.

Usage:
    python3 tools/generate_vapid_keys.py
    python3 tools/generate_vapid_keys.py --key-id dev --sub mailto:dev@localhost
    python3 tools/generate_vapid_keys.py --force --key-id prod --sub mailto:ops@example.com
    python3 tools/generate_vapid_keys.py --check
    python3 tools/generate_vapid_keys.py --dry-run

Exit codes:
    0: Success (or check passed)
    1: Configuration error, existing key without --force, or check failed
"""

from __future__ import annotations

import argparse
import base64
import json
import os
import re
import subprocess
import sys
import tempfile
from dataclasses import dataclass
from pathlib import Path
from typing import Any, Final

from push_config import (
    DEFAULT_SUB,
    DEFAULT_TTL,
    PRIVATE_KEY_BYTES,
    PUBLIC_KEY_BYTES,
    PushConfigError,
    load_push_config,
    missing_keys_command,
    validate_push_config,
)

DEFAULT_CONFIG_PATH: Final[Path] = Path("game/config/push.json")
DEFAULT_NOTIFICATION_ICON: Final[str] = "/images/ui/push/ravenest-notification-icon.png"
DEFAULT_NOTIFICATION_BADGE: Final[str] = "/images/ui/push/ravenest-notification-badge.png"


@dataclass
class GeneratedKeyPair:
    """Raw P-256 key material."""

    public_key: bytes
    private_key: bytes


def _openssl(args: list[str]) -> subprocess.CompletedProcess[str]:
    """Run an OpenSSL command with normalized error reporting."""
    try:
        return subprocess.run(
            ["openssl", *args],
            check=True,
            capture_output=True,
            text=True,
        )
    except FileNotFoundError as error:
        raise PushConfigError(
            "openssl was not found; install OpenSSL to generate VAPID keys"
        ) from error
    except subprocess.CalledProcessError as error:
        detail = (error.stderr or error.stdout or "").strip()
        raise PushConfigError(f"openssl failed: {detail or error.returncode}") from error


def _extract_hex_section(text: str, label: str) -> bytes:
    """Extract a colon-separated hex block from ``openssl ec -text`` output."""
    lines = text.splitlines()
    start: int | None = None
    for index, line in enumerate(lines):
        if line.strip() == label:
            start = index + 1
            break
    if start is None:
        raise PushConfigError(f"openssl output is missing the '{label}' section")

    chunks: list[str] = []
    for line in lines[start:]:
        stripped = line.strip()
        if not stripped:
            break
        if not re.fullmatch(r"[0-9a-fA-F:]+", stripped):
            break
        chunks.append(stripped.replace(":", ""))
    if not chunks:
        raise PushConfigError(f"openssl output has an empty '{label}' section")
    try:
        return bytes.fromhex("".join(chunks))
    except ValueError as error:
        raise PushConfigError(f"openssl output has invalid hex in '{label}'") from error


def generate_p256_keypair() -> GeneratedKeyPair:
    """Generate an uncompressed P-256 public key and 32-byte private scalar."""
    with tempfile.TemporaryDirectory(prefix="ravenest-vapid-") as temp_dir:
        key_path = Path(temp_dir) / "private.pem"
        _openssl(
            [
                "ecparam",
                "-name",
                "prime256v1",
                "-genkey",
                "-noout",
                "-out",
                str(key_path),
            ]
        )
        output = _openssl(["ec", "-in", str(key_path), "-text", "-noout"]).stdout

    public_key = _extract_hex_section(output, "pub:")
    private_key = _extract_hex_section(output, "priv:")
    if len(public_key) != PUBLIC_KEY_BYTES:
        raise PushConfigError(
            f"generated public key is {len(public_key)} bytes, expected {PUBLIC_KEY_BYTES}"
        )
    if public_key[0] != 0x04:
        raise PushConfigError("generated public key is not an uncompressed P-256 point")
    if len(private_key) != PRIVATE_KEY_BYTES:
        raise PushConfigError(
            f"generated private key is {len(private_key)} bytes, expected {PRIVATE_KEY_BYTES}"
        )
    return GeneratedKeyPair(public_key=public_key, private_key=private_key)


def _b64url_encode(value: bytes) -> str:
    """Encode bytes as unpadded base64url."""
    return base64.urlsafe_b64encode(value).rstrip(b"=").decode("ascii")


def _load_existing(path: Path) -> dict[str, Any]:
    """Load an existing config, or return an empty object when absent."""
    if not path.exists():
        return {}
    return load_push_config(path)


def _selected_key_has_material(config: dict[str, Any], key_id: str) -> bool:
    """Return true when the selected key already contains non-empty material."""
    vapid = config.get("vapid")
    if not isinstance(vapid, dict):
        return False
    keys = vapid.get("keys")
    if not isinstance(keys, dict):
        return False
    entry = keys.get(key_id)
    if not isinstance(entry, dict):
        return False
    return bool(str(entry.get("public", "")).strip() and str(entry.get("private", "")).strip())


def build_updated_config(
    existing: dict[str, Any],
    key_id: str,
    key_pair: GeneratedKeyPair,
    sub: str,
    ttl: int,
) -> dict[str, Any]:
    """Return a push config with the selected key replaced.

    Args:
        existing: Previously parsed config, or an empty object.
        key_id: Keyring id to write.
        key_pair: Raw generated key material.
        sub: VAPID contact URI.
        ttl: Default push TTL in seconds.

    Returns:
        A new config object ready to serialize.
    """
    config: dict[str, Any] = dict(existing)
    vapid = config.get("vapid")
    if not isinstance(vapid, dict):
        vapid = {}
    keys = vapid.get("keys")
    if not isinstance(keys, dict):
        keys = {}

    keys[key_id] = {
        "public": _b64url_encode(key_pair.public_key),
        "private": _b64url_encode(key_pair.private_key),
    }
    vapid["current"] = key_id
    vapid["keys"] = keys
    config["vapid"] = vapid
    config["sub"] = sub
    config["default_ttl"] = ttl
    notification = config.get("notification")
    if not isinstance(notification, dict):
        notification = {}
    notification.setdefault("icon", DEFAULT_NOTIFICATION_ICON)
    notification.setdefault("badge", DEFAULT_NOTIFICATION_BADGE)
    config["notification"] = notification
    return config


def write_config_atomic(path: Path, data: dict[str, Any]) -> None:
    """Write the config atomically with a private file mode."""
    path.parent.mkdir(parents=True, exist_ok=True)
    file_descriptor, temporary_name = tempfile.mkstemp(
        prefix=f".{path.name}.",
        suffix=".tmp",
        dir=str(path.parent),
        text=True,
    )
    try:
        with os.fdopen(file_descriptor, "w", encoding="utf-8") as output:
            json.dump(data, output, indent=2)
            output.write("\n")
            output.flush()
            os.fsync(output.fileno())
        os.chmod(temporary_name, 0o600)
        os.replace(temporary_name, path)
    finally:
        try:
            os.unlink(temporary_name)
        except FileNotFoundError:
            pass


def redact_config_for_display(config: dict[str, Any]) -> dict[str, Any]:
    """Return a copy safe to print: every private key is redacted."""
    preview = json.loads(json.dumps(config))
    vapid = preview.get("vapid")
    if isinstance(vapid, dict):
        keys = vapid.get("keys")
        if isinstance(keys, dict):
            for entry in keys.values():
                if isinstance(entry, dict):
                    entry["private"] = "<redacted>"
    return preview


def check_only(path: Path) -> int:
    """Validate an existing config and print a deploy-safe summary."""
    try:
        data = load_push_config(path)
    except PushConfigError as error:
        print(f"error: {error}", file=sys.stderr)
        print(f"generate keys with: {missing_keys_command(path)}", file=sys.stderr)
        return 1

    result = validate_push_config(data, require_keys=True)
    for warning in result.warnings:
        print(f"warning: {warning}", file=sys.stderr)
    for error in result.errors:
        print(f"error: {error}", file=sys.stderr)
    if result.errors:
        print(f"generate keys with: {missing_keys_command(path, result.key_id or 'prod')}",
              file=sys.stderr)
        return 1

    print(
        f"push config: key_id={result.key_id} "
        f"public_sha256={result.public_fingerprint}  OK"
    )
    return 0


def parse_args() -> argparse.Namespace:
    """Parse command line arguments."""
    parser = argparse.ArgumentParser(
        prog="generate_vapid_keys.py",
        description="Generate or check Web Push VAPID keys in game/config/push.json",
        formatter_class=argparse.RawDescriptionHelpFormatter,
        epilog="""
Examples:
  python3 tools/generate_vapid_keys.py
  python3 tools/generate_vapid_keys.py --key-id dev --sub mailto:dev@localhost
  python3 tools/generate_vapid_keys.py --force --key-id prod --sub mailto:ops@example.com
  python3 tools/generate_vapid_keys.py --check
  python3 tools/generate_vapid_keys.py --dry-run

The private key is written to the gitignored game/config/push.json and is never
printed. Generate once and deploy the same file to every backend instance.
        """,
    )
    parser.add_argument(
        "--config",
        type=Path,
        default=DEFAULT_CONFIG_PATH,
        help=f"push.json path (default: {DEFAULT_CONFIG_PATH})",
    )
    parser.add_argument(
        "--key-id",
        default="",
        help="keyring id to generate (default: existing vapid.current or 'default')",
    )
    parser.add_argument(
        "--sub",
        default="",
        help="VAPID contact URI (default: existing sub or mailto:admin@example.com)",
    )
    parser.add_argument(
        "--ttl",
        type=int,
        default=0,
        help="default push TTL in seconds (default: existing value or 2419200)",
    )
    parser.add_argument(
        "--force",
        action="store_true",
        help="replace an existing selected keypair",
    )
    parser.add_argument(
        "--check",
        action="store_true",
        help="validate the existing config without generating keys",
    )
    parser.add_argument(
        "--dry-run",
        action="store_true",
        help="print the resulting JSON without writing the config",
    )
    return parser.parse_args()


def main() -> int:
    """Run the generator or checker."""
    args = parse_args()

    if args.check:
        return check_only(args.config)

    try:
        existing = _load_existing(args.config)
    except PushConfigError as error:
        print(f"error: {error}", file=sys.stderr)
        return 1

    vapid = existing.get("vapid")
    existing_key_id = ""
    if isinstance(vapid, dict) and isinstance(vapid.get("current"), str):
        existing_key_id = vapid["current"]

    key_id = args.key_id or existing_key_id or "default"
    if _selected_key_has_material(existing, key_id) and not args.force:
        print(
            f"error: vapid key '{key_id}' already has material in {args.config}; "
            "use --force to replace it",
            file=sys.stderr,
        )
        return 1

    existing_sub = existing.get("sub")
    if isinstance(existing_sub, str) and existing_sub:
        default_sub = existing_sub
    else:
        default_sub = DEFAULT_SUB
    sub = args.sub or default_sub
    if not (sub.startswith("mailto:") or sub.startswith("https://")):
        print("error: --sub must be a mailto: or https:// URI", file=sys.stderr)
        return 1

    existing_ttl = existing.get("default_ttl")
    if (isinstance(existing_ttl, int) and not isinstance(existing_ttl, bool)
            and existing_ttl > 0):
        default_ttl = existing_ttl
    else:
        default_ttl = DEFAULT_TTL
    ttl = args.ttl or default_ttl

    try:
        key_pair = generate_p256_keypair()
    except PushConfigError as error:
        print(f"error: {error}", file=sys.stderr)
        return 1

    config = build_updated_config(existing, key_id, key_pair, sub, ttl)
    result = validate_push_config(config, require_keys=True)
    if result.errors:
        for error in result.errors:
            print(f"error: {error}", file=sys.stderr)
        return 1

    if args.dry_run:
        print(json.dumps(redact_config_for_display(config), indent=2))
        return 0

    try:
        write_config_atomic(args.config, config)
    except OSError as error:
        print(f"error: cannot write {args.config}: {error}", file=sys.stderr)
        return 1

    print(f"wrote {args.config}")
    print(f"  key_id: {result.key_id}")
    print(f"  public_sha256: {result.public_fingerprint}")
    print("  deploy this exact file to every backend instance; do not commit it")
    return 0


if __name__ == "__main__":
    sys.exit(main())
