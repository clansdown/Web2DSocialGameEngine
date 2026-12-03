#!/usr/bin/env python3
"""Shared Web Push VAPID config validation helpers.

The server loads ``game/config/push.json`` at startup and on SIGHUP.  This
module is the single validation path used by the config linter, the generator,
and the deploy-time checker so all readers agree on what "configured" means.

The VAPID private key is a deployment secret.  It is stored in the gitignored
``game/`` content tree and must never be printed by tooling or logs.
"""

from __future__ import annotations

import base64
import hashlib
import json
import shlex
import subprocess
from dataclasses import dataclass, field
from pathlib import Path
from typing import Any, Final

PUBLIC_KEY_BYTES: Final[int] = 65
PRIVATE_KEY_BYTES: Final[int] = 32
DEFAULT_SUB: Final[str] = "mailto:admin@example.com"
DEFAULT_TTL: Final[int] = 2419200

# Fixed ASN.1 prefixes for P-256 keys. These let the validator hand raw key
# material to OpenSSL through stdin; private material is never written to disk.
_P256_PRIVATE_KEY_DER_PREFIX: Final[bytes] = bytes.fromhex(
    "30310201010420"
)
_P256_PRIVATE_KEY_DER_SUFFIX: Final[bytes] = bytes.fromhex(
    "a00a06082a8648ce3d030107"
)
_P256_PUBLIC_KEY_DER_PREFIX: Final[bytes] = bytes.fromhex(
    "3059301306072a8648ce3d020106082a8648ce3d030107034200"
)

# Standard browser push-service domains. These are rate-limit exemptions, not an
# admission allowlist; unknown public HTTPS endpoints remain usable.
DEFAULT_STANDARD_PUSH_DOMAINS: Final[tuple[str, ...]] = (
    "fcm.googleapis.com",
    "android.googleapis.com",
    "jmt17.google.com",
    "updates.push.services.mozilla.com",
    "push.services.mozilla.com",
    "updates-autopush.stage.mozaws.net",
    "updates-autopush.dev.mozaws.net",
    "*.notify.windows.com",
    "*.push.apple.com",
)


class PushConfigError(Exception):
    """Raised when push.json cannot be read or parsed."""


@dataclass
class PushConfigValidation:
    """Result of validating one push.json document."""

    errors: list[str] = field(default_factory=list)
    warnings: list[str] = field(default_factory=list)
    key_id: str = ""
    public_fingerprint: str = ""
    invalid_active_key_ids: list[str] = field(default_factory=list)
    archived_key_ids: list[str] = field(default_factory=list)
    archived_key_id_collisions: list[str] = field(default_factory=list)
    current_key_missing_or_empty: bool = False
    archive_invalid: bool = False

    @property
    def ok(self) -> bool:
        """True when no validation errors were recorded."""
        return not self.errors

    @property
    def repair_required(self) -> bool:
        """True when the explicit repair command can resolve key errors."""
        return bool(
            self.invalid_active_key_ids
            or self.archived_key_id_collisions
            or self.current_key_missing_or_empty
        )


@dataclass
class VapidKeyInspection:
    """Structural and optional pair inspection of one active key entry."""

    key_id: str
    public_present: bool
    private_present: bool
    public_valid: bool
    private_valid: bool
    pair_checked: bool
    pair_matches: bool
    public_bytes: bytes | None
    private_bytes: bytes | None
    public_error: str = ""
    private_error: str = ""
    pair_error: str = ""
    reason: str = ""

    @property
    def valid(self) -> bool:
        """True when both fields are usable and the checked pair matches."""
        return (
            self.public_valid
            and self.private_valid
            and (not self.pair_checked or self.pair_matches)
        )


def load_push_config(path: Path) -> dict[str, Any]:
    """Read and parse push.json.

    Args:
        path: Path to the push config.

    Returns:
        The parsed top-level JSON object.

    Raises:
        PushConfigError: The file is missing, unreadable, invalid JSON, or not
            a JSON object.
    """
    try:
        content = path.read_text(encoding="utf-8")
    except OSError as error:
        raise PushConfigError(f"cannot read {path}: {error}") from error

    try:
        data = json.loads(content)
    except json.JSONDecodeError as error:
        raise PushConfigError(
            f"{path}: invalid JSON at line {error.lineno}, column {error.colno}: {error.msg}"
        ) from error

    if not isinstance(data, dict):
        raise PushConfigError(f"{path}: expected a JSON object")

    return data


def decode_base64url(value: str) -> bytes:
    """Decode an unpadded base64url string.

    Args:
        value: Base64url text, with or without padding.

    Returns:
        The decoded bytes.

    Raises:
        ValueError: The value is empty or is not valid base64url.
    """
    normalized = value.strip()
    if not normalized:
        raise ValueError("value is empty")
    padded = normalized + ("=" * (-len(normalized) % 4))
    try:
        return base64.b64decode(padded, altchars=b"-_", validate=True)
    except (ValueError, TypeError) as error:
        raise ValueError("value is not valid base64url") from error


def public_key_fingerprint(public_key: bytes) -> str:
    """Return a short stable fingerprint for deploy-log comparison.

    Args:
        public_key: Decoded VAPID public key bytes.

    Returns:
        The first 16 hex characters of the SHA-256 digest.
    """
    return hashlib.sha256(public_key).hexdigest()[:16]


def run_openssl(args: list[str]) -> subprocess.CompletedProcess[str]:
    """Run an OpenSSL command with normalized, secret-safe error reporting."""
    try:
        return subprocess.run(
            ["openssl", *args],
            check=True,
            capture_output=True,
            text=True,
        )
    except FileNotFoundError as error:
        raise PushConfigError(
            "openssl was not found; install OpenSSL to generate or verify VAPID keys"
        ) from error
    except subprocess.CalledProcessError as error:
        detail = (error.stderr or error.stdout or "").strip()
        raise PushConfigError(f"openssl failed: {detail or error.returncode}") from error


def _run_openssl_bytes(
    args: list[str], input_bytes: bytes
) -> subprocess.CompletedProcess[bytes]:
    """Run OpenSSL with binary stdin/stdout, never exposing private material."""
    try:
        return subprocess.run(
            ["openssl", *args],
            input=input_bytes,
            check=True,
            capture_output=True,
        )
    except FileNotFoundError as error:
        raise PushConfigError(
            "openssl was not found; install OpenSSL to generate or verify VAPID keys"
        ) from error
    except subprocess.CalledProcessError as error:
        detail = (error.stderr or error.stdout or b"").decode(
            "utf-8", errors="replace"
        ).strip()
        raise PushConfigError(f"openssl failed: {detail or error.returncode}") from error


def build_p256_private_key_der(private_key: bytes) -> bytes:
    """Wrap a raw P-256 scalar in the fixed SEC1 ECPrivateKey DER structure."""
    if len(private_key) != PRIVATE_KEY_BYTES:
        raise ValueError("private key must be 32 bytes")
    return (
        _P256_PRIVATE_KEY_DER_PREFIX
        + private_key
        + _P256_PRIVATE_KEY_DER_SUFFIX
    )


def build_p256_public_key_der(public_key: bytes) -> bytes:
    """Wrap a raw uncompressed P-256 point in SubjectPublicKeyInfo DER."""
    if len(public_key) != PUBLIC_KEY_BYTES or public_key[0] != 0x04:
        raise ValueError("public key must be a 65-byte uncompressed point")
    return _P256_PUBLIC_KEY_DER_PREFIX + public_key


def parse_p256_public_key_der(der: bytes) -> bytes:
    """Extract the uncompressed P-256 point from OpenSSL public-key DER."""
    if len(der) < PUBLIC_KEY_BYTES:
        raise PushConfigError("openssl returned a short P-256 public key")
    public_key = der[-PUBLIC_KEY_BYTES:]
    if public_key[0] != 0x04:
        raise PushConfigError("openssl returned a non-uncompressed P-256 public key")
    return public_key


def derive_p256_public_key(private_key: bytes) -> bytes:
    """Derive the uncompressed public point from a raw P-256 private scalar."""
    private_der = build_p256_private_key_der(private_key)
    result = _run_openssl_bytes(
        ["pkey", "-inform", "DER", "-pubout", "-outform", "DER"],
        private_der,
    )
    return parse_p256_public_key_der(result.stdout)


def validate_p256_public_key(public_key: bytes) -> bool:
    """Return True when OpenSSL accepts the point as a valid P-256 public key."""
    try:
        public_der = build_p256_public_key_der(public_key)
        result = _run_openssl_bytes(
            ["pkey", "-pubin", "-inform", "DER", "-pubout", "-outform", "DER"],
            public_der,
        )
        return result.stdout == public_der
    except (PushConfigError, ValueError):
        return False


def inspect_vapid_key_entry(
    key_id: str, entry: Any, verify_keypair: bool
) -> VapidKeyInspection:
    """Inspect one active key entry without ever logging its private bytes."""
    public_value = entry.get("public") if isinstance(entry, dict) else None
    private_value = entry.get("private") if isinstance(entry, dict) else None
    public_present = isinstance(public_value, str) and bool(public_value.strip())
    private_present = isinstance(private_value, str) and bool(private_value.strip())

    public_bytes: bytes | None = None
    private_bytes: bytes | None = None
    public_error = ""
    private_error = ""
    pair_error = ""
    public_valid = False
    private_valid = False

    if not public_present:
        if isinstance(public_value, str) or public_value is None:
            public_error = "is empty"
        else:
            public_error = "must be a string"
    else:
        try:
            decoded_public = decode_base64url(public_value)
        except ValueError as error:
            public_error = str(error)
        else:
            if len(decoded_public) != PUBLIC_KEY_BYTES:
                public_error = (
                    f"must decode to {PUBLIC_KEY_BYTES} bytes "
                    f"(got {len(decoded_public)})"
                )
            elif decoded_public[0] != 0x04:
                public_error = (
                    "must be an uncompressed P-256 point (leading 0x04)"
                )
            elif verify_keypair and not validate_p256_public_key(decoded_public):
                public_error = "is not a valid P-256 point"
            else:
                public_valid = True
                public_bytes = decoded_public

    if not private_present:
        if isinstance(private_value, str) or private_value is None:
            private_error = "is empty"
        else:
            private_error = "must be a string"
    else:
        try:
            decoded_private = decode_base64url(private_value)
        except ValueError as error:
            private_error = str(error)
        else:
            if len(decoded_private) != PRIVATE_KEY_BYTES:
                private_error = (
                    f"must decode to {PRIVATE_KEY_BYTES} bytes "
                    f"(got {len(decoded_private)})"
                )
            else:
                if verify_keypair:
                    try:
                        derive_p256_public_key(decoded_private)
                    except (PushConfigError, ValueError):
                        private_error = "is not a valid P-256 scalar"
                    else:
                        private_valid = True
                        private_bytes = decoded_private
                else:
                    private_valid = True
                    private_bytes = decoded_private

    pair_checked = bool(verify_keypair and public_valid and private_valid)
    pair_matches = False
    if pair_checked and public_bytes is not None and private_bytes is not None:
        try:
            derived_public = derive_p256_public_key(private_bytes)
        except (PushConfigError, ValueError):
            pair_error = "could not derive the public key from the private scalar"
        else:
            pair_matches = derived_public == public_bytes
            if not pair_matches:
                pair_error = "public key does not match private scalar"

    if not public_present and not private_present:
        reason = "invalid_keypair"
    elif not public_present or not private_present:
        reason = "partial_keypair"
    elif not public_valid and not private_valid:
        reason = "invalid_keypair"
    elif not public_valid:
        reason = "invalid_public"
    elif not private_valid:
        reason = "invalid_private"
    elif pair_checked and not pair_matches:
        reason = "public_private_mismatch"
    else:
        reason = ""

    return VapidKeyInspection(
        key_id=key_id,
        public_present=public_present,
        private_present=private_present,
        public_valid=public_valid,
        private_valid=private_valid,
        pair_checked=pair_checked,
        pair_matches=pair_matches,
        public_bytes=public_bytes,
        private_bytes=private_bytes,
        public_error=public_error,
        private_error=private_error,
        pair_error=pair_error,
        reason=reason,
    )


def _is_int(value: Any) -> bool:
    """Return True for a JSON integer (never a boolean)."""
    return isinstance(value, int) and not isinstance(value, bool)


def _is_number(value: Any) -> bool:
    """Return True for a JSON number (never a boolean)."""
    return isinstance(value, (int, float)) and not isinstance(value, bool)


def is_valid_domain_pattern(value: Any) -> bool:
    """Validate a lowercase host or leading-wildcard suffix pattern.

    Args:
        value: Candidate config value.

    Returns:
        True when the value is a hostname pattern suitable for matching an
        endpoint host. Wildcards are only allowed as a leading ``*.``.
    """
    if not isinstance(value, str) or not value:
        return False
    value = value.lower().rstrip(".")
    base = value[2:] if value.startswith("*.") else value
    if not base or base.startswith(".") or base.endswith(".") or ".." in base:
        return False
    for label in base.split("."):
        if not label or len(label) > 63:
            return False
        if label[0] == "-" or label[-1] == "-":
            return False
        for character in label:
            if not (character.isalnum() or character == "-"):
                return False
    return True


def is_notification_asset_path(value: Any) -> bool:
    """Return True for a safe icon/badge URL or root-relative image path."""
    if not isinstance(value, str) or not value:
        return False
    if ".." in value or "?" in value or "#" in value:
        return False
    if value.startswith("/images/"):
        path = value
    elif value.startswith("https://"):
        path = value.split("?", 1)[0].split("#", 1)[0]
    else:
        return False
    lowered = path.lower()
    return lowered.endswith((".png", ".jpg", ".jpeg", ".webp", ".avif"))


def validate_push_notification(
    data: Any, result: PushConfigValidation, require_keys: bool
) -> None:
    """Validate the optional notification icon/badge block."""
    notification = data.get("notification") if isinstance(data, dict) else None
    if notification is None:
        message = "'notification.icon' and 'notification.badge' are required"
        if require_keys:
            result.errors.append(message)
        else:
            result.warnings.append(message)
        return
    if not isinstance(notification, dict):
        result.errors.append("'notification' must be an object")
        return
    allowed = {"icon", "badge"}
    for key in notification:
        if key not in allowed:
            result.errors.append(f"notification.{key} is not a recognized setting")
    for key in ("icon", "badge"):
        value = notification.get(key)
        if value is None or not is_notification_asset_path(value):
            result.errors.append(
                f"notification.{key} must be a root-relative /images/ path "
                "or an https:// image URL"
            )


def validate_push_delivery(
    data: Any, result: PushConfigValidation, require_keys: bool
) -> None:
    """Validate the optional ``delivery`` block in push.json.

    Args:
        data: Parsed push.json document.
        result: Validation result to append errors/warnings to.
        require_keys: True for the production deploy gate. In that mode an
            insecure test endpoint switch is an error.
    """
    if not isinstance(data, dict) or "delivery" not in data:
        return

    delivery = data["delivery"]
    if not isinstance(delivery, dict):
        result.errors.append("'delivery' must be an object")
        return

    allowed_delivery_keys = {
        "queue_capacity",
        "worker_count",
        "coalesce_high_water",
        "max_event_age_seconds",
        "max_attempts",
        "max_delivery_age_seconds",
        "backoff_seconds",
        "prune_after_seconds",
        "prune_min_failures",
        "tombstone_retention_seconds",
        "domain_health_window_seconds",
        "domain_health_min_samples",
        "domain_health_max_failure_rate",
        "prune_check_interval_seconds",
        "request_timeout_ms",
        "max_deliveries_per_event",
        "max_subscriptions_per_account",
        "endpoint_max_length",
        "standard_push_domains",
        "allow_insecure_test_endpoints",
        "rate_limit",
    }
    for key in delivery:
        if key not in allowed_delivery_keys:
            result.errors.append(f"delivery.{key} is not a recognized setting")

    if "queue_capacity" in delivery and (
        not _is_int(delivery["queue_capacity"]) or delivery["queue_capacity"] < 1
    ):
        result.errors.append("delivery.queue_capacity must be a positive integer")
    if "worker_count" in delivery and (
        not _is_int(delivery["worker_count"])
        or not 1 <= delivery["worker_count"] <= 32
    ):
        result.errors.append("delivery.worker_count must be an integer from 1 to 32")
    if "coalesce_high_water" in delivery and (
        not _is_number(delivery["coalesce_high_water"])
        or not 0 <= float(delivery["coalesce_high_water"]) <= 1
    ):
        result.errors.append("delivery.coalesce_high_water must be a number from 0 to 1")
    if "max_event_age_seconds" in delivery and (
        not _is_int(delivery["max_event_age_seconds"])
        or delivery["max_event_age_seconds"] < 1
    ):
        result.errors.append("delivery.max_event_age_seconds must be a positive integer")
    if "max_attempts" in delivery and (
        not _is_int(delivery["max_attempts"])
        or not 1 <= delivery["max_attempts"] <= 1000
    ):
        result.errors.append("delivery.max_attempts must be an integer from 1 to 1000")
    if "max_delivery_age_seconds" in delivery and (
        not _is_int(delivery["max_delivery_age_seconds"])
        or delivery["max_delivery_age_seconds"] < 60
    ):
        result.errors.append(
            "delivery.max_delivery_age_seconds must be an integer of at least 60"
        )
    for key in ("prune_after_seconds", "prune_min_failures",
                "tombstone_retention_seconds", "domain_health_window_seconds",
                "domain_health_min_samples", "prune_check_interval_seconds"):
        if key in delivery and (
            not _is_int(delivery[key]) or delivery[key] < 1
        ):
            result.errors.append(f"delivery.{key} must be a positive integer")
    if "domain_health_max_failure_rate" in delivery and (
        not _is_number(delivery["domain_health_max_failure_rate"])
        or not 0 <= float(delivery["domain_health_max_failure_rate"]) <= 1
    ):
        result.errors.append(
            "delivery.domain_health_max_failure_rate must be a number from 0 to 1"
        )
    if "backoff_seconds" in delivery:
        backoff = delivery["backoff_seconds"]
        if not isinstance(backoff, list) or not backoff:
            result.errors.append("delivery.backoff_seconds must be a non-empty array")
        else:
            for value in backoff:
                if not _is_int(value) or value < 0:
                    result.errors.append(
                        "delivery.backoff_seconds must contain non-negative integers"
                    )
                    break
    if "request_timeout_ms" in delivery and (
        not _is_int(delivery["request_timeout_ms"])
        or not 100 <= delivery["request_timeout_ms"] <= 60000
    ):
        result.errors.append("delivery.request_timeout_ms must be an integer from 100 to 60000")
    if "max_deliveries_per_event" in delivery and (
        not _is_int(delivery["max_deliveries_per_event"])
        or not 1 <= delivery["max_deliveries_per_event"] <= 10000
    ):
        result.errors.append(
            "delivery.max_deliveries_per_event must be an integer from 1 to 10000"
        )
    if "max_subscriptions_per_account" in delivery and (
        not _is_int(delivery["max_subscriptions_per_account"])
        or not 1 <= delivery["max_subscriptions_per_account"] <= 1000
    ):
        result.errors.append(
            "delivery.max_subscriptions_per_account must be an integer from 1 to 1000"
        )
    if "endpoint_max_length" in delivery and (
        not _is_int(delivery["endpoint_max_length"])
        or not 128 <= delivery["endpoint_max_length"] <= 65536
    ):
        result.errors.append(
            "delivery.endpoint_max_length must be an integer from 128 to 65536"
        )

    if "standard_push_domains" in delivery:
        domains = delivery["standard_push_domains"]
        if not isinstance(domains, list):
            result.errors.append("delivery.standard_push_domains must be an array")
        else:
            seen: set[str] = set()
            for domain in domains:
                if not is_valid_domain_pattern(domain):
                    result.errors.append(
                        "delivery.standard_push_domains contains an invalid domain pattern"
                    )
                    break
                normalized = domain.lower().rstrip(".")
                if normalized in seen:
                    result.errors.append(
                        "delivery.standard_push_domains contains a duplicate"
                    )
                    break
                seen.add(normalized)

    if "allow_insecure_test_endpoints" in delivery:
        value = delivery["allow_insecure_test_endpoints"]
        if not isinstance(value, bool):
            result.errors.append(
                "delivery.allow_insecure_test_endpoints must be a boolean"
            )
        elif value and require_keys:
            result.errors.append(
                "delivery.allow_insecure_test_endpoints must be false for production deploys"
            )

    if "rate_limit" not in delivery:
        return

    rate = delivery["rate_limit"]
    if not isinstance(rate, dict):
        result.errors.append("delivery.rate_limit must be an object")
        return

    allowed_rate_keys = {
        "subscription_global_refill_per_second",
        "subscription_global_burst",
        "subscription_account_refill_per_second",
        "subscription_account_burst",
        "delivery_overall_refill_per_second",
        "delivery_overall_burst",
        "delivery_global_refill_per_second",
        "delivery_global_burst",
        "delivery_account_refill_per_second",
        "delivery_account_burst",
        "retry_after_seconds",
        "max_deferrals",
        "map_capacity",
    }
    for key in rate:
        if key not in allowed_rate_keys:
            result.errors.append(f"delivery.rate_limit.{key} is not a recognized setting")

    refill_fields = (
        "subscription_global_refill_per_second",
        "subscription_account_refill_per_second",
        "delivery_overall_refill_per_second",
        "delivery_global_refill_per_second",
        "delivery_account_refill_per_second",
    )
    burst_fields = (
        "subscription_global_burst",
        "subscription_account_burst",
        "delivery_overall_burst",
        "delivery_global_burst",
        "delivery_account_burst",
    )
    for field_name in refill_fields:
        if field_name in rate and (
            not _is_number(rate[field_name]) or float(rate[field_name]) <= 0
        ):
            result.errors.append(
                f"delivery.rate_limit.{field_name} must be a positive number"
            )
    for field_name in burst_fields:
        if field_name in rate and (
            not _is_number(rate[field_name]) or float(rate[field_name]) < 1
        ):
            result.errors.append(
                f"delivery.rate_limit.{field_name} must be at least 1"
            )

    if "retry_after_seconds" in rate and (
        not _is_int(rate["retry_after_seconds"])
        or not 1 <= rate["retry_after_seconds"] <= 86400
    ):
        result.errors.append(
            "delivery.rate_limit.retry_after_seconds must be an integer from 1 to 86400"
        )
    if "max_deferrals" in rate and (
        not _is_int(rate["max_deferrals"]) or rate["max_deferrals"] < 0
    ):
        result.errors.append(
            "delivery.rate_limit.max_deferrals must be a non-negative integer"
        )
    if "map_capacity" in rate and (
        not _is_int(rate["map_capacity"]) or rate["map_capacity"] < 1
    ):
        result.errors.append(
            "delivery.rate_limit.map_capacity must be a positive integer"
        )


def validate_vapid_archive(data: Any, result: PushConfigValidation) -> None:
    """Validate the inert ``vapid.archived`` array and collect its key ids."""
    error_count = len(result.errors)
    if not isinstance(data, dict):
        return
    vapid = data.get("vapid")
    if not isinstance(vapid, dict):
        return
    archived = vapid.get("archived")
    if archived is None:
        return
    if not isinstance(archived, list):
        result.errors.append("vapid.archived must be an array")
        result.archive_invalid = True
        return

    seen: set[str] = set()
    for index, record in enumerate(archived):
        prefix = f"vapid.archived[{index}]"
        if not isinstance(record, dict):
            result.errors.append(f"{prefix} must be an object")
            continue
        key_id = record.get("key_id")
        if not isinstance(key_id, str) or not key_id.strip():
            result.errors.append(f"{prefix}.key_id must be a non-empty string")
        else:
            # Archive records may share a key id when a previously archived id
            # was later reused and archived again. The active keyring still may
            # not contain any archived id.
            if key_id not in seen:
                seen.add(key_id)
                result.archived_key_ids.append(key_id)
        for field_name in ("public", "private"):
            if field_name in record and not isinstance(record[field_name], str):
                result.errors.append(f"{prefix}.{field_name} must be a string")
        reason = record.get("reason")
        if not isinstance(reason, str) or not reason.strip():
            result.errors.append(f"{prefix}.reason must be a non-empty string")
        archived_at = record.get("archived_at")
        if not _is_int(archived_at) or archived_at <= 0:
            result.errors.append(f"{prefix}.archived_at must be a positive integer")
        for field_name in ("created_at", "retire_at"):
            if field_name in record and (
                not _is_int(record[field_name]) or record[field_name] <= 0
            ):
                result.errors.append(
                    f"{prefix}.{field_name} must be a positive integer"
                )
    if len(result.errors) > error_count:
        result.archive_invalid = True


def validate_active_key_entries(
    data: Any,
    result: PushConfigValidation,
    key_ids: set[str] | None,
    verify_keypairs: bool,
    require_keys: bool,
) -> None:
    """Validate active key entries, optionally proving each keypair."""
    if not isinstance(data, dict):
        return
    vapid = data.get("vapid")
    if not isinstance(vapid, dict):
        return
    keys = vapid.get("keys")
    if not isinstance(keys, dict):
        return
    current = vapid.get("current")
    if not isinstance(current, str):
        current = ""

    archived_ids = set(result.archived_key_ids)
    invalid_seen: set[str] = set()

    def mark_invalid(key_id: str) -> None:
        if key_id not in invalid_seen:
            invalid_seen.add(key_id)
            result.invalid_active_key_ids.append(key_id)

    for key_id, entry in keys.items():
        if key_ids is not None and key_id not in key_ids:
            continue
        if not isinstance(entry, dict):
            result.errors.append(f"vapid.keys.{key_id} must be an object")
            mark_invalid(key_id)
            continue

        inspection = inspect_vapid_key_entry(key_id, entry, verify_keypairs)
        if key_id == current and inspection.public_valid and inspection.public_bytes:
            result.public_fingerprint = public_key_fingerprint(
                inspection.public_bytes
            )

        for field_name, present, valid, field_error in (
            (
                "public",
                inspection.public_present,
                inspection.public_valid,
                inspection.public_error,
            ),
            (
                "private",
                inspection.private_present,
                inspection.private_valid,
                inspection.private_error,
            ),
        ):
            raw_value = entry.get(field_name)
            if not present:
                if raw_value is not None and not isinstance(raw_value, str):
                    result.errors.append(
                        f"vapid.keys.{key_id}.{field_name} must be a string"
                    )
                else:
                    message = (
                        f"vapid.keys.{key_id}.{field_name} is empty; "
                        "run tools/generate_vapid_keys.py --repair"
                    )
                    if key_id == current and not require_keys:
                        result.warnings.append(message)
                    else:
                        result.errors.append(message)
                mark_invalid(key_id)
            elif not valid:
                result.errors.append(
                    f"vapid.keys.{key_id}.{field_name}: {field_error}"
                )
                mark_invalid(key_id)

        if inspection.pair_checked and not inspection.pair_matches:
            result.errors.append(
                f"vapid.keys.{key_id}: {inspection.pair_error}"
            )
            mark_invalid(key_id)

        if key_id in archived_ids:
            result.archived_key_id_collisions.append(key_id)
            result.errors.append(
                f"vapid.archived: active key id '{key_id}' also appears in archive"
            )
            mark_invalid(key_id)


def validate_push_config(
    data: Any,
    require_keys: bool,
    key_ids: set[str] | None = None,
    verify_keypairs: bool = False,
) -> PushConfigValidation:
    """Validate a parsed push.json document.

    Args:
        data: Parsed JSON document.
        require_keys: When true, empty selected public/private keys are errors.
            When false they are warnings so a developer can still run the
            normal config linter before generating VAPID keys.
        key_ids: Active key ids to inspect. ``None`` inspects all active keys.
        verify_keypairs: When true, prove that each inspected public key was
            derived from its private scalar.

    Returns:
        A populated :class:`PushConfigValidation`.
    """
    result = PushConfigValidation()

    if not isinstance(data, dict):
        result.errors.append("push.json must be a JSON object")
        return result

    vapid = data.get("vapid")
    if not isinstance(vapid, dict):
        result.errors.append("'vapid' must be an object")
        vapid = {}

    current = vapid.get("current")
    keys = vapid.get("keys")
    if not isinstance(current, str) or not current:
        result.errors.append("vapid.current must be a non-empty string")
        current = ""
        result.current_key_missing_or_empty = True
    result.key_id = current

    if not isinstance(keys, dict) or not keys:
        result.errors.append("vapid.keys must be a non-empty object")
        keys = {}
        result.current_key_missing_or_empty = True
    elif current and current not in keys:
        result.errors.append("vapid.current must name a key in vapid.keys")
        result.current_key_missing_or_empty = True

    validate_vapid_archive(data, result)
    validate_active_key_entries(
        data, result, key_ids, verify_keypairs, require_keys
    )

    sub = data.get("sub")
    if not isinstance(sub, str) or not sub:
        result.errors.append("'sub' must be a non-empty string")
    elif not (sub.startswith("mailto:") or sub.startswith("https://")):
        result.errors.append("'sub' must be a mailto: or https:// URI")

    ttl = data.get("default_ttl")
    if not isinstance(ttl, int) or isinstance(ttl, bool) or ttl <= 0:
        result.errors.append("'default_ttl' must be a positive integer")

    validate_push_notification(data, result, require_keys)
    validate_push_delivery(data, result, require_keys)
    return result


def repair_keys_command(path: Path) -> str:
    """Return a copy-pasteable command that archives invalid active keys."""
    return (
        "python3 tools/generate_vapid_keys.py "
        f"--config {shlex.quote(str(path))} --repair"
    )


def missing_keys_command(path: Path, key_id: str = "prod") -> str:
    """Return a copy-pasteable command that fills the selected VAPID key.

    Args:
        path: push.json path.
        key_id: Keyring id to generate.

    Returns:
        A shell command string.
    """
    return (
        "python3 tools/generate_vapid_keys.py "
        f"--config {shlex.quote(str(path))} "
        f"--key-id {shlex.quote(key_id)} "
        f"--sub {shlex.quote(DEFAULT_SUB)}"
    )
